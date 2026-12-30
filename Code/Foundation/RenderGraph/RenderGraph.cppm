// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::RenderGraph - :graph partition
//
// The orchestrator. GPU work is declared as passes with resource accesses; the
// graph builds dependencies, culls unused work, topologically sorts, allocates
// transient resources (from a pool that reuses textures across frames; two
// transients in one frame never share memory), inserts barriers (via BarrierSolver), and runs
// the pass callbacks into a command encoder. Compile() works without an encoder so graph logic
// is testable headless.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module foundation.rendergraph:graph;

import foundation.core;
import foundation.rhi;
import foundation.profiler;
import :types;
import :descriptors;
import :callbacks;
import :resource;
import :persistent_resource;
import :pass;
import :pass_builder;
import :barrier_solver;
import :profiler;
import :transient_pool;
import :transient_buffer_pool;

using namespace foundation::core;
namespace core = foundation::core;

export namespace foundation::rendergraph
{
    namespace rhi = foundation::rhi;

    class RenderGraph
    {
    public:
        // The allocator (required; the owner decides) backs passes, resources,
        // the transient texture pool, and the GPU profiler.
        RenderGraph(IAllocator& allocator, rhi::Device* device, RenderGraphConfig config = {})
            : m_allocator(&allocator), m_device(device), m_config(config), m_resources(allocator),
              m_handles(allocator), m_passes(allocator), m_executionOrder(allocator),
              m_finalAfter(allocator), m_barrierSolver(allocator), m_deferredDeletions(allocator),
              m_subresourceViews(allocator)
        {
            if (device != nullptr)
            {
                m_texturePool =
                    MakeUnique<TransientTexturePool>((*m_allocator), (*m_allocator), *device);
                m_bufferPool =
                    MakeUnique<TransientBufferPool>((*m_allocator), (*m_allocator), *device);
            }
            const i32 slots = config.frameBufferCount > 0 ? config.frameBufferCount : 1;
            for (i32 i = 0; i < slots; ++i)
            {
                m_deferredDeletions.PushBack(Array<DeferredDeletion>(*m_allocator));
            }
        }

        ~RenderGraph()
        {
            for (Array<DeferredDeletion>& list : m_deferredDeletions)
            {
                for (DeferredDeletion& d : list)
                {
                    d.Execute(m_device);
                }
            }
            for (RenderGraphPass* pass : m_passes)
            {
                (*m_allocator).Delete(pass);
            }
            for (RenderGraphResource* res : m_resources)
            {
                if (res != nullptr)
                {
                    (*m_allocator).Delete(res);
                }
            }
            for (RenderGraphPass* pass : m_freePasses)
            {
                (*m_allocator).Delete(pass);
            }
            for (RenderGraphResource* res : m_freeResources)
            {
                (*m_allocator).Delete(res);
            }
        }

        RenderGraph(const RenderGraph&) = delete;
        RenderGraph& operator=(const RenderGraph&) = delete;

        // --- output dimensions (for SizeMode resolution) ---
        void SetOutputSize(u32 width, u32 height) noexcept
        {
            m_outputWidth = width;
            m_outputHeight = height;
        }
        [[nodiscard]] u32 OutputWidth() const noexcept { return m_outputWidth; }
        [[nodiscard]] u32 OutputHeight() const noexcept { return m_outputHeight; }

        // --- frame lifecycle ---
        void BeginFrame(i32 frameIndex)
        {
            m_frameIndex = frameIndex;
            FlushDeferred(frameIndex);
            ClearPasses();
            RecycleNonPersistent();
            m_isCompiled = false;
        }

        // Compile only (cull, sort, allocate). Safe without an encoder (tests).
        [[nodiscard]] Status Compile()
        {
            if (m_passes.IsEmpty())
            {
                return Status{};
            }

            BuildResourceReferences();
            GatherAccesses();
            CullPasses();
            BuildDependencies();
            if (!TopologicalSort().IsOk())
            {
                return Status{ErrorCode::Unknown};
            }
            AllocateTransientResources();

            m_isCompiled = true;
            return Status{};
        }

        // Compile (if needed) and execute into `encoder` (null = compile-only).
        [[nodiscard]] Status Execute(rhi::CommandEncoder* encoder)
        {
            if (!m_isCompiled)
            {
                if (!Compile().IsOk())
                {
                    return Status{ErrorCode::Unknown};
                }
            }
            if (encoder == nullptr)
            {
                return Status{};
            }

            m_barrierSolver.Reset(ResourceSpan());

#if BUILD_PROFILING
            // While the profiler is armed, every executed pass is a CPU scope (its recording) and,
            // where the device has timestamps, a GPU pass of this frame (GraphProfiler).
            profiler::Profiler& cpuProfiler = profiler::Profiler::Get();
            const bool profiling = cpuProfiler.Armed();
            GraphProfiler* gpuProfiler = BeginGpuProfiling(*encoder);
#endif

            // Where each imported texture with a final state is used for the last time, as a
            // position in the execution order: it takes its final state right after that pass.
            m_finalAfter.Clear();
            m_finalAfter.Resize(m_resources.Size(), -1);
            for (usize position = 0; position < m_executionOrder.Size(); ++position)
            {
                const RenderGraphPass* pass = m_passes[static_cast<usize>(m_executionOrder[position])];
                if (pass->isCulled)
                {
                    continue;
                }
                for (const RGResourceAccess& access : pass->accesses)
                {
                    if (access.handle.IsValid() && access.handle.index < m_resources.Size())
                    {
                        m_finalAfter[access.handle.index] = static_cast<i32>(position);
                    }
                }
            }

            for (usize position = 0; position < m_executionOrder.Size(); ++position)
            {
                const i32 passIdx = m_executionOrder[position];
                RenderGraphPass* pass = m_passes[static_cast<usize>(passIdx)];
                if (pass->isCulled)
                {
                    continue;
                }
                if (static_cast<bool>(pass->condition) && !pass->condition())
                {
                    continue;
                }

                // A pass's CPU cost (barriers and record/execute, including any bundle build/wait) as a
                // scope under its name: the graph's execute is often CPU-bound while the GPU is idle.
#if BUILD_PROFILING
                bool passScope = false;
                if (profiling)
                {
                    const profiler::NameId passName = m_profileNames.NameFor(pass->name.AsView());
                    passScope = cpuProfiler.BeginScope(passName);
                    if (gpuProfiler != nullptr)
                    {
                        gpuProfiler->BeginPass(*encoder, passName);
                    }
                }
#endif
                encoder->BeginDebugLabel(pass->name.AsView());
                m_barrierSolver.EmitBarriers(*pass, ResourceSpan(), *encoder);

                switch (pass->type)
                {
                case RGPassType::Render:
                    ExecuteRenderPass(*pass, *encoder);
                    break;
                case RGPassType::Compute:
                    ExecuteComputePass(*pass, *encoder);
                    break;
                case RGPassType::Copy:
                    ExecuteCopyPass(*pass, *encoder);
                    break;
                }

                m_barrierSolver.EmitReadableAfterWriteBarriers(*pass, ResourceSpan(), *encoder);
                for (const RGResourceAccess& access : pass->accesses)
                {
                    if (access.handle.IsValid() && access.handle.index < m_finalAfter.Size() &&
                        m_finalAfter[access.handle.index] == static_cast<i32>(position))
                    {
                        m_barrierSolver.EmitFinalTransition(static_cast<i32>(access.handle.index),
                                                            ResourceSpan(), *encoder);
                        m_finalAfter[access.handle.index] = -1; // once, however many accesses
                    }
                }
                encoder->EndDebugLabel();
#if BUILD_PROFILING
                if (gpuProfiler != nullptr)
                {
                    gpuProfiler->EndPass(*encoder);
                }
                if (passScope)
                {
                    cpuProfiler.EndScope();
                }
#endif
            }

#if BUILD_PROFILING
            if (gpuProfiler != nullptr)
            {
                gpuProfiler->EndFrame(*encoder);
            }
#endif

            m_barrierSolver.EmitFinalTransitions(ResourceSpan(), *encoder);
            m_barrierSolver.UpdatePersistentStates(ResourceSpan());

            // Defer-delete per-subresource views created this frame.
            if (!m_subresourceViews.IsEmpty())
            {
                Array<DeferredDeletion>& deletions = DeferredSlot();
                for (rhi::TextureViewHandle view : m_subresourceViews)
                {
                    DeferredDeletion d{};
                    d.view = view;
                    deletions.PushBack(d);
                }
                m_subresourceViews.Clear();
            }

            ReturnTransientResources();
            return Status{};
        }

        void EndFrame()
        {
            m_isCompiled = false;
            if (m_texturePool.Get() != nullptr)
            {
                m_texturePool->EndFrame();
            }
            if (m_bufferPool.Get() != nullptr)
            {
                m_bufferPool->EndFrame();
            }
        }

        // Clear passes but keep persistent resource state (multi-view rendering).
        void Reset()
        {
            ReturnTransientResources();
            ClearPasses();
            RecycleNonPersistent();
            m_isCompiled = false;
        }

        // --- resource creation ---
        RGHandle CreateTransient(StringView name, RGTextureDesc desc)
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Texture, RGResourceLifetime::Transient);
            desc.Resolve(m_outputWidth, m_outputHeight);
            res->textureDesc = desc;
            return AddResource(res);
        }

        RGHandle CreateTransientBuffer(StringView name, RGBufferDesc desc)
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Buffer, RGResourceLifetime::Transient);
            res->bufferDesc = desc;
            return AddResource(res);
        }

        RGHandle RegisterPersistent(StringView name, rhi::TextureHandle texture, rhi::TextureViewHandle view)
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Texture, RGResourceLifetime::Persistent);
            Attach(*res, texture, view);
            res->persistentData = MakeUnique<PersistentResource>((*m_allocator), texture, view);
            return AddResource(res);
        }

        RGHandle RegisterPersistentPingPong(StringView name, rhi::TextureHandle tex0, rhi::TextureHandle tex1,
                                            rhi::TextureViewHandle view0, rhi::TextureViewHandle view1)
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Texture, RGResourceLifetime::Persistent);
            Attach(*res, tex0, view0);
            res->persistentData =
                MakeUnique<PersistentResource>((*m_allocator), tex0, tex1, view0, view1);
            return AddResource(res);
        }

        RGHandle ImportTarget(StringView name, rhi::TextureHandle texture, rhi::TextureViewHandle view,
                              Optional<rhi::ResourceState> finalState = {},
                              Optional<rhi::ResourceState> currentState = {})
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Texture, RGResourceLifetime::Imported);
            Attach(*res, texture, view);
            res->finalState = finalState;
            res->lastKnownState = currentState.HasValue() ? currentState.Value() : rhi::ResourceState::Undefined;
            return AddResource(res);
        }

        // Depth import variant carrying a depth-only view for shader sampling.
        RGHandle ImportTarget(StringView name, rhi::TextureHandle texture, rhi::TextureViewHandle view,
                              rhi::TextureViewHandle depthOnlyView,
                              Optional<rhi::ResourceState> finalState = {},
                              Optional<rhi::ResourceState> currentState = {})
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Texture, RGResourceLifetime::Imported);
            Attach(*res, texture, view);
            res->depthOnlyView = depthOnlyView;
            res->finalState = finalState;
            res->lastKnownState = currentState.HasValue() ? currentState.Value() : rhi::ResourceState::Undefined;
            return AddResource(res);
        }

        // Gives an imported target the view of it in its sRGB or UNORM twin format, which only its
        // owner can make (a swap chain's image, a viewport's colour), so a pass can draw through it
        // (PassBuilder::SetColorTarget's alternateView).
        void SetAlternateView(RGHandle handle, rhi::TextureViewHandle view)
        {
            if (RenderGraphResource* res = Resolve(handle))
            {
                res->alternateView = view;
            }
        }

        // Whether a pass can draw into this texture through its sRGB or UNORM twin view: an
        // imported target given one, or a transient made with an alternateViewFormat.
        [[nodiscard]] bool HasAlternateView(RGHandle handle)
        {
            RenderGraphResource* res = Resolve(handle);
            if (res == nullptr)
            {
                return false;
            }
            return res->alternateView.IsValid() ||
                   (res->lifetime == RGResourceLifetime::Transient &&
                    res->textureDesc.alternateViewFormat != rhi::TextureFormat::Undefined);
        }

        RGHandle ImportBuffer(StringView name, rhi::BufferHandle buffer)
        {
            RenderGraphResource* res = NewResource(name, RGResourceType::Buffer, RGResourceLifetime::Imported);
            res->buffer = buffer;
            return AddResource(res);
        }

        void RequireReadableAfterWrite(RGHandle handle)
        {
            if (RenderGraphResource* res = Resolve(handle))
            {
                res->readableAfterWrite = true;
            }
        }

        // --- pass creation (setup callable receives PassBuilder&) ---
        template <typename Setup>
        PassHandle AddRenderPass(StringView name, Setup&& setup)
        {
            return AddPassOfType(name, RGPassType::Render, setup);
        }
        template <typename Setup>
        PassHandle AddComputePass(StringView name, Setup&& setup)
        {
            return AddPassOfType(name, RGPassType::Compute, setup);
        }
        template <typename Setup>
        PassHandle AddCopyPass(StringView name, Setup&& setup)
        {
            return AddPassOfType(name, RGPassType::Copy, setup);
        }

        // --- resource access (during execute callbacks) ---
        [[nodiscard]] rhi::TextureHandle GetTexture(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            if (res == nullptr)
            {
                return {};
            }
            return res->persistentData.Get() != nullptr ? res->persistentData->CurrentTexture()
                                                        : res->texture;
        }
        [[nodiscard]] rhi::TextureViewHandle GetTextureView(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            if (res == nullptr)
            {
                return {};
            }
            return res->persistentData.Get() != nullptr ? res->persistentData->CurrentView()
                                                        : res->textureView;
        }
        // The texture viewed in its sRGB or UNORM twin, or an invalid view when it has none. A
        // transient's is made the first time it is asked for in a frame and lives for the frame.
        [[nodiscard]] rhi::TextureViewHandle GetAlternateView(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            if (res == nullptr)
            {
                return {};
            }
            if (res->alternateView.IsValid() || m_device == nullptr ||
                res->lifetime != RGResourceLifetime::Transient ||
                res->textureDesc.alternateViewFormat == rhi::TextureFormat::Undefined ||
                !res->texture.IsValid())
            {
                return res->alternateView;
            }
            rhi::TextureViewDesc viewDesc{};
            viewDesc.format = res->textureDesc.alternateViewFormat;
            viewDesc.label = u8"RGAlternateView";
            rhi::TextureViewHandle view{};
            if (m_device->CreateTextureView(res->texture, viewDesc, view).IsOk())
            {
                m_subresourceViews.PushBack(view);
                res->alternateView = view;
            }
            return res->alternateView;
        }

        // A stable id for the GPU texture currently backing `handle`. For a transient it changes when
        // the graph (re)allocates a different physical texture (e.g. on resize), even if the new view
        // happens to reuse a freed address. A bind-group cache over GetTextureView must also key on
        // this to stay correct across resizes. 0 when unresolved.
        [[nodiscard]] u64 GetTextureGeneration(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            return res != nullptr ? res->textureGeneration : 0;
        }
        [[nodiscard]] rhi::TextureViewHandle GetDepthOnlyTextureView(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            return res != nullptr ? res->depthOnlyView : rhi::TextureViewHandle{};
        }
        [[nodiscard]] rhi::BufferHandle GetBuffer(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            return res != nullptr ? res->buffer : rhi::BufferHandle{};
        }

        void SwapPingPong(RGHandle handle)
        {
            RenderGraphResource* res = Resolve(handle);
            if (res != nullptr && res->persistentData.Get() != nullptr)
            {
                res->persistentData->Swap();
                Attach(*res, res->persistentData->CurrentTexture(), res->persistentData->CurrentView());
            }
        }

        // --- queries ---
        [[nodiscard]] usize PassCount() const noexcept { return m_passes.Size(); }
        [[nodiscard]] usize ResourceCount() const noexcept
        {
            usize count = 0;
            for (RenderGraphResource* r : m_resources)
            {
                if (r != nullptr)
                {
                    ++count;
                }
            }
            return count;
        }
        [[nodiscard]] usize CulledPassCount() const noexcept
        {
            usize count = 0;
            for (RenderGraphPass* p : m_passes)
            {
                if (p->isCulled)
                {
                    ++count;
                }
            }
            return count;
        }
        [[nodiscard]] RGHandle GetResource(StringView name) const
        {
            for (usize i = 0; i < m_resources.Size(); ++i)
            {
                RenderGraphResource* res = m_resources[i];
                if (res != nullptr && res->name == name)
                {
                    return res->handle;
                }
            }
            return RGHandle::Invalid();
        }
        [[nodiscard]] rhi::ResourceState GetResourceState(RGHandle handle)
        {
            RenderGraphResource* res = ResolveChecked(handle);
            return res != nullptr ? res->lastKnownState : rhi::ResourceState::Undefined;
        }

        [[nodiscard]] const Array<i32>& ExecutionOrder() const noexcept { return m_executionOrder; }
        [[nodiscard]] const Array<RenderGraphPass*>& Passes() const noexcept { return m_passes; }
        [[nodiscard]] const Array<RenderGraphResource*>& Resources() const noexcept
        {
            return m_resources;
        }

    private:
        // A resource takes a texture and its view, with the texture's mip and layer counts (the
        // barrier solver tracks each subresource).
        void Attach(RenderGraphResource& res, rhi::TextureHandle texture, rhi::TextureViewHandle view)
        {
            res.texture = texture;
            res.textureView = view;
            res.TakeExtent(m_device != nullptr ? m_device->Describe(texture) : nullptr);
        }

        struct DeferredDeletion
        {
            rhi::TextureHandle texture{};
            rhi::TextureViewHandle view{};
            rhi::TextureViewHandle view2{};
            rhi::BufferHandle buffer{};

            void Execute(rhi::Device* device)
            {
                if (device == nullptr)
                {
                    return;
                }
                if (view2.IsValid())
                {
                    device->DestroyTextureView(view2);
                }
                if (view.IsValid())
                {
                    device->DestroyTextureView(view);
                }
                if (texture.IsValid())
                {
                    device->DestroyTexture(texture);
                }
                if (buffer.IsValid())
                {
                    device->DestroyBuffer(buffer);
                }
            }
        };

        [[nodiscard]] Span<RenderGraphResource* const> ResourceSpan() const
        {
            return Span<RenderGraphResource* const>(m_resources.Data(), m_resources.Size());
        }

        // This frame's GPU profiler, made when first needed; null when nothing is measured. The
        // slot the frame's queries go in is the frame's own (the deferred deletions' slot), so a
        // slot's results are read when it comes round, its GPU work done.
        [[nodiscard]] GraphProfiler* BeginGpuProfiling(rhi::CommandEncoder& encoder)
        {
            if (m_gpuProfiler.Get() == nullptr)
            {
                if (m_gpuProfilerUnavailable || m_device == nullptr || !profiler::Profiler::Get().Armed())
                {
                    return nullptr;
                }
                m_gpuProfiler = MakeUnique<GraphProfiler>(*m_allocator, *m_allocator);
                if (!m_gpuProfiler->Init(*m_device, static_cast<u32>(m_deferredDeletions.Size())).IsOk())
                {
                    m_gpuProfiler.Reset();
                    m_gpuProfilerUnavailable = true; // no timestamps here (a browser): CPU scopes only
                    return nullptr;
                }
            }
            const u32 slot = static_cast<u32>(m_frameIndex) % static_cast<u32>(m_deferredDeletions.Size());
            return m_gpuProfiler->BeginFrame(encoder, slot) ? m_gpuProfiler.Get() : nullptr;
        }

        [[nodiscard]] Array<DeferredDeletion>& DeferredSlot()
        {
            const i32 slot = m_frameIndex % static_cast<i32>(m_deferredDeletions.Size());
            return m_deferredDeletions[static_cast<usize>(slot)];
        }

        void FlushDeferred(i32 frameIndex)
        {
            const i32 slot = frameIndex % static_cast<i32>(m_deferredDeletions.Size());
            Array<DeferredDeletion>& deletions = m_deferredDeletions[static_cast<usize>(slot)];
            for (DeferredDeletion& d : deletions)
            {
                d.Execute(m_device);
            }
            deletions.Clear();
        }

        // Validate a handle (bounds and generation); null on mismatch.
        [[nodiscard]] RenderGraphResource* ResolveChecked(RGHandle handle)
        {
            if (!handle.IsValid() || handle.index >= m_resources.Size())
            {
                return nullptr;
            }
            RenderGraphResource* const* res = m_handles.Get(handle);
            return res != nullptr ? *res : nullptr;
        }
        // Validate a handle (bounds only; ignores generation), for mutators.
        [[nodiscard]] RenderGraphResource* Resolve(RGHandle handle)
        {
            if (!handle.IsValid() || handle.index >= m_resources.Size())
            {
                return nullptr;
            }
            return m_resources[handle.index];
        }

        // The pool names the resource; its slot is the resource's place in m_resources, so the
        // compile walks a dense array and a handle kept past a recycle resolves to nothing.
        RGHandle AddResource(RenderGraphResource* res)
        {
            const RGHandle handle = m_handles.Allocate(res);
            while (m_resources.Size() <= handle.index)
            {
                m_resources.PushBack(nullptr);
            }
            m_resources[handle.index] = res;
            res->handle = handle;
            return handle;
        }

        // A record for a new resource: one a reset let go, begun again, or a fresh one.
        RenderGraphResource* NewResource(StringView name, RGResourceType type,
                                         RGResourceLifetime lifetime)
        {
            if (m_freeResources.IsEmpty())
            {
                return (*m_allocator).New<RenderGraphResource>(*m_allocator, name, type, lifetime);
            }
            RenderGraphResource* res = m_freeResources.Back();
            m_freeResources.PopBack();
            res->Begin(name, type, lifetime);
            return res;
        }

        template <typename Setup>
        PassHandle AddPassOfType(StringView name, RGPassType type, Setup&& setup)
        {
            RenderGraphPass* pass = nullptr;
            if (!m_freePasses.IsEmpty())
            {
                pass = m_freePasses.Back();
                m_freePasses.PopBack();
                pass->Begin(name, type);
            }
            else
            {
                pass = (*m_allocator).New<RenderGraphPass>(*m_allocator, name, type);
            }
            PassBuilder builder(*pass);
            setup(builder);
            const u32 idx = static_cast<u32>(m_passes.Size());
            m_passes.PushBack(pass);
            return PassHandle{idx};
        }

        void ClearPasses()
        {
            for (RenderGraphPass* p : m_passes)
            {
                p->Release();
                m_freePasses.PushBack(p);
            }
            m_passes.Clear();
            m_executionOrder.Clear();
        }

        void RecycleNonPersistent()
        {
            for (usize i = 0; i < m_resources.Size(); ++i)
            {
                RenderGraphResource* res = m_resources[i];
                if (res == nullptr)
                {
                    continue;
                }
                if (res->lifetime != RGResourceLifetime::Persistent)
                {
                    (void)m_handles.Free(res->handle);
                    res->persistentData.Reset();
                    m_freeResources.PushBack(res);
                    m_resources[i] = nullptr;
                }
                else
                {
                    res->ResetTracking();
                }
            }
        }

        // === compilation pipeline ===
        void BuildResourceReferences()
        {
            for (usize passIdx = 0; passIdx < m_passes.Size(); ++passIdx)
            {
                RenderGraphPass* pass = m_passes[passIdx];
                const PassHandle passHandle{static_cast<u32>(passIdx)};

                for (const RGResourceAccess& access : pass->accesses)
                {
                    if (!access.handle.IsValid() || access.handle.index >= m_resources.Size())
                    {
                        continue;
                    }
                    RenderGraphResource* res = m_resources[access.handle.index];
                    if (res == nullptr)
                    {
                        continue;
                    }

                    ++res->refCount;
                    if (res->firstUsePass < 0 || static_cast<i32>(passIdx) < res->firstUsePass)
                    {
                        res->firstUsePass = static_cast<i32>(passIdx);
                    }
                    if (static_cast<i32>(passIdx) > res->lastUsePass)
                    {
                        res->lastUsePass = static_cast<i32>(passIdx);
                    }
                    if (access.IsWrite())
                    {
                        res->firstWriter = passHandle;
                    }
                    if (access.IsRead())
                    {
                        res->lastReader = passHandle;
                    }
                }
            }
        }

        // Each pass's reads and writes, gathered once for the culling and the ordering.
        void GatherAccesses()
        {
            ClearEach(m_inputs, m_passes.Size());
            ClearEach(m_outputs, m_passes.Size());
            for (usize i = 0; i < m_passes.Size(); ++i)
            {
                m_passes[i]->GetInputs(m_inputs[i]);
                m_passes[i]->GetOutputs(m_outputs[i]);
            }
        }

        // Empties the first `count` arrays, adding those missing; each keeps its capacity.
        template <typename T>
        void ClearEach(Array<Array<T>>& arrays, usize count)
        {
            while (arrays.Size() < count)
            {
                arrays.PushBack(Array<T>(*m_allocator));
            }
            for (usize i = 0; i < count; ++i)
            {
                arrays[i].Clear();
            }
        }

        void CullPasses()
        {
            for (RenderGraphPass* pass : m_passes)
            {
                pass->isCulled = true;
            }
            for (RenderGraphPass* pass : m_passes)
            {
                if (pass->ShouldSurviveCulling())
                {
                    pass->isCulled = false;
                }
            }

            // Passes writing imported resources with a final state stay alive.
            for (usize passIdx = 0; passIdx < m_passes.Size(); ++passIdx)
            {
                RenderGraphPass* pass = m_passes[passIdx];
                if (!pass->isCulled)
                {
                    continue;
                }
                for (const RGResourceAccess& output : m_outputs[passIdx])
                {
                    if (output.handle.IsValid() && output.handle.index < m_resources.Size())
                    {
                        RenderGraphResource* res = m_resources[output.handle.index];
                        if (res != nullptr && res->finalState.HasValue())
                        {
                            pass->isCulled = false;
                            break;
                        }
                    }
                }
            }

            // Backward propagation: a live pass keeps its overlapping upstream writers alive.
            bool changed = true;
            while (changed)
            {
                changed = false;
                for (usize passIdx = 0; passIdx < m_passes.Size(); ++passIdx)
                {
                    if (m_passes[passIdx]->isCulled)
                    {
                        continue;
                    }

                    for (const RGResourceAccess& input : m_inputs[passIdx])
                    {
                        if (!input.handle.IsValid() || input.handle.index >= m_resources.Size())
                        {
                            continue;
                        }
                        for (usize i = m_passes.Size(); i-- > 0;)
                        {
                            RenderGraphPass* candidate = m_passes[i];
                            if (!candidate->isCulled)
                            {
                                continue;
                            }
                            // The resource's own mip and layer counts: a range's count of 0 means
                            // "to the end", which the default of one mip read as nothing past mip 0.
                            if (AnyOverlap(m_outputs[i], input))
                            {
                                candidate->isCulled = false;
                                changed = true;
                            }
                        }
                    }
                }
            }
        }

        // Each pass waits for what it must follow on every resource it touches: a read waits for
        // the last earlier writer of what it reads (read after write); a write waits for the last
        // earlier writer (write after write) and for every earlier reader since that writer (write
        // after read). Edges only point back in declaration order, so the declared order always
        // satisfies them: the sort may move independent passes, never one hazard past another.
        void BuildDependencies()
        {
            const usize passCount = m_passes.Size();
            for (usize passIdx = 0; passIdx < passCount; ++passIdx)
            {
                RenderGraphPass* pass = m_passes[passIdx];
                if (pass->isCulled)
                {
                    continue;
                }

                for (const RGResourceAccess& readAccess : m_inputs[passIdx])
                {
                    if (!IsTrackedAccess(readAccess))
                    {
                        continue;
                    }
                    // Every writer it reads from, nearest first, until each subresource it reads
                    // has its last one: a range written in parts by several passes (a mip each)
                    // orders the reader after all of them, not after the nearest alone.
                    CoverageOf(readAccess, m_coverage);
                    for (usize j = passIdx; j-- > 0 && m_coverage.left > 0;)
                    {
                        if (!m_passes[j]->isCulled && Cover(m_coverage, m_outputs[j], readAccess))
                        {
                            AddDependencyIfNew(*pass, PassHandle{static_cast<u32>(j)});
                        }
                    }
                }

                for (const RGResourceAccess& writeAccess : m_outputs[passIdx])
                {
                    if (!IsTrackedAccess(writeAccess))
                    {
                        continue;
                    }
                    for (usize j = passIdx; j-- > 0;)
                    {
                        if (m_passes[j]->isCulled)
                        {
                            continue;
                        }
                        const bool wrote = AnyOverlap(m_outputs[j], writeAccess);
                        if (wrote || AnyOverlap(m_inputs[j], writeAccess))
                        {
                            AddDependencyIfNew(*pass, PassHandle{static_cast<u32>(j)});
                        }
                        if (wrote) // readers before it are ordered before it already
                        {
                            break;
                        }
                    }
                }
            }
        }

        [[nodiscard]] bool IsTrackedAccess(const RGResourceAccess& access) const noexcept
        {
            return access.handle.IsValid() && access.handle.index < m_resources.Size();
        }

        // Whether any of `accesses` touches the resource and subresources `access` does.
        // The (mip, layer) cells a read covers, and which of them have no writer found yet.
        struct ReadCoverage
        {
            u32 baseMip = 0;
            u32 mips = 1;
            u32 baseLayer = 0;
            u32 layers = 1;
            Array<u8> open; // one per cell, mip-major; 1 while no writer covers it
            usize left = 0;
        };
        // Sets `c` to the cells `read` covers, every one still open.
        void CoverageOf(const RGResourceAccess& read, ReadCoverage& c) const
        {
            const RenderGraphResource* res = m_resources[read.handle.index];
            const u32 totalMips = res != nullptr ? res->TotalMipLevels() : 1u;
            const u32 totalLayers = res != nullptr ? res->TotalArrayLayers() : 1u;
            const RGSubresourceRange& r = read.subresource;
            c.baseMip = r.baseMipLevel;
            c.mips = r.mipLevelCount == 0 ? (totalMips > r.baseMipLevel ? totalMips - r.baseMipLevel : 1u) : r.mipLevelCount;
            c.baseLayer = r.baseArrayLayer;
            c.layers = r.arrayLayerCount == 0 ? (totalLayers > r.baseArrayLayer ? totalLayers - r.baseArrayLayer : 1u) : r.arrayLayerCount;
            c.left = static_cast<usize>(c.mips) * c.layers;
            c.open.Clear();
            c.open.Resize(c.left, u8{1});
        }
        // Marks the cells of `coverage` that `outputs` write (same resource); true when it found
        // any still open, that is, this pass is the last writer of some of what is read.
        [[nodiscard]] bool Cover(ReadCoverage& coverage, const Array<RGResourceAccess>& outputs,
                                 const RGResourceAccess& read) const
        {
            const RenderGraphResource* res = m_resources[read.handle.index];
            const u32 totalMips = res != nullptr ? res->TotalMipLevels() : 1u;
            const u32 totalLayers = res != nullptr ? res->TotalArrayLayers() : 1u;
            bool any = false;
            for (const RGResourceAccess& w : outputs)
            {
                if (w.handle != read.handle)
                {
                    continue;
                }
                const RGSubresourceRange& r = w.subresource;
                const u32 wMipEnd = r.mipLevelCount == 0 ? totalMips : r.baseMipLevel + r.mipLevelCount;
                const u32 wLayerEnd = r.arrayLayerCount == 0 ? totalLayers : r.baseArrayLayer + r.arrayLayerCount;
                const bool all = r.IsAll();
                for (u32 m = 0; m < coverage.mips; ++m)
                {
                    const u32 mip = coverage.baseMip + m;
                    if (!all && (mip < r.baseMipLevel || mip >= wMipEnd))
                    {
                        continue;
                    }
                    for (u32 l = 0; l < coverage.layers; ++l)
                    {
                        const u32 layer = coverage.baseLayer + l;
                        if (!all && (layer < r.baseArrayLayer || layer >= wLayerEnd))
                        {
                            continue;
                        }
                        u8& cell = coverage.open[static_cast<usize>(m) * coverage.layers + l];
                        if (cell != 0)
                        {
                            cell = 0;
                            --coverage.left;
                            any = true;
                        }
                    }
                }
            }
            return any;
        }

        [[nodiscard]] bool AnyOverlap(const Array<RGResourceAccess>& accesses,
                                      const RGResourceAccess& access) const noexcept
        {
            const RenderGraphResource* res = m_resources[access.handle.index];
            const u32 totalMips = res != nullptr ? res->TotalMipLevels() : 1u;
            const u32 totalLayers = res != nullptr ? res->TotalArrayLayers() : 1u;
            for (const RGResourceAccess& other : accesses)
            {
                if (other.handle == access.handle &&
                    (access.subresource.IsAll() || other.subresource.IsAll() ||
                     access.subresource.Overlaps(other.subresource, totalMips, totalLayers)))
                {
                    return true;
                }
            }
            return false;
        }

        static void AddDependencyIfNew(RenderGraphPass& pass, PassHandle dep)
        {
            for (PassHandle existing : pass.dependencies)
            {
                if (existing == dep)
                {
                    return;
                }
            }
            pass.dependencies.PushBack(dep);
        }

        [[nodiscard]] Status TopologicalSort()
        {
            m_executionOrder.Clear();
            const usize passCount = m_passes.Size();

            ClearEach(m_dependents, passCount);
            m_waitingFor.Clear();
            m_waitingFor.Resize(passCount, 0);

            for (usize i = 0; i < passCount; ++i)
            {
                RenderGraphPass* pass = m_passes[i];
                if (pass->isCulled)
                {
                    continue;
                }
                for (PassHandle dep : pass->dependencies)
                {
                    if (dep.IsValid() && dep.index < passCount)
                    {
                        m_dependents[dep.index].PushBack(static_cast<i32>(i));
                        ++m_waitingFor[i];
                    }
                }
            }

            m_ready.Clear();
            for (usize i = 0; i < passCount; ++i)
            {
                if (!m_passes[i]->isCulled && m_waitingFor[i] == 0)
                {
                    m_ready.PushBack(static_cast<i32>(i));
                }
            }

            while (!m_ready.IsEmpty())
            {
                const i32 node = m_ready[0];
                m_ready.RemoveAt(0);
                m_executionOrder.PushBack(node);
                m_passes[static_cast<usize>(node)]->executionOrder =
                    static_cast<i32>(m_executionOrder.Size()) - 1;

                for (i32 neighbor : m_dependents[static_cast<usize>(node)])
                {
                    if (--m_waitingFor[static_cast<usize>(neighbor)] == 0)
                    {
                        m_ready.PushBack(neighbor);
                    }
                }
            }

            usize nonCulled = 0;
            for (RenderGraphPass* p : m_passes)
            {
                if (!p->isCulled)
                {
                    ++nonCulled;
                }
            }
            return m_executionOrder.Size() == nonCulled ? Status{}
                                                        : Status{ErrorCode::Unknown}; // cycle
        }

        void AllocateTransientResources()
        {
            // Tally transient texture allocations this frame so a failure (GPU out of memory, too many
            // allocations) surfaces with graph context: how many were freshly allocated and how many
            // served from the pool, and the first resource and size that failed. See the per-frame
            // warning below.
            u32 freshAllocs = 0, allocFails = 0, poolHits = 0;
            StringView firstFailName;
            u32 firstFailW = 0, firstFailH = 0;

            for (RenderGraphResource* res : m_resources)
            {
                if (res == nullptr || res->lifetime != RGResourceLifetime::Transient ||
                    res->refCount == 0)
                {
                    continue;
                }

                if (res->resourceType == RGResourceType::Texture && m_device != nullptr)
                {
                    rhi::TextureDesc rhiDesc = res->textureDesc.ToTextureDesc(res->name.AsView());
                    rhi::TextureHandle tex{};
                    rhi::TextureViewHandle view{};
                    u64 pooledGen = 0;
                    if (m_texturePool.Get() != nullptr &&
                        m_texturePool->TryAcquire(rhiDesc, tex, view, pooledGen))
                    {
                        ++poolHits;
                        res->texture = tex;
                        res->textureView = view;
                        res->TakeExtent(&rhiDesc);
                        res->textureGeneration = pooledGen; // reused physical texture keeps its id
                        if (rhi::IsDepthFormat(res->textureDesc.format) &&
                            rhi::HasStencil(res->textureDesc.format))
                        {
                            rhi::TextureViewDesc depthDesc{};
                            depthDesc.aspect = rhi::TextureAspect::DepthOnly;
                            depthDesc.label = u8"RGDepthOnlyView";
                            rhi::TextureViewHandle depthOnly{};
                            if (m_device->CreateTextureView(tex, depthDesc, depthOnly).IsOk())
                            {
                                res->depthOnlyView = depthOnly;
                            }
                        }
                    }
                    else
                    {
                        ++freshAllocs;
                        if (!res->AllocateTexture(*m_device).IsOk())
                        {
                            ++allocFails;
                            if (firstFailName.IsEmpty())
                            {
                                firstFailName = res->name.AsView();
                                firstFailW = res->textureDesc.width;
                                firstFailH = res->textureDesc.height;
                            }
                        }
                        res->textureGeneration =
                            ++m_nextTransientGeneration; // freshly created: a new id
                    }
                }
                else if (res->resourceType == RGResourceType::Buffer && m_device != nullptr)
                {
                    if (m_bufferPool.Get() != nullptr &&
                        m_bufferPool->TryAcquire(res->bufferDesc, res->buffer))
                    {
                        res->lastKnownState = rhi::ResourceState::Undefined;
                        continue;
                    }
                    (void)res->AllocateBuffer(*m_device);
                }
            }

            // One warning per frame that had any transient-texture allocation failure (GPU resource
            // exhaustion). `fresh` counts new allocations attempted this frame (pool misses), `poolHit`
            // those reused from the transient pool. Sustained firing indicates a GPU-memory leak.
            if (allocFails > 0)
            {
                LOG_WARNING(
                    u8"RenderGraph",
                    u8"transient alloc FAILED {}/{} (poolHit={}); first fail '{}' {}x{}",
                    allocFails, freshAllocs, poolHits, firstFailName, firstFailW, firstFailH);
            }
        }

        void ReturnTransientResources()
        {
            Array<DeferredDeletion>& deletions = DeferredSlot();
            for (RenderGraphResource* res : m_resources)
            {
                if (res == nullptr || res->lifetime != RGResourceLifetime::Transient)
                {
                    continue;
                }

                if (res->resourceType == RGResourceType::Texture && res->texture.IsValid())
                {
                    // Only pool a fully valid texture. A texture with a null view (a partial or failed
                    // allocation) must never re-enter the pool: a later TryAcquire would hand it back and
                    // ExecuteRenderPass would drop that attachment, desyncing the render-pass signature
                    // from the pipelines and bundles permanently, keyed by size. Destroy it instead.
                    if (m_texturePool.Get() != nullptr && res->textureView.IsValid())
                    {
                        const rhi::TextureDesc rhiDesc =
                            res->textureDesc.ToTextureDesc(res->name.AsView());
                        m_texturePool->ReturnToPool(rhiDesc, res->texture, res->textureView,
                                                    res->textureGeneration);
                        if (res->depthOnlyView.IsValid())
                        {
                            DeferredDeletion d{};
                            d.view = res->depthOnlyView;
                            deletions.PushBack(d);
                        }
                    }
                    else
                    {
                        DeferredDeletion d{};
                        d.texture = res->texture;
                        d.view = res->textureView;
                        d.view2 = res->depthOnlyView;
                        deletions.PushBack(d);
                    }
                    res->texture = {};
                    res->textureView = {};
                    res->depthOnlyView = {};
                }
                else if (res->resourceType == RGResourceType::Buffer && res->buffer.IsValid())
                {
                    if (m_bufferPool.Get() != nullptr)
                    {
                        m_bufferPool->ReturnToPool(res->bufferDesc, res->buffer);
                    }
                    else
                    {
                        DeferredDeletion d{};
                        d.buffer = res->buffer;
                        deletions.PushBack(d);
                    }
                    res->buffer = {};
                }
            }
        }

        // === pass execution ===
        // The view a colour target draws through: the texture's own, or its twin.
        rhi::TextureViewHandle TargetView(const RGColorTarget& target)
        {
            return target.alternateView ? GetAlternateView(target.handle)
                                        : GetTextureView(target.handle);
        }

        rhi::TextureViewHandle CreateSubresourceView(RGHandle handle, RGSubresourceRange subresource)
        {
            if (m_device == nullptr)
            {
                return {};
            }
            rhi::TextureHandle texture = GetTexture(handle);
            if (!texture.IsValid())
            {
                return {};
            }

            rhi::TextureViewDesc viewDesc{};
            viewDesc.baseMipLevel = subresource.baseMipLevel;
            viewDesc.mipLevelCount =
                subresource.mipLevelCount == 0 ? 1u : subresource.mipLevelCount;
            viewDesc.baseArrayLayer = subresource.baseArrayLayer;
            viewDesc.arrayLayerCount =
                subresource.arrayLayerCount == 0 ? 1u : subresource.arrayLayerCount;
            viewDesc.dimension = viewDesc.arrayLayerCount == 1
                                     ? rhi::TextureViewDimension::Texture2D
                                     : rhi::TextureViewDimension::Texture2DArray;
            rhi::TextureViewHandle view{};
            if (m_device->CreateTextureView(texture, viewDesc, view).IsOk())
            {
                m_subresourceViews.PushBack(view);
                return view;
            }
            return {};
        }

        // The full-target render area for a pass, from an attachment's resolved dimensions (the
        // transient desc, else the backing texture). Used to set the parent pass's viewport and
        // scissor before ExecuteBundles: render bundles inherit viewport/scissor from the parent
        // pass (WebGPU and DX12 bundles cannot set them), so the parent must. Returns false if no
        // attachment yields dimensions.
        [[nodiscard]] bool PassRenderArea(RenderGraphPass& pass, u32& outW, u32& outH)
        {
            auto fromHandle = [&](RGHandle h, u32& w, u32& h2) -> bool
            {
                if (RenderGraphResource* res = Resolve(h))
                {
                    if (res->textureDesc.width > 0 && res->textureDesc.height > 0)
                    {
                        w = res->textureDesc.width;
                        h2 = res->textureDesc.height;
                        return true;
                    }
                }
                if (rhi::TextureViewHandle v = GetTextureView(h); v && m_device != nullptr)
                {
                    const rhi::TextureDesc* d = m_device->Describe(m_device->TextureOf(v));
                    if (d != nullptr && d->width > 0 && d->height > 0)
                    {
                        w = d->width;
                        h2 = d->height;
                        return true;
                    }
                }
                return false;
            };
            for (const RGColorTarget& ct : pass.colorTargets)
            {
                if (fromHandle(ct.handle, outW, outH))
                {
                    return true;
                }
            }
            if (pass.depthTarget.HasValue())
            {
                if (fromHandle(pass.depthTarget.Value().handle, outW, outH))
                {
                    return true;
                }
            }
            return false;
        }

        void ExecuteRenderPass(RenderGraphPass& pass, rhi::CommandEncoder& encoder)
        {
            const bool hasBundles = static_cast<bool>(pass.bundleCallback);
            if (!static_cast<bool>(pass.executeCallback) && !hasBundles)
            {
                return;
            }

            // If any declared color/depth attachment failed to resolve to a view (a transient
            // allocation failure during a rapid viewport resize, or an unready imported target), skip
            // the whole pass. Beginning it with only the surviving attachments would shift or reduce
            // the color-attachment count and formats away from the fixed signature the pipelines and
            // secondary bundles were recorded for, causing validation errors (vkCmdExecuteCommands,
            // colorAttachmentCount, a zero renderArea) and corrupt output. Dropping one frame's pass
            // is better.
            for (const RGColorTarget& ct : pass.colorTargets)
            {
                if (!TargetView(ct).IsValid())
                {
                    return;
                }
            }
            if (pass.depthTarget.HasValue() &&
                !GetTextureView(pass.depthTarget.Value().handle).IsValid())
            {
                return;
            }

            // A bundle pass records its bundles now (encoder in recording state, before the pass
            // begins); the graph then begins with secondary contents and replays them. Done before
            // building the pass desc so the encoder is still recording.
            Array<rhi::RenderBundle*>& bundles = m_bundles;
            bundles.Clear();
            if (hasBundles)
            {
                pass.bundleCallback(encoder, bundles);
            }

            rhi::RenderPassDesc rpDesc{};
            rpDesc.label = pass.name.AsView();
            if (hasBundles)
            {
                rpDesc.contents = rhi::RenderPassContents::SecondaryCommandBuffers;
            }

            for (usize i = 0; i < pass.colorTargets.Size(); ++i)
            {
                const RGColorTarget& ct = pass.colorTargets[i];
                rhi::TextureViewHandle view = TargetView(ct);
                if (!view.IsValid())
                {
                    continue;
                }
                if (!ct.subresource.IsAll())
                {
                    if (rhi::TextureViewHandle subView =
                            CreateSubresourceView(ct.handle, ct.subresource))
                    {
                        view = subView;
                    }
                }
                rhi::ColorAttachment attachment{};
                attachment.view = view;
                attachment.loadOp = ct.loadOp;
                attachment.storeOp = ct.storeOp;
                attachment.clearValue = ct.clearValue;
                // MSAA hardware resolve: the multisampled `view` resolves into the resolve
                // target's view at pass end. Full-subresource only (resolve of a mip/slice
                // subrange is not needed by the scene pass).
                if (ct.resolveHandle.IsValid())
                {
                    if (rhi::TextureViewHandle resolveView = GetTextureView(ct.resolveHandle))
                    {
                        attachment.resolveTarget = resolveView;
                    }
                }
                rpDesc.colorAttachments.Add(attachment);
            }

            if (pass.depthTarget.HasValue())
            {
                const RGDepthTarget& dt = pass.depthTarget.Value();
                rhi::TextureViewHandle view = GetTextureView(dt.handle);
                if (view.IsValid())
                {
                    if (!dt.subresource.IsAll())
                    {
                        if (rhi::TextureViewHandle subView =
                                CreateSubresourceView(dt.handle, dt.subresource))
                        {
                            view = subView;
                        }
                    }
                    rhi::DepthStencilAttachment dsa{};
                    dsa.view = view;
                    dsa.depthLoadOp = dt.depthLoadOp;
                    dsa.depthStoreOp = dt.depthStoreOp;
                    dsa.depthClearValue = dt.depthClearValue;
                    dsa.depthReadOnly = dt.readOnly;
                    dsa.stencilLoadOp = dt.stencilLoadOp;
                    dsa.stencilStoreOp = dt.stencilStoreOp;
                    dsa.stencilClearValue = dt.stencilClearValue;
                    rpDesc.depthStencilAttachment = dsa;
                }
            }

            rhi::RenderPassEncoder* rp = encoder.BeginRenderPass(rpDesc);
            // Viewport/scissor: a per-pass override (split-screen sub-rect) if set, else the full
            // attachment. Set here for bundle passes (bundles inherit it from the parent, since
            // WebGPU and DX12 cannot set it inside a bundle); a plain execute callback may rely on it.
            i32 vpX = 0, vpY = 0;
            u32 vpW = 0, vpH = 0;
            if (pass.hasViewport)
            {
                vpX = pass.viewportX;
                vpY = pass.viewportY;
                vpW = pass.viewportW;
                vpH = pass.viewportH;
            }
            else
            {
                (void)PassRenderArea(pass, vpW, vpH);
            }
            if (vpW > 0 && vpH > 0)
            {
                rp->SetViewport(static_cast<f32>(vpX), static_cast<f32>(vpY), static_cast<f32>(vpW),
                                static_cast<f32>(vpH));
                rp->SetScissor(vpX, vpY, vpW, vpH);
            }
            if (hasBundles)
            {
                if (!bundles.IsEmpty())
                {
                    rp->ExecuteBundles(
                        Span<rhi::RenderBundle* const>{bundles.Data(), bundles.Size()});
                    bundles.Clear(); // the pass's owner keeps them, not this list
                }
            }
            else
            {
                pass.executeCallback(*rp);
            }
            rp->End();
        }

        void ExecuteComputePass(RenderGraphPass& pass, rhi::CommandEncoder& encoder)
        {
            if (!static_cast<bool>(pass.computeCallback))
            {
                return;
            }
            rhi::ComputePassEncoder* cp = encoder.BeginComputePass(pass.name.AsView());
            pass.computeCallback(*cp);
            cp->End();
        }

        void ExecuteCopyPass(RenderGraphPass& pass, rhi::CommandEncoder& encoder)
        {
            if (!static_cast<bool>(pass.copyCallback))
            {
                return;
            }
            pass.copyCallback(encoder);
        }
        IAllocator* m_allocator;

        rhi::Device* m_device;
        RenderGraphConfig m_config;
        Array<RenderGraphResource*> m_resources;
        HandlePool<RGResourceTag, RenderGraphResource*> m_handles; // slot = index in m_resources
        Array<RenderGraphPass*> m_passes;
        Array<i32> m_executionOrder;
        Array<i32> m_finalAfter; // per resource: the execution position it takes its final state after

        // What compiling works in, kept between frames: a graph is compiled every frame, and arrays
        // made anew each time would be allocated and freed every frame.
        Array<Array<RGResourceAccess>> m_inputs{*m_allocator};  // per pass: what it reads
        Array<Array<RGResourceAccess>> m_outputs{*m_allocator}; // per pass: what it writes
        ReadCoverage m_coverage{.open = Array<u8>(*m_allocator)};
        Array<Array<i32>> m_dependents{*m_allocator}; // per pass: the passes that wait for it
        Array<i32> m_waitingFor{*m_allocator};        // per pass: how many it still waits for
        Array<i32> m_ready{*m_allocator};
        bool m_isCompiled = false;
        // The profiler's half in the graph: made the first frame the
        // profiler is armed, where the device has timestamps.
        UniquePtr<GraphProfiler> m_gpuProfiler;
        bool m_gpuProfilerUnavailable = false;
        ProfileNames m_profileNames{*m_allocator};
        BarrierSolver m_barrierSolver;
        UniquePtr<TransientTexturePool> m_texturePool;
        UniquePtr<TransientBufferPool> m_bufferPool;
        // The records of the passes and resources a reset lets go, for the next frame's: a graph is
        // declared anew every frame, and records made anew each time were allocated every frame.
        Array<RenderGraphPass*> m_freePasses{*m_allocator};
        Array<RenderGraphResource*> m_freeResources{*m_allocator};
        Array<rhi::RenderBundle*> m_bundles{*m_allocator}; // a bundle pass's, while it records
        Array<Array<DeferredDeletion>> m_deferredDeletions;
        Array<rhi::TextureViewHandle> m_subresourceViews;
        i32 m_frameIndex = 0;
        u32 m_outputWidth = 1920;
        u32 m_outputHeight = 1080;
        u64 m_nextTransientGeneration =
            0; // monotonic id stamped on each freshly created transient texture
    };
}
