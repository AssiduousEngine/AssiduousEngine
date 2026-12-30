// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Render - foundation.render:pipeline implementation unit.
module;
#include "Core/Prelude.h"
#include "Profiler/Profiler.h"

module foundation.render;

import foundation.core;
import foundation.rhi;
import foundation.rendergraph;
import foundation.profiler;
import foundation.scene; // SceneKey
import :data;
import :views;
import :cluster_system;
import :tonemap;
import :shadows;
import :ibl;
import :probes;
import :bloom;
import :taa;
import :ao;
import :ssr;
import :fxaa;
import :debug_draw;
import :debug_pass;
import :decal_pass;
import :sky;
import :picking;

using namespace foundation::core;
namespace rendergraph = foundation::rendergraph;
namespace rhi = foundation::rhi;

namespace foundation::render
{
    namespace
    {
        // An image of the target's format at the view's size, standing in for the target until a
        // later pass copies it there; with the format's twin as an alternate view when the view's
        // post tonemap pass draws through it.
        rendergraph::RGTextureDesc IntermediateDesc(const RenderView& view, bool encodedBlending)
        {
            rendergraph::RGTextureDesc desc(view.TargetFormat(), view.Width(), view.Height());
            if (encodedBlending)
            {
                desc.alternateViewFormat = rhi::SrgbTwin(view.TargetFormat());
            }
            return desc;
        }
    }

    void Renderer::PrepareFrame(u32 maxDraws, u32 frameIndex)
    {
        (void)maxDraws;
        (void)frameIndex;
    }

    void Renderer::ResolveDepthOnly(const RenderRecordContext& ctx, Span<const DrawItem> items,
                                    Array<ResolvedDraw>& out)
    {
        (void)ctx;
        (void)items;
        (void)out;
    }

    void Renderer::ResolvePickIds(const RenderRecordContext& ctx, Span<const DrawItem> items,
                                  Array<ResolvedDraw>& out)
    {
        (void)ctx;
        (void)items;
        (void)out;
    }

    void Renderer::SetShadowMap(rhi::TextureViewHandle shadowMap, u64 generation)
    {
        (void)shadowMap;
        (void)generation;
    }

    void Renderer::SetShadowAtlas(rhi::TextureViewHandle atlas, u64 generation, u32 passCount)
    {
        (void)atlas;
        (void)generation;
        (void)passCount;
    }

    void Renderer::SetProbes(rhi::TextureViewHandle cubeArray, rhi::BufferHandle probeBuffer, u32 count)
    {
        (void)cubeArray;
        (void)probeBuffer;
        (void)count;
    }

    void Renderer::UploadLocalShadows(Span<const GpuLocalShadow> shadows, u32 frameIndex)
    {
        (void)shadows;
        (void)frameIndex;
    }

    void Renderer::UploadSkinning(Span<const ExtractedScene* const> scenes, rhi::CommandEncoder& encoder)
    {
        (void)scenes;
        (void)encoder;
    }
    void RendererRegistry::Register(Renderer* renderer)
    {
        if (renderer == nullptr)
        {
            return;
        }
        usize id = m_byId.Size();
        for (usize i = 0; i < m_byId.Size(); ++i)
        {
            if (m_byId[i] == nullptr)
            {
                id = i;
                break;
            }
        }
        if (id == m_byId.Size())
        {
            m_byId.PushBack(renderer);
        }
        else
        {
            m_byId[id] = renderer;
        }
        renderer->SetRendererId(static_cast<u16>(id));
        m_unique.PushBack(renderer);
    }

    void RendererRegistry::Unregister(Renderer* renderer)
    {
        for (usize i = 0; i < m_unique.Size(); ++i)
        {
            if (m_unique[i] == renderer)
            {
                m_unique.RemoveAt(i);
                m_byId[renderer->RendererId()] = nullptr;
                return;
            }
        }
    }

    Renderer* RendererRegistry::ById(u16 id) const noexcept
    {
        return (id < m_byId.Size()) ? m_byId[id] : nullptr;
    }

    Span<Renderer* const> RendererRegistry::Unique() const noexcept
    {
        return Span<Renderer* const>{m_unique.Data(), m_unique.Size()};
    }
    void ForwardPass::BeginFrame(u32 frameIndex)
    {
        if (!HasGlobalJobSystem())
        {
            return;
        }
        if (!EnsureWorkerPools(GlobalJobs().SlotCount()))
        {
            return;
        }
        const u32 base = frameIndex * m_workerSlots;
        for (u32 s = 0; s < m_workerSlots; ++s)
        {
            if (m_workerPools[base + s] != nullptr)
            {
                m_workerPools[base + s]->Reset();
            }
        }
    }

    void ForwardPass::DeclarePass(const RenderView& view, const RendererRegistry& registry,
                                  rendergraph::RenderGraph& graph, u32 frameIndex, u32 viewIndex,
                                  rendergraph::RGHandle colorH, rendergraph::RGHandle depth,
                                  bool clearColor, rhi::TextureFormat colorFormat,
                                  rendergraph::RGHandle normalH, rendergraph::RGHandle velocityH,
                                  rendergraph::RGHandle materialH, rendergraph::RGHandle albedoH,
                                  const Float4x4& prevViewProj,
                                  Float2 jitter, Float2 prevJitter, const ClusterBinding& cluster,
                                  const ShadowBinding& shadow, const IblBinding& ibl,
                                  rhi::LoadOp depthLoad, rendergraph::RGSubresourceRange colorSub,
                                  rendergraph::RGHandle probeHandle, bool probeValid, u32 probeBase,
                                  u32 probeCount)
    {
        if (view.Width() == 0 || view.Height() == 0)
        {
            return;
        }

        const rhi::LoadOp colorLoad = clearColor ? rhi::LoadOp::Clear : rhi::LoadOp::Load;
        graph.AddRenderPass(
            u8"forward",
            [this, &view, &registry, depth, colorH, normalH, velocityH, materialH, albedoH, colorLoad,
             colorFormat, frameIndex, viewIndex, prevViewProj, jitter, prevJitter, cluster, shadow,
             ibl, depthLoad, colorSub, probeHandle, probeValid, probeBase,
             probeCount](rendergraph::PassBuilder& b)
            {
                // colorSub targets a single layer when capturing into a cube-array face (the default {} is the whole target).
                b.SetColorTarget(0, colorH, colorLoad, rhi::StoreOp::Store, view.Settings().clear,
                                 colorSub);
                // MRT G-buffer aux (cleared each view): view-space normal, motion vector, roughness and metallic (SSR).
                b.SetColorTarget(1, normalH, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                 rhi::ClearColor::Black());
                b.SetColorTarget(2, velocityH, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                 rhi::ClearColor::Black());
                b.SetColorTarget(3, materialH, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                 rhi::ClearColor::Black());
                // Diffuse albedo (SSGI tints its gathered bounce by it).
                b.SetColorTarget(4, albedoH, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                 rhi::ClearColor::Black());
                // Depth: loaded after the prepass for early-Z; capture (no prepass) passes Clear.
                b.SetDepthTarget(depth, depthLoad, rhi::StoreOp::Store);
                // Render into this view's viewport sub-rect of the target (split-screen).
                b.SetViewport(view.ViewportX(), view.ViewportY(), view.ViewportWidth(),
                              view.ViewportHeight());
                // Read the cluster lists the build compute pass wrote (orders the compute before this pass).
                if (cluster.Valid())
                {
                    b.ReadBuffer(cluster.offsetsHandle);
                    b.ReadBuffer(cluster.indicesHandle);
                }
                // Read the whole cascade array (orders all cascade passes before this pass and makes every
                // layer readable). The forward shader binds the full-array sample view, so the descriptor
                // spans all layers, and every one must be in DepthStencilRead when this pass's secondary CB
                // samples it, even layers belonging to other views (VUID-vkCmdExecuteCommands depth-layout).
                // All cascade passes are declared up front, so depending on the whole array is correctly ordered.
                if (shadow.MapBound())
                {
                    b.SampleDepth(shadow.handle);
                }
                // Read the whole local-shadow atlas (orders the atlas depth pass before this pass and makes
                // it readable). One atlas is shared by all views, so the whole texture is the dependency.
                if (shadow.atlasValid)
                {
                    b.SampleDepth(shadow.atlasHandle);
                }
                // Read the IBL products (orders any precompute writes before this pass and makes them readable).
                if (ibl.Valid())
                {
                    b.ReadTexture(ibl.prefilterHandle);
                    b.ReadTexture(ibl.brdfHandle);
                    b.ReadBuffer(ibl.shHandle);
                }
                // Read the probe's captured cube array (orders probe capture before this forward and moves the
                // whole array to ShaderRead, uncaptured slices included); the forward samples it (t8) for local
                // reflections.
                if (probeValid)
                {
                    b.ReadTexture(probeHandle);
                }
                b.NeverCull();
                b.SetBundleExecute(
                    [this, &view, &registry, colorFormat, frameIndex, viewIndex, prevViewProj,
                     jitter, prevJitter, cluster, shadow, ibl, probeValid, probeBase,
                     probeCount](rhi::CommandEncoder& enc, Array<rhi::RenderBundle*>& out)
                    {
                        ResolveAndEmit(view, registry, enc, frameIndex, viewIndex, colorFormat,
                                       view.Camera().ViewProjection(), prevViewProj, jitter,
                                       prevJitter, PassAffinity::Opaque, cluster, shadow, ibl, out,
                                       /*sceneDepth*/ {},
                                       /*probesEnabled*/ probeValid, probeBase, probeCount);
                    });
            });
    }

    void ForwardPass::DeclareTransparent(
        const RenderView& view, const RendererRegistry& registry, rendergraph::RenderGraph& graph,
        u32 frameIndex, u32 viewIndex, rendergraph::RGHandle colorH, rendergraph::RGHandle depth,
        rhi::TextureFormat colorFormat, const Float4x4& drawViewProj, const Float4x4& prevViewProj,
        Float2 jitter, Float2 prevJitter, const ClusterBinding& cluster,
        const ShadowBinding& shadow, const IblBinding& ibl, u32 probeBase, u32 probeCount)
    {
        if (view.Width() == 0 || view.Height() == 0)
        {
            return;
        }
        graph.AddRenderPass(
            u8"transparent",
            [this, &view, &registry, &graph, depth, colorH, colorFormat, frameIndex, viewIndex,
             drawViewProj, prevViewProj, jitter, prevJitter, cluster, shadow, ibl, probeBase,
             probeCount](rendergraph::PassBuilder& b)
            {
                b.SetColorTarget(0, colorH, rhi::LoadOp::Load, rhi::StoreOp::Store,
                                 view.Settings().clear);
                b.SetReadOnlyDepthTarget(depth); // test against opaque depth, no write
                b.SetViewport(view.ViewportX(), view.ViewportY(), view.ViewportWidth(),
                              view.ViewportHeight());
                if (cluster.Valid())
                {
                    b.ReadBuffer(cluster.offsetsHandle);
                    b.ReadBuffer(cluster.indicesHandle);
                }
                if (shadow.MapBound())
                {
                    b.SampleDepth(shadow.handle);
                }
                if (shadow.atlasValid)
                {
                    b.SampleDepth(shadow.atlasHandle);
                }
                if (ibl.Valid())
                {
                    b.ReadTexture(ibl.prefilterHandle);
                    b.ReadTexture(ibl.brdfHandle);
                    b.ReadBuffer(ibl.shHandle);
                }
                b.NeverCull();
                b.SetBundleExecute(
                    [this, &view, &registry, &graph, depth, colorFormat, frameIndex, viewIndex,
                     drawViewProj, prevViewProj, jitter, prevJitter, cluster, shadow, ibl,
                     probeBase,
                     probeCount](rhi::CommandEncoder& enc, Array<rhi::RenderBundle*>& out)
                    {
                        // The opaque depth is in DepthStencilRead here (read-only depth target): resolve its sampleable
                        // view and hand it to the renderers for soft particles. It is already in that state.
                        rhi::TextureViewHandle sceneDepth = graph.GetTextureView(depth);
                        ResolveAndEmit(view, registry, enc, frameIndex, viewIndex, colorFormat,
                                       drawViewProj, prevViewProj, jitter, prevJitter,
                                       PassAffinity::Blended, cluster, shadow, ibl, out, sceneDepth,
                                       /*probesEnabled*/ true, probeBase, probeCount);
                    });
            });
    }

    void ForwardPass::DeclarePostTonemapUI(
        const RenderView& view, const RendererRegistry& registry, rendergraph::RenderGraph& graph,
        u32 frameIndex, u32 viewIndex, rendergraph::RGHandle colorH, rendergraph::RGHandle depth,
        rhi::TextureFormat colorFormat, const Float4x4& drawViewProj, const Float4x4& prevViewProj,
        bool encoded)
    {
        if (view.Width() == 0 || view.Height() == 0)
        {
            return;
        }
        bool any = false;
        for (const DrawItem& it : view.DrawList())
        {
            if (Categories().Affinity(it.data->category) == PassAffinity::PostTonemap)
            {
                any = true;
                break;
            }
        }
        if (!any)
        {
            return;
        }
        encoded = encoded && rhi::SrgbTwin(colorFormat) != rhi::TextureFormat::Undefined;
        const rhi::TextureFormat drawFormat = encoded ? rhi::SrgbTwin(colorFormat) : colorFormat;
        const bool encodedOutput =
            encoded || (!rhi::IsSrgb(colorFormat) && !rhi::IsFloat(colorFormat));
        graph.AddRenderPass(
            u8"worldui",
            [this, &view, &registry, &graph, depth, colorH, drawFormat, encoded, encodedOutput,
             frameIndex, viewIndex, drawViewProj, prevViewProj](rendergraph::PassBuilder& b)
            {
                b.SetColorTarget(0, colorH, rhi::LoadOp::Load, rhi::StoreOp::Store,
                                 view.Settings().clear, {}, encoded);
                b.SetReadOnlyDepthTarget(depth);
                b.SetViewport(view.ViewportX(), view.ViewportY(), view.ViewportWidth(),
                              view.ViewportHeight());
                b.NeverCull();
                b.SetBundleExecute(
                    [this, &view, &registry, &graph, depth, drawFormat, encodedOutput, frameIndex,
                     viewIndex, drawViewProj, prevViewProj](rhi::CommandEncoder& enc,
                                                            Array<rhi::RenderBundle*>& out)
                    {
                        // The depth is a read-only target here, as in the transparent pass: its
                        // sampleable view softens the particles drawn after tonemap.
                        const rhi::TextureViewHandle sceneDepth = graph.GetTextureView(depth);
                        ResolveAndEmit(view, registry, enc, frameIndex, viewIndex, drawFormat,
                                       drawViewProj, prevViewProj, Float2{0.0f, 0.0f},
                                       Float2{0.0f, 0.0f}, PassAffinity::PostTonemap,
                                       ClusterBinding{}, ShadowBinding{}, IblBinding{}, out,
                                       sceneDepth,
                                       /*probesEnabled*/ false, 0, 0, encodedOutput);
                    });
            });
    }

    bool ForwardPass::HasDistortion(const RenderView& view) noexcept
    {
        for (const DrawItem& it : view.DrawList())
        {
            if (Categories().Affinity(it.data->category) == PassAffinity::Distortion)
            {
                return true;
            }
        }
        return false;
    }

    rendergraph::RGHandle ForwardPass::DeclareDistortion(
        const RenderView& view, const RendererRegistry& registry, rendergraph::RenderGraph& graph,
        u32 frameIndex, u32 viewIndex, rendergraph::RGHandle depth, const Float4x4& drawViewProj,
        const Float4x4& prevViewProj)
    {
        if (view.Width() == 0 || view.Height() == 0 || !HasDistortion(view))
        {
            return {};
        }
        const rendergraph::RGHandle offsets = graph.CreateTransient(
            u8"distortion.offsets",
            rendergraph::RGTextureDesc(kDistortionOffsetFormat, view.Width(), view.Height()));
        graph.AddRenderPass(
            u8"distortion",
            [this, &view, &registry, &graph, depth, offsets, frameIndex, viewIndex, drawViewProj,
             prevViewProj](rendergraph::PassBuilder& b)
            {
                b.SetColorTarget(0, offsets, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                 rhi::ClearColor{0.0f, 0.0f, 0.0f, 0.0f});
                b.SetReadOnlyDepthTarget(depth);
                b.SetViewport(view.ViewportX(), view.ViewportY(), view.ViewportWidth(),
                              view.ViewportHeight());
                b.NeverCull();
                // The depth is a read only target here, as in the transparent pass, so a soft
                // particle that distorts fades against it there too.
                b.SetBundleExecute(
                    [this, &view, &registry, &graph, depth, frameIndex, viewIndex, drawViewProj,
                     prevViewProj](rhi::CommandEncoder& enc, Array<rhi::RenderBundle*>& out)
                    {
                        ResolveAndEmit(view, registry, enc, frameIndex, viewIndex,
                                       kDistortionOffsetFormat, drawViewProj, prevViewProj,
                                       Float2{0.0f, 0.0f}, Float2{0.0f, 0.0f},
                                       PassAffinity::Distortion, ClusterBinding{}, ShadowBinding{},
                                       IblBinding{}, out, graph.GetTextureView(depth),
                                       /*probesEnabled*/ false, 0, 0);
                    });
            });
        return offsets;
    }

    RenderRecordContext CameraRecordContext(const RenderView& view, f32 frameTime,
                                            f32 prevFrameTime) noexcept
    {
        RenderRecordContext ctx{};
        ctx.view = &view;
        // The camera's matrix and position: per-view LOD selection reads the matrix (a prepass and
        // forward that pick different levels z-fight), and the vegetation fade measures from the
        // position.
        // Every camera pass must agree on both, or its depth and its colour draw different things.
        ctx.viewMatrix = view.Camera().view;
        ctx.cameraPos = view.Camera().position;
        // The WIND clock: the view's scene clock (scaled, pausable), else the frame's fallback.
        ctx.timeSeconds = frameTime;
        ctx.prevTimeSeconds = prevFrameTime;
        if (view.Scene() != nullptr && view.Scene()->HasTime())
        {
            ctx.timeSeconds = view.Scene()->TimeSeconds();
            ctx.prevTimeSeconds = view.Scene()->PrevTimeSeconds();
        }
        return ctx;
    }

    void ForwardPass::ResolveAndEmit(const RenderView& view, const RendererRegistry& registry,
                                     rhi::CommandEncoder& encoder, u32 frameIndex, u32 viewIndex,
                                     rhi::TextureFormat colorFormat, const Float4x4& drawViewProj,
                                     const Float4x4& prevViewProj, Float2 jitter, Float2 prevJitter,
                                     PassAffinity passAffinity, const ClusterBinding& cluster,
                                     const ShadowBinding& shadow, const IblBinding& ibl,
                                     Array<rhi::RenderBundle*>& out,
                                     rhi::TextureViewHandle sceneDepthView, bool probesEnabled,
                                     u32 probeBase, u32 probeCount, bool encodedTarget)
    {
        RenderRecordContext ctx = CameraRecordContext(view, m_timeSeconds, m_prevTimeSeconds);
        ctx.viewProj =
            drawViewProj; // opaque is jittered (TAA), transparent unjittered (drawn after TAA)
        ctx.prevViewProj = prevViewProj;
        ctx.jitter = jitter;
        ctx.prevJitter = prevJitter;
        ctx.ambient =
            (view.Scene() != nullptr) ? view.Scene()->Ambient() : Float3{0.03f, 0.03f, 0.03f};
        if (view.Scene() != nullptr)
        {
            ctx.iblDiffuseIntensity = view.Scene()->Sky().iblDiffuseIntensity;
            ctx.iblSpecularIntensity = view.Scene()->Sky().iblSpecularIntensity;
        }
        ctx.cascades = shadow.cascades;          // this view's CSM cascades
        ctx.cascadeLayerBase = shadow.layerBase; // this view's first shadow-array layer
        ctx.localShadowEntryBase = shadow.localShadowEntryBase;
        ctx.lights = (view.Scene() != nullptr) ? view.Scene()->Lights() : Span<const GpuLight>{};
        ctx.cluster = cluster;
        ctx.frameIndex = frameIndex;
        ctx.viewIndex = viewIndex;
        ctx.colorFormat = colorFormat;
        ctx.encodedTarget = encodedTarget;
        ctx.depthFormat = m_depthFormat;
        // Scene-pass MSAA: only the opaque pass renders into the MSAA scene target; it and the mesh,
        // sprite and particle renderers it dispatches build MSAA PSOs and bundles. Transparent
        // (Blended) and world UI (PostTonemap) run on the resolved 1x color, so they stay single-sample.
        // Derived from the view (already capability-clamped upstream), so with MSAA off this is 1.
        const u8 passSamples =
            (passAffinity == PassAffinity::Opaque && view.Settings().post.msaaSamples > 1)
                ? view.Settings().post.msaaSamples
                : static_cast<u8>(1);
        ctx.sampleCount = passSamples;
        ctx.sceneDepthView =
            sceneDepthView; // opaque depth (transparent pass only) for soft particles
        ctx.probesEnabled = probesEnabled;
        ctx.probeBase = probeBase; // this view's scene's record range (multi-scene frames)
        ctx.probeCount = probeCount;
        ctx.ibl = ibl; // this view's scene's IBL products (per-scene contexts)
        ctx.needsMotion =
            view.Settings()
                .post
                .needsMotion; // per view: no temporal effect reads velocity, so no motion is written
        ctx.debugSemantic = static_cast<u8>(view.Settings().debug.semantic);

        // Resolve (single-threaded): the sorted draw list becomes ResolvedDraws (PSO build, mesh upload,
        // ring allocation). Split by the category's pass affinity (which pass draws it), then walk
        // runs of the same renderer within this pass and hand each to its owner (dispatched by
        // rendererId, not category, so blended meshes and sprites interleave by depth yet each run
        // still batches within one renderer). The list is category-sorted, so this-pass items are
        // contiguous; within the blended span, depth order mixes renderers as needed.
        // A camera view that draws from a retained mesh scene leaves out the items its batches draw.
        const MeshScene* meshScene = passAffinity == PassAffinity::Opaque ? view.MeshSceneToDraw() : nullptr;
        const auto inThisPass = [&](const DrawItem& it) noexcept
        {
            return Categories().Affinity(it.data->category) == passAffinity &&
                   (meshScene == nullptr || !DrawnFromMeshScene(*it.data));
        };
        m_resolved.Clear();
        const Span<const DrawItem> items = view.DrawList();
        usize i = 0;
        while (i < items.Size())
        {
            if (!inThisPass(items[i]))
            {
                ++i;
                continue;
            }
            const u16 rid = items[i].data->rendererId;
            usize j = i + 1;
            while (j < items.Size() && inThisPass(items[j]) && items[j].data->rendererId == rid)
            {
                ++j;
            }
            if (Renderer* r = registry.ById(rid))
            {
                r->Resolve(ctx, Span<const DrawItem>{items.Data() + i, j - i}, m_resolved);
            }
            i = j;
        }
        if (meshScene != nullptr)
        {
            for (Renderer* r : registry.Unique())
            {
                r->ResolveMeshScene(ctx, *meshScene, m_resolved);
            }
        }

        // Emit into bundles. The bundle records its viewport up front (Vulkan secondaries and DX12
        // bundles can't inherit it): this view's sub-rect of the target, not the full target.
        rhi::RenderBundleDesc bd{};
        bd.colorFormats[0] = colorFormat;
        if (passAffinity != PassAffinity::Opaque)
        {
            bd.colorFormatCount = 1; // color-only pass (blended, post-tonemap)
        }
        else
        {
            bd.colorFormats[1] = kGNormalFormat;   // MRT: view-space normal
            bd.colorFormats[2] = kGVelocityFormat; // MRT: motion vector
            bd.colorFormats[3] = kGMaterialFormat; // MRT: roughness and metallic (SSR)
            bd.colorFormats[4] = kGAlbedoFormat;   // MRT: diffuse albedo (SSGI)
            bd.colorFormatCount = 5;
        }
        bd.depthStencilFormat = m_depthFormat;
        // A bundle's read-only flags must match the render pass that executes it: the browser's
        // WebGPU (Dawn) rejects a mismatch (native wgpu is lenient). Depth: only the opaque pass
        // writes depth (blended and overlay passes run over the prepass depth read-only), which
        // matches the passes' SetDepthTarget and SetReadOnlyDepthTarget. Stencil: the engine depth
        // format is depth-only (no stencil aspect), so the render graph never marks stencil
        // read-only; the pass has stencilReadOnly=false, so the bundle must too.
        bd.depthReadOnly = passAffinity != PassAffinity::Opaque;
        bd.stencilReadOnly = false;
        bd.sampleCount = passSamples; // MSAA: the opaque bundle matches the MSAA attachments; 1 otherwise
        bd.viewportX = view.ViewportX();
        bd.viewportY = view.ViewportY();
        bd.width = view.ViewportWidth();
        bd.height = view.ViewportHeight();
        bd.label = u8"forward.bundle";

        m_bundles.Clear();
        const u32 total = static_cast<u32>(m_resolved.Size());
        if (HasGlobalJobSystem() && total >= kParallelEmitThreshold)
        {
            EmitParallel(bd, frameIndex);
        }
        else if (rhi::RenderBundleEncoder* be = encoder.CreateRenderBundleEncoder(bd))
        {
            DrawEmitState state;
            for (const ResolvedDraw& d : m_resolved)
            {
                EmitDraw(*be, d, state);
            }
            m_bundles.PushBack(be->Finish());
        }
        for (rhi::RenderBundle* b : m_bundles)
        {
            if (b != nullptr)
            {
                out.PushBack(b);
            }
        }
    }

    void ForwardPass::EmitParallel(const rhi::RenderBundleDesc& bd, u32 frameIndex)
    {
        JobSystem& jobs = GlobalJobs();
        const u32 slots = jobs.SlotCount();
        if (!EnsureWorkerPools(slots) || m_workerSlots == 0)
        {
            return;
        }

        const u32 total = static_cast<u32>(m_resolved.Size());
        const u32 grain = (total + slots - 1u) / slots;                       // ~slots chunks
        const u32 chunks = (grain > 0) ? ((total + grain - 1u) / grain) : 1u; // <= slots

        m_bundles.Resize(chunks);
        const u32 base = frameIndex * m_workerSlots;
        const ResolvedDraw* draws = m_resolved.Data();
        jobs.ParallelFor(chunks,
                         [&, draws, total, grain, base](u32 c)
                         {
                             m_bundles[c] = nullptr;
                             rhi::CommandPool* pool =
                                 m_workerPools[base + c]; // unique pool per chunk c
                             if (pool == nullptr)
                             {
                                 return;
                             }
                             // Bundles are minted straight from the pool with no command
                             // encoder, so the pool never has an open primary
                             // list and its per-frame Reset is legal on DX12.
                             rhi::RenderBundleEncoder* be = pool->CreateRenderBundleEncoder(bd);
                             if (be == nullptr)
                             {
                                 return;
                             }
                             const u32 begin = c * grain;
                             const u32 end = Min((c + 1u) * grain, total);
                             DrawEmitState state; // this chunk's bundle's own
                             for (u32 k = begin; k < end; ++k)
                             {
                                 EmitDraw(*be, draws[k], state);
                             }
                             m_bundles[c] = be->Finish();
                         });
    }

    bool ForwardPass::EnsureWorkerPools(u32 slotCount)
    {
        if (slotCount <= m_workerSlots)
        {
            return m_workerSlots > 0;
        }
        ReleaseWorkerPools();
        const usize n = static_cast<usize>(m_framesInFlight) * slotCount;
        m_workerPools.Resize(n, nullptr);
        for (usize i = 0; i < n; ++i)
        {
            rhi::CommandPool* pool = nullptr;
            if (!m_device->CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk() ||
                pool == nullptr)
            {
                ReleaseWorkerPools();
                m_workerSlots = 0;
                return false;
            }
            m_workerPools[i] = pool;
        }
        m_workerSlots = slotCount;
        return true;
    }

    void ForwardPass::ReleaseWorkerPools()
    {
        for (usize i = 0; i < m_workerPools.Size(); ++i)
        {
            if (m_workerPools[i] != nullptr)
            {
                m_device->DestroyCommandPool(m_workerPools[i]);
            }
        }
        m_workerPools.Clear();
        m_workerSlots = 0;
    }
    Span<const RenderFrame::ViewShadowDebug> RenderFrame::ViewShadowInfo() const noexcept
    {
        return Span<const ViewShadowDebug>{m_viewShadowDebug.Data(), m_viewShadowDebug.Size()};
    }

    Span<const GpuLocalShadow> RenderFrame::LocalShadowEntries() const noexcept
    {
        return Span<const GpuLocalShadow>{m_localShadows.Data(), m_localShadows.Size()};
    }

    u32 RenderFrame::HistorySlotFor(u64 historyKey, u32 viewIndex, bool& fresh, u64 cameraKey) noexcept
    {
        fresh = false;
        // An unkeyed view is known by its place in the list (tests, samples): a key
        // of its own that no real key (a hash) is expected to meet.
        const u64 key = (historyKey != 0) ? historyKey : (0xFFFF'FFFF'0000'0000ull | viewIndex);
        const u32 count = static_cast<u32>(m_historySlots.Size());
        for (u32 s = 0; s < count; ++s)
        {
            if (m_historySlots[s].used && m_historySlots[s].key == key)
            {
                m_historySlots[s].lastFrame = m_noiseFrame;
                // Another camera than last frame: what the history holds is another shot.
                fresh = (m_historySlots[s].cameraKey != cameraKey);
                m_historySlots[s].cameraKey = cameraKey;
                return s;
            }
        }
        // New to the slots: a free one, else the one seen longest ago once it has gone stale,
        // else a new one. A view drawn only now and then keeps its history between draws, and
        // every view a frame draws has a slot of its own.
        u32 pick = count;
        u32 oldestAge = kHistoryStaleFrames;
        for (u32 s = 0; s < count; ++s)
        {
            if (!m_historySlots[s].used)
            {
                pick = s;
                break;
            }
            const u32 age = m_noiseFrame - m_historySlots[s].lastFrame;
            if (age > oldestAge)
            {
                oldestAge = age;
                pick = s;
            }
        }
        if (pick == count)
        {
            m_historySlots.Resize(static_cast<usize>(count) + 1);
        }
        m_historySlots[pick] = HistorySlot{key, cameraKey, m_noiseFrame, true};
        fresh = true;
        return pick;
    }

    void RenderFrame::Begin(rhi::CommandEncoder& encoder, u32 frameIndex)
    {
        m_encoder = &encoder;
        m_frameIndex = frameIndex;
        ++m_noiseFrame;
        m_views.Begin();
        // Motion vectors are consumed only by TAA and temporal SSR; when neither is active, the forward skips
        // the per-instance prev-world lookup.
        m_pass.SetMotionNeeded(m_taaEnabled ||
                               (m_ssr != nullptr && m_ssrEnabled && m_ssrParams.temporal));
        m_pass.SetTime(m_timeSeconds, m_prevTimeSeconds);
        if (m_pick != nullptr)
        {
            m_pick->BeginFrame(frameIndex); // retire and decode completed pick readbacks
        }
        m_graph.BeginFrame(
            static_cast<i32>(frameIndex)); // one graph composes all this frame's views
    }

    RenderView* RenderFrame::AddView(const ExtractedScene& scene, const ViewCamera& camera,
                                     const ViewSettings& settings, rhi::TextureViewHandle target,
                                     rhi::TextureFormat targetFormat, u32 width, u32 height,
                                     const void* debugScene, foundation::scene::SceneKey sceneKey,
                                     const void* debugView)
    {
        RenderView* view = m_views.Acquire();
        view->Bind(scene, camera, settings, target, targetFormat, width, height);
        view->SetDebugScene(debugScene);
        view->SetDebugView(debugView);
        view->SetSceneKey(sceneKey);
        view->BuildDrawList(m_sortScratch, m_viewCulling && settings.frustumCull);
        return view;
    }

    void RenderFrame::SetDebug(DebugDrawPass* pass, const debug::DebugDraw* global,
                               const debug::DebugDraw* screen) noexcept
    {
        m_debugPass = pass;
        m_debugGlobal = global;
        m_debugScreen = screen;
    }

    void RenderFrame::SetSceneOverlays(const Array<ISceneOverlay*>* overlays) noexcept
    {
        m_sceneOverlays = overlays;
    }

    void RenderFrame::SetSsrParams(bool enabled, const SsrPass::Params& params) noexcept
    {
        m_ssrEnabled = enabled;
        m_ssrParams = params;
    }

    void RenderFrame::SetBloom(f32 intensity, f32 threshold, f32 knee) noexcept
    {
        m_bloomIntensity = intensity;
        m_bloomThreshold = threshold;
        m_bloomKnee = knee;
    }

    void RenderFrame::SetTaa(bool on, f32 blend, f32 gamma, f32 motionScale) noexcept
    {
        m_taaEnabled = on;
        m_taaBlend = blend;
        m_taaGamma = gamma;
        m_taaMotionScale = motionScale;
    }

    void RenderFrame::SetAo(AoMode mode, f32 strength, f32 radius, f32 intensity,
                            i32 debugMode) noexcept
    {
        m_aoMode = mode;
        m_aoStrength = strength;
        m_aoRadius = radius;
        m_aoIntensity = intensity;
        m_aoDebug = debugMode;
    }

    void RenderFrame::SetFxaa(bool on, f32 subpixelQuality) noexcept
    {
        m_fxaaEnabled = on;
        m_fxaaSubpixel = subpixelQuality;
    }

    void RenderFrame::CullStats(u32& culled, u32& total) const noexcept
    {
        culled = 0;
        total = 0;
        for (usize i = 0; i < m_views.ActiveCount(); ++i)
        {
            culled += m_views.At(i)->CulledCount();
            total += m_views.At(i)->SceneItemCount();
        }
    }

    void RenderFrame::RecordDepthPrepass(rhi::RenderPassEncoder& rp, const RenderView& view,
                                         const RendererRegistry& registry, u32 viewIndex)
    {
        // The view: the instance-share cache is keyed by its pointer (prepass fills, forward reuses).
        RenderRecordContext ctx = CameraRecordContext(view, m_timeSeconds, m_prevTimeSeconds);
        ctx.viewProj = view.Camera().ViewProjection();
        ctx.depthFormat = m_pass.DepthFormat();
        ctx.depthPrepass = true;
        // Scene-pass MSAA: the depth prepass runs at the view's sample count so
        // early-Z matches the MSAA forward exactly. 1 (off) is the single-sample prepass.
        ctx.sampleCount = (view.Settings().post.msaaSamples > 1) ? view.Settings().post.msaaSamples
                                                                 : static_cast<u8>(1);
        ctx.frameIndex = m_frameIndex;
        ctx.viewIndex = viewIndex;
        // Build the full per-instance data here (once) and cache each opaque group's range so the forward
        // reuses it instead of filling it again. It needs the same prevWorld the forward would use, so it
        // follows the same motion-needed condition.
        ctx.fillInstanceCache =
            m_instanceSharing; // toggleable: off makes the forward fill again, for A/B
        ctx.needsMotion =
            view.Settings().post.needsMotion; // per view (resolved: TAA or temporal SSR)

        m_prepassResolved.Clear();
        const MeshScene* meshScene = view.MeshSceneToDraw();
        const Span<const DrawItem> items = view.DrawList();
        usize i = 0;
        while (i < items.Size())
        {
            // Group by (category, renderer): an Opaque run can interleave renderers (meshes and
            // terrain in one scene), and handing a whole category run to the first item's
            // renderer would make it cast foreign RenderData to its own type. The shadow-caster
            // and color paths group by rendererId too.
            const RenderCategory cat = items[i].data->category;
            const u16 rid = items[i].data->rendererId;
            usize j = i + 1;
            while (j < items.Size() && items[j].data->category == cat &&
                   items[j].data->rendererId == rid)
            {
                ++j;
            }
            if (cat == RenderCategories::Opaque)
            {
                if (Renderer* r = registry.ById(rid))
                {
                    // Runs of the span the retained mesh scene does not draw (all of it without one).
                    usize k = i;
                    while (k < j)
                    {
                        if (meshScene != nullptr && DrawnFromMeshScene(*items[k].data))
                        {
                            ++k;
                            continue;
                        }
                        usize end = k + 1;
                        while (end < j && (meshScene == nullptr || !DrawnFromMeshScene(*items[end].data)))
                        {
                            ++end;
                        }
                        r->ResolveDepthOnly(ctx, Span<const DrawItem>{items.Data() + k, end - k}, m_prepassResolved);
                        k = end;
                    }
                }
            }
            i = j;
        }
        if (meshScene != nullptr)
        {
            for (Renderer* r : registry.Unique())
            {
                r->ResolveMeshSceneDepth(ctx, *meshScene, MeshSceneDepthPass::Prepass, m_prepassResolved);
            }
        }
        DrawEmitState state;
        for (const ResolvedDraw& d : m_prepassResolved)
        {
            EmitDraw(rp, d, state);
        }
    }

    void RenderFrame::RecordPickIdsThunk(void* context, rhi::RenderPassEncoder& rp,
                                         const Float4x4& viewProj, const PickRect& rect,
                                         const void* viewContext)
    {
        (void)rect;
        auto* self = static_cast<RenderFrame*>(context);
        const auto* view = static_cast<const RenderView*>(viewContext);
        if (self == nullptr || view == nullptr)
        {
            return;
        }
        u32 viewIndex = 0;
        for (usize k = 0; k < self->m_views.ActiveCount(); ++k)
        {
            if (self->m_views.At(k) == view)
            {
                viewIndex = static_cast<u32>(k);
                break;
            }
        }
        self->RecordPickIds(rp, *view, *self->m_registry, viewIndex, viewProj);
    }

    void RenderFrame::RecordPickIds(rhi::RenderPassEncoder& rp, const RenderView& view,
                                    const RendererRegistry& registry, u32 viewIndex,
                                    const Float4x4& viewProj)
    {
        RenderRecordContext ctx = CameraRecordContext(view, m_timeSeconds, m_prevTimeSeconds);
        ctx.viewProj = viewProj; // the cropped camera projection (PickSystem)
        ctx.colorFormat = kPickIdFormat;
        ctx.depthFormat = m_pass.DepthFormat();
        ctx.sampleCount = 1;
        ctx.depthPrepass = false;
        ctx.frameIndex = m_frameIndex;
        ctx.viewIndex = viewIndex;
        ctx.fillInstanceCache = false; // never feeds the forward
        ctx.needsMotion = false;

        m_pickResolved.Clear();
        // A view drawn from a retained mesh scene picks its batches' meshes there, not from the items.
        const MeshScene* meshScene = view.MeshSceneToDraw();
        const auto drawnHere = [&](const DrawItem& it) noexcept
        { return meshScene == nullptr || !DrawnFromMeshScene(*it.data); };
        const Span<const DrawItem> items = view.DrawList();
        usize i = 0;
        while (i < items.Size())
        {
            if (!drawnHere(items[i]))
            {
                ++i;
                continue;
            }
            // Group by (category, renderer), as the prepass does (a run never crosses renderers).
            const RenderCategory cat = items[i].data->category;
            const u16 rid = items[i].data->rendererId;
            usize j = i + 1;
            while (j < items.Size() && items[j].data->category == cat &&
                   items[j].data->rendererId == rid && drawnHere(items[j]))
            {
                ++j;
            }
            if (Renderer* r = registry.ById(rid))
            {
                r->ResolvePickIds(ctx, Span<const DrawItem>{items.Data() + i, j - i},
                                  m_pickResolved);
            }
            i = j;
        }
        if (meshScene != nullptr)
        {
            for (Renderer* r : registry.Unique())
            {
                r->ResolveMeshSceneDepth(ctx, *meshScene, MeshSceneDepthPass::Pick, m_pickResolved);
            }
        }
        DrawEmitState state;
        for (const ResolvedDraw& d : m_pickResolved)
        {
            EmitDraw(rp, d, state);
        }
    }

    void RenderFrame::RecordShadowCasters(rhi::RenderPassEncoder& rp, Span<const DrawItem> casters,
                                          const RendererRegistry& registry,
                                          const Float4x4& lightViewProj, Float3 cullCenter,
                                          f32 cullRadius, bool frustumCull,
                                          Span<const Float4> cullBounds, const RenderView* lodView,
                                          const ExtractedScene* scene, bool clampCasters,
                                          const MeshScene* meshScene, Span<const u8> meshSceneCascades, u8 cascadeBit)
    {
        RenderRecordContext ctx{};
        ctx.clampShadowCasters = clampCasters;
        ctx.meshSceneCascades = meshSceneCascades;
        ctx.cascadeBit = cascadeBit;
        ctx.timeSeconds = m_timeSeconds; // the WIND clock: the casters' scene's, else the frame's
        ctx.prevTimeSeconds = m_prevTimeSeconds;
        if (scene != nullptr && scene->HasTime())
        {
            ctx.timeSeconds = scene->TimeSeconds();
            ctx.prevTimeSeconds = scene->PrevTimeSeconds();
        }
        ctx.view = lodView; // LOD coupling only (null for coarsest); light matrices come below
        if (lodView != nullptr)
        {
            // The owning camera's matrices, for LOD-coverage math only (terrain chunk
            // selection reads viewMatrix and the view's projection; without these a cascade
            // pass would compute coverage against Identity, an arbitrary world-z metric).
            // The light's viewProj below still drives culling and the actual draw.
            ctx.viewMatrix = lodView->Camera().view;
            ctx.cameraPos = lodView->Camera().position;
        }
        ctx.viewProj = lightViewProj;
        ctx.depthFormat =
            (m_shadows != nullptr) ? m_shadows->Format() : rhi::TextureFormat::Depth32Float;
        ctx.frameIndex = m_frameIndex;
        ctx.viewIndex = 0;

        // Optional cull into a scratch list (keeps the category-run batching below intact).
        // - frustum cull, for CSM cascades: reject casters whose world sphere doesn't intersect this
        //   cascade's ortho frustum. The cascade VP already extends toward the light (see
        //   ComputeCascades), so its frustum is the correct assignment volume, and each caster lands
        //   in about one cascade instead of all 4.
        // - sphere cull (cullRadius > 0): local point and spot lights against the light's reach.
        Span<const DrawItem> items = casters;
        if (frustumCull)
        {
            PROFILE_SCOPE("shadow.cull"); // per-cascade frustum scan
            const BoundingFrustum frustum{lightViewProj};
            m_shadowCullScratch.Clear();
            // Prefer the compact bounds SoA (linear, cache-friendly) over chasing it.data->worldCenter.
            if (cullBounds.Size() == casters.Size())
            {
                for (usize k = 0; k < casters.Size(); ++k)
                {
                    const Float4 b = cullBounds[k];
                    const Float3 c{b.x, b.y, b.z};
                    // Inline sphere-vs-frustum with early-out: reject if the sphere is fully outside any
                    // plane (outward normals). Avoids BoundingSphere construction and the enum switch
                    // Intersects() runs per plane, since this is the hot path (every caster, every cascade).
                    bool inside = true;
                    for (i32 p = 0; p < kBoundingFrustumPlaneCount; ++p)
                    {
                        if (Dot(frustum.planes[p].normal, c) + frustum.planes[p].d > b.w)
                        {
                            inside = false;
                            break;
                        }
                    }
                    if (inside)
                    {
                        m_shadowCullScratch.PushBack(casters[k]);
                    }
                }
            }
            else
            {
                for (const DrawItem& it : casters)
                {
                    const auto* md = static_cast<const MeshRenderData*>(it.data);
                    if (Intersects(frustum, BoundingSphere{md->worldCenter, md->worldRadius}))
                    {
                        m_shadowCullScratch.PushBack(it);
                    }
                }
            }
            items = Span<const DrawItem>{m_shadowCullScratch.Data(), m_shadowCullScratch.Size()};
        }
        else if (cullRadius > 0.0f)
        {
            m_shadowCullScratch.Clear();
            for (const DrawItem& it : casters)
            {
                const auto* md = static_cast<const MeshRenderData*>(it.data);
                const Float3 d = md->worldCenter - cullCenter;
                const f32 r = cullRadius + md->worldRadius;
                if (Dot(d, d) <= r * r)
                {
                    m_shadowCullScratch.PushBack(it);
                }
            }
            items = Span<const DrawItem>{m_shadowCullScratch.Data(), m_shadowCullScratch.Size()};
        }

        // Group by renderer, not category: the caster list can be the view's draw list, whose blended
        // span mixes transparent meshes (id 0) and sprites (id 1) interleaved by depth. Dispatching a
        // whole category run to the first item's renderer would hand sprite data to the mesh renderer
        // (read as MeshRenderData). Same-renderer runs route correctly; sprites' depth-only resolve is
        // a no-op (they don't cast shadows).
        PROFILE_SCOPE("shadow.resolve"); // per-survivor instance resolve and emit
        m_shadowResolved.Clear();
        usize i = 0;
        while (i < items.Size())
        {
            const u16 rid = items[i].data->rendererId;
            usize j = i + 1;
            while (j < items.Size() && items[j].data->rendererId == rid)
            {
                ++j;
            }
            if (Renderer* r = registry.ById(rid))
            {
                r->ResolveDepthOnly(ctx, Span<const DrawItem>{items.Data() + i, j - i},
                                    m_shadowResolved);
            }
            i = j;
        }
        if (meshScene != nullptr)
        {
            for (Renderer* r : registry.Unique())
            {
                r->ResolveMeshSceneDepth(ctx, *meshScene, MeshSceneDepthPass::Shadow, m_shadowResolved);
            }
        }
        DrawEmitState state;
        for (const ResolvedDraw& d : m_shadowResolved)
        {
            EmitDraw(rp, d, state);
        }
    }

    void RenderFrame::BuildShadowCasterList(const ExtractedScene& scene, SceneShadowCtx& ctx)
    {
        ctx.casters.Clear();
        ctx.animatedSpheres.Clear();
        ctx.movingCasters = 0;
        // Moved casters matter only to the cached (Static) atlas tiles; without any, nothing is kept.
        bool cached = false;
        for (const LocalShadowCaster& c : scene.LocalShadowCasters())
        {
            cached = cached || c.isStatic;
        }
        ctx.boundsFrame ^= 1u;
        HashMap<u64, Float4>& bounds = ctx.casterBoundsById[ctx.boundsFrame];
        const HashMap<u64, Float4>& lastBounds = ctx.casterBoundsById[ctx.boundsFrame ^ 1u];
        bounds.Clear();
        ctx.receiverBounds = AABB::Empty();
        for (RenderData* data : scene.Items())
        {
            if (data == nullptr)
            {
                continue;
            }
            // Everything drawn can receive a shadow, caster or not (a grass filler, a blended glass):
            // by its box where its producer gave one, which a flat ground keeps flat, else its sphere.
            // Bounds that are not finite would make the box meaningless: a producer's sphere is finite.
            if (data->worldBounds.IsValid())
            {
                ctx.receiverBounds.Expand(data->worldBounds.min);
                ctx.receiverBounds.Expand(data->worldBounds.max);
            }
            else if (IsFinite(data->worldRadius) && IsFinite(data->worldCenter.x) && IsFinite(data->worldCenter.y) &&
                     IsFinite(data->worldCenter.z))
            {
                const Float3 r{data->worldRadius, data->worldRadius, data->worldRadius};
                ctx.receiverBounds.Expand(data->worldCenter - r);
                ctx.receiverBounds.Expand(data->worldCenter + r);
            }
            if (data->category != RenderCategories::Opaque &&
                data->category != RenderCategories::Masked)
            {
                continue;
            }
            if (!data->castShadows)
            {
                continue; // the producer opted out (vegetation fillers)
            }
            // Drawn from the scene's retained meshes: kept out of the list, still tracked below for
            // the cached tiles (a mesh that moved redraws the tiles it touches either way).
            const bool retained = ctx.meshScene != nullptr && DrawnFromMeshScene(*data);
            // The caster list is heterogeneous: any renderer (terrain, an external one) can produce
            // Opaque or Masked casters. Read only the generic base fields (worldCenter, worldRadius and
            // sortBatchKey, which every producer sets at extraction with the same BatchKey the
            // draw-list builder sorts by, so nothing is recomputed). The one mesh-specific need,
            // skinned-caster spheres (per-tile static-atlas invalidation), asks the data what it is:
            // `kind`, stamped by MeshRenderData's constructor. rendererId cannot tell, since id 0 is
            // only the first registered renderer, which need not be the mesh renderer.
            const u32 stateBits = data->sortBatchKey & ((1u << kSortStateBits) - 1);
            if (data->kind == RenderDataKind::Mesh)
            {
                const auto* md = static_cast<const MeshRenderData*>(data);
                // Animated (skinned) casters deform every frame: remember each one's world sphere so only
                // the static atlas tiles whose light volume it overlaps get re-rendered (per-tile routing).
                if (md->boneMatrices != nullptr && md->boneCount > 0)
                {
                    ctx.animatedSpheres.PushBack(
                        Float4{md->worldCenter.x, md->worldCenter.y, md->worldCenter.z, md->worldRadius});
                    ++ctx.movingCasters;
                    if (!retained)
                    {
                        ctx.casters.PushBack(DrawItem{MakeSortKey(data->category, stateBits, 0u), data});
                    }
                    continue;
                }
            }
            if (cached && data->entityId != 0)
            {
                // Any other caster is still unless its bounds changed since the last frame (or it is
                // new): then where it is and where it was both redraw (its old shadow leaves the cache).
                const Float4 sphere{data->worldCenter.x, data->worldCenter.y, data->worldCenter.z,
                                    data->worldRadius};
                bounds.InsertOrAssign(data->entityId, sphere);
                const Float4* was = lastBounds.Find(data->entityId);
                if (was == nullptr || was->x != sphere.x || was->y != sphere.y || was->z != sphere.z ||
                    was->w != sphere.w)
                {
                    ctx.animatedSpheres.PushBack(sphere);
                    if (was != nullptr)
                    {
                        ctx.animatedSpheres.PushBack(*was);
                    }
                    ++ctx.movingCasters;
                }
            }
            if (!retained)
            {
                ctx.casters.PushBack(DrawItem{MakeSortKey(data->category, stateBits, 0u), data});
            }
        }
        if (cached)
        {
            for (const auto& entry : lastBounds)
            {
                if (!bounds.Contains(entry.key))
                {
                    ctx.animatedSpheres.PushBack(entry.value); // gone: its shadow leaves the cache
                    ++ctx.movingCasters;
                }
            }
        }
        if (ctx.meshScene != nullptr)
        {
            // The retained meshes receive shadows too, wherever they are drawn; and the casters among
            // them that appeared, moved or went this frame redraw the cached tiles they touch (where
            // they were and where they are), from the mesh scene's own list, not a map by entity.
            for (const AABB& box : ctx.meshScene->WorldBoxes())
            {
                if (box.IsValid())
                {
                    ctx.receiverBounds.Expand(box.min);
                    ctx.receiverBounds.Expand(box.max);
                }
            }
            if (cached)
            {
                for (const Float4& sphere : ctx.meshScene->CasterChanges())
                {
                    ctx.animatedSpheres.PushBack(sphere);
                }
                ctx.movingCasters += ctx.meshScene->CasterChanges().Size();
                // A posed caster deforms every frame though its sphere may stay where it was (a
                // character animating in place): the tiles under it are drawn again each frame, as
                // for every skinned caster among the items above.
                const Span<const Float4> spheres = ctx.meshScene->Spheres();
                const Span<const u8> casters = ctx.meshScene->Casters();
                for (const u32 index : ctx.meshScene->Posed())
                {
                    if (index < casters.Size() && casters[index] != 0 && spheres[index].w >= 0.0f)
                    {
                        ctx.animatedSpheres.PushBack(spheres[index]);
                        ++ctx.movingCasters;
                    }
                }
            }
        }
        RadixSortDrawItems(ctx.casters, m_sortScratch);
        // Compact bounds SoA (xyz worldCenter, w worldRadius) aligned to the sorted caster order, so the
        // per-cascade frustum cull streams 16B per item linearly (4 per cache line) instead of chasing
        // it.data->worldCenter into scattered ~200B MeshRenderData, the dominant shadow-record cost at scale.
        ctx.casterBounds.Clear();
        ctx.casterBounds.Reserve(ctx.casters.Size());
        for (const DrawItem& it : ctx.casters)
        {
            // Generic base fields only (any renderer's caster), no MeshRenderData downcast.
            ctx.casterBounds.PushBack(Float4{it.data->worldCenter.x, it.data->worldCenter.y,
                                             it.data->worldCenter.z, it.data->worldRadius});
        }
    }

    usize RenderFrame::ShadowCasterCount(const ExtractedScene* scene) const noexcept
    {
        for (const UniquePtr<SceneShadowCtx>& ctx : m_sceneShadowPool)
        {
            if (ctx->scene == scene && scene != nullptr)
            {
                return ctx->casters.Size();
            }
        }
        return 0;
    }

    usize RenderFrame::MovingShadowCasterCount(const ExtractedScene* scene) const noexcept
    {
        for (const UniquePtr<SceneShadowCtx>& ctx : m_sceneShadowPool)
        {
            if (ctx->scene == scene && scene != nullptr)
            {
                return ctx->movingCasters;
            }
        }
        return 0;
    }

    u64 RenderFrame::StaticCasterSignature(const ExtractedScene* scene) const
    {
        if (scene == nullptr)
        {
            return 0;
        }
        u64 sig = kFnv1a64OffsetBasis; // FNV-1a
        const auto mix = [&sig](f32 v)
        {
            const u64 q =
                static_cast<u64>(static_cast<i64>(v * 1000.0f)); // ~1mm / 0.001 quantization
            sig = (sig ^ q) * kFnv1a64Prime;
        };
        for (const LocalShadowCaster& c : scene->LocalShadowCasters())
        {
            if (!c.isStatic)
            {
                continue;
            }
            mix(static_cast<f32>(c.type));
            mix(c.positionWS.x);
            mix(c.positionWS.y);
            mix(c.positionWS.z);
            mix(c.directionWS.x);
            mix(c.directionWS.y);
            mix(c.directionWS.z);
            mix(c.range);
            mix(c.outerAngle);
        }
        return sig;
    }

    void RenderFrame::End()
    {
        if (m_encoder == nullptr)
        {
            return;
        }

        u32 totalDraws = 0;
        for (usize i = 0; i < m_views.ActiveCount(); ++i)
        {
            totalDraws += static_cast<u32>(m_views.At(i)->DrawList().Size());
            // A view drawn from a mesh scene draws at most each of its objects once a pass.
            if (const MeshScene* meshScene = m_views.At(i)->MeshSceneToDraw())
            {
                totalDraws += meshScene->ObjectCount();
            }
        }

        // ---- Per-scene shadow composition -------------------------------------------------------
        // Views can show different scenes in one frame (editor pages side by side). Every shadow
        // input (caster list, light direction, atlas tiles, static-cache signature) is sourced from
        // the view's own scene through these contexts, so one scene's shadows never bleed into
        // another's.
        const u32 viewCount = static_cast<u32>(m_views.ActiveCount());

        // Distinct scenes in order of first appearance, and each view's index into them. Contexts are
        // pooled UniquePtrs: stable addresses (graph-execute lambdas capture them) and reused arrays.
        m_viewSceneIndex.Resize(m_views.ActiveCount());
        usize sceneCount = 0;
        for (usize i = 0; i < m_views.ActiveCount(); ++i)
        {
            const ExtractedScene* scene = m_views.At(i)->Scene();
            m_viewSceneIndex[i] = static_cast<u32>(~0u);
            if (scene == nullptr)
            {
                continue;
            }
            usize slot = sceneCount;
            for (usize k = 0; k < sceneCount; ++k)
            {
                if (m_sceneShadowPool[k]->scene == scene)
                {
                    slot = k;
                    break;
                }
            }
            if (slot == sceneCount)
            {
                if (m_sceneShadowPool.Size() <= slot)
                {
                    m_sceneShadowPool.PushBack(MakeUnique<SceneShadowCtx>(DefaultAllocator()));
                }
                SceneShadowCtx& ctx = *m_sceneShadowPool[slot];
                ctx.scene = scene;
                ctx.meshScene = nullptr;
                ctx.casters.Clear();
                ctx.casterBounds.Clear();
                ctx.prevAnimatedSpheres.Clear(); // last frame's moving casters, kept to redraw what they left
                for (const Float4& s : ctx.animatedSpheres)
                {
                    ctx.prevAnimatedSpheres.PushBack(s);
                }
                ctx.animatedSpheres.Clear();
                ctx.staticTiles.Clear();
                ctx.staticRenderTiles.Clear();
                ctx.entryBase = 0;
                ctx.ibl = nullptr;
                ++sceneCount;
            }
            m_viewSceneIndex[i] = static_cast<u32>(slot);
            if (const MeshScene* meshScene = m_views.At(i)->MeshSceneToDraw())
            {
                m_sceneShadowPool[slot]->meshScene = meshScene; // the scene's views draw from it
            }
        }
        // Stale pool slots must not alias a fresh frame's scene set.
        for (usize k = sceneCount; k < m_sceneShadowPool.Size(); ++k)
        {
            m_sceneShadowPool[k]->scene = nullptr;
        }

        // One shadow array shared by all views, sized for per-view cascades (viewCount * cascades
        // layers). Each view fits and renders its own cascades into its layer range, and samples them.
        bool anyDirectional = false, anyLocalCasters = false;
        for (usize k = 0; k < sceneCount; ++k)
        {
            const SceneShadowCtx& ctx = *m_sceneShadowPool[k];
            anyDirectional = anyDirectional || ctx.scene->DirectionalShadowData().valid;
            anyLocalCasters = anyLocalCasters || !ctx.scene->LocalShadowCasters().IsEmpty();
        }
        const bool hasShadow = m_shadows != nullptr && anyDirectional;
        rhi::TextureViewHandle shadowMap =
            hasShadow ? m_shadows->PrepareFrame(m_frameIndex, viewCount) : rhi::TextureViewHandle{};
        const u64 shadowGen = (m_shadows != nullptr) ? m_shadows->Generation() : 0;

        // Camera-independent caster lists (opaque and masked, off-camera casters included), one per
        // scene, shared by that scene's directional cascades and its local-light atlas tiles. Sourcing
        // shadows from these rather than the per-view camera draw lists means view-frustum culling
        // never drops a shadow caster. Transparent meshes and sprites don't cast.
        for (usize k = 0; k < sceneCount; ++k)
        {
            SceneShadowCtx& ctx = *m_sceneShadowPool[k];
            if (ctx.scene->DirectionalShadowData().valid ||
                !ctx.scene->LocalShadowCasters().IsEmpty())
            {
                BuildShadowCasterList(*ctx.scene, ctx);
            }
        }

        // Local-light (spot and point) shadows: build the per-caster perspective matrices and atlas
        // tiles up front. There is one physical atlas; its per-layer tile space is handed out across
        // scenes by global counters, and the flat GpuLocalShadow buffer is the scenes' entries
        // concatenated. Each view offsets its scene-relative shadowIndex by its scene's entryBase
        // (ShadowBinding).
        // Doing it here lets the renderers size their per-object rings (SetShadowAtlas passCount) and
        // upload the data before the forward.
        m_localShadows.Clear();
        m_rtAtlasDraws.Clear();
        m_staticAtlasDraws.Clear();
        rhi::TextureViewHandle atlasView{};
        u32 staticTileCount = 0;
        if (m_shadows != nullptr && anyLocalCasters)
        {
            atlasView = m_shadows->PrepareAtlas(m_frameIndex);
        }
        if (atlasView.IsValid())
        {
            const u32 capacity =
                m_shadows->AtlasTileCapacity(); // per layer, whole frame (all scenes)
            const u32 atlasRes = m_shadows->AtlasResolution();
            const u32 tileRes = m_shadows->AtlasTileResolution();
            const u32 fif = m_shadows->FramesInFlight();
            u32 rtTile = 0, stTile = 0; // global per-layer tile counters, running across scenes
            for (usize k = 0; k < sceneCount; ++k)
            {
                SceneShadowCtx& ctx = *m_sceneShadowPool[k];
                ctx.entryBase = static_cast<u32>(m_localShadows.Size());
                const u32 sceneStaticTileBase = stTile;
                for (const LocalShadowCaster& c : ctx.scene->LocalShadowCasters())
                {
                    const u32 need = (c.type == 1u /*point*/) ? 6u : 1u;
                    u32& tileCtr = c.isStatic ? stTile : rtTile;
                    // Extraction assigned this caster a shadowIndex (scene-relative, per-scene caps);
                    // whether it fits here depends on the whole frame's tile budget. A caster that
                    // doesn't fit still consumes its entry slots, as degenerate entries the shader
                    // treats as unshadowed, so every later caster's shadowIndex stays aligned.
                    const bool fits = tileCtr + need <= capacity &&
                                      m_localShadows.Size() + need <= kMaxLocalShadowEntries;
                    if (!fits)
                    {
                        for (u32 f = 0; f < need && m_localShadows.Size() < kMaxLocalShadowEntries;
                             ++f)
                        {
                            GpuLocalShadow dead;
                            dead.atlasScaleBias = Float4{0, 0, 0, 0}; // the shader guard treats it as unshadowed
                            m_localShadows.PushBack(dead);
                        }
                        continue;
                    }
                    Array<AtlasDraw>& dst = c.isStatic ? m_staticAtlasDraws : m_rtAtlasDraws;
                    for (u32 f = 0; f < need; ++f)
                    {
                        const u32 ti = tileCtr + f; // tile index within the layer
                        GpuLocalShadow entry =
                            (need == 6u) ? BuildPointShadowFace(c, f, ti, atlasRes, tileRes)
                                         : BuildSpotShadow(c, ti, atlasRes, tileRes);
                        entry.atlasSelect = c.isStatic ? 1.0f : 0.0f; // sampled atlas array layer
                        const AtlasTile t = AtlasTileRect(ti, atlasRes, tileRes);
                        // Cull casters to the light's bounding sphere (point and spot share position and range).
                        dst.PushBack(AtlasDraw{LocalShadowTile{entry.viewProj, t.x, t.y, t.w, t.h,
                                                               c.positionWS, Max(0.1f, c.range)},
                                               &ctx});
                        m_localShadows.PushBack(entry);
                    }
                    tileCtr += need;
                }

                // Static atlas layer, per scene: each tile is cached and re-rendered only when needed,
                // tracked by a per-tile dirty countdown (a tile re-renders for FramesInFlight frames to
                // refresh every in-flight slot's copy). A tile is dirtied by the scene's static caster set
                // changing (signature), the scene landing on a different pool slot or tile range (the atlas
                // layout shifted under it), a new atlas (its size changed: its static layer starts empty),
                // or an animated caster's sphere overlapping the tile.
                ctx.staticTiles.Clear();
                for (const AtlasDraw& d : m_staticAtlasDraws)
                {
                    if (d.ctx == &ctx)
                    {
                        ctx.staticTiles.PushBack(d.tile);
                    }
                }
                ctx.staticTileDirty.Resize(ctx.staticTiles.Size());
                const u64 sig = StaticCasterSignature(ctx.scene);
                if (sig != ctx.staticSig || ctx.scene != ctx.lastStaticScene ||
                    sceneStaticTileBase != ctx.staticTileBase ||
                    m_shadows->AtlasGeneration() != ctx.staticAtlasGeneration)
                {
                    ctx.staticSig = sig;
                    ctx.lastStaticScene = ctx.scene;
                    ctx.staticTileBase = sceneStaticTileBase;
                    ctx.staticAtlasGeneration = m_shadows->AtlasGeneration();
                    for (u32& d : ctx.staticTileDirty)
                    {
                        d = fif;
                    }
                }
                for (usize ti = 0; ti < ctx.staticTiles.Size(); ++ti)
                {
                    const LocalShadowTile& t = ctx.staticTiles[ti];
                    if (MovingCasterTouchesTile(t.cullCenter, t.cullRadius, ctx.animatedSpheres.AsSpan(),
                                                ctx.prevAnimatedSpheres.AsSpan()))
                    {
                        ctx.staticTileDirty[ti] = fif;
                    }
                }
                ctx.staticRenderTiles.Clear();
                for (usize ti = 0; ti < ctx.staticTiles.Size(); ++ti)
                {
                    if (ctx.staticTileDirty[ti] > 0)
                    {
                        ctx.staticRenderTiles.PushBack(ctx.staticTiles[ti]);
                        --ctx.staticTileDirty[ti];
                    }
                }
                staticTileCount += static_cast<u32>(ctx.staticTiles.Size());
            }
        }
        const u64 atlasGen = (m_shadows != nullptr) ? m_shadows->Generation() : 0;

        // This frame's static tiles to render, across scenes (each knows its scene's casters).
        m_staticRenderDraws.Clear();
        for (usize k = 0; k < sceneCount; ++k)
        {
            SceneShadowCtx& ctx = *m_sceneShadowPool[k];
            for (const LocalShadowTile& t : ctx.staticRenderTiles)
            {
                m_staticRenderDraws.PushBack(AtlasDraw{t, &ctx});
            }
        }
        // The static layer's pass loads the layer and clears each tile it redraws. Without the tile
        // clear it must clear the whole layer, so a dirty tile redraws every static tile with it.
        rhi::RenderPipelineHandle const staticTileClear =
            (m_shadows != nullptr && !m_staticRenderDraws.IsEmpty()) ? m_shadows->TileClearPipeline() : rhi::RenderPipelineHandle{};
        if (!m_staticRenderDraws.IsEmpty() && !staticTileClear.IsValid())
        {
            m_staticRenderDraws.Clear();
            for (usize k = 0; k < sceneCount; ++k)
            {
                SceneShadowCtx& ctx = *m_sceneShadowPool[k];
                for (const LocalShadowTile& t : ctx.staticTiles)
                {
                    m_staticRenderDraws.PushBack(AtlasDraw{t, &ctx});
                }
            }
        }
        const bool renderStatic = !m_staticRenderDraws.IsEmpty();
        // Per-renderer ring sizing: count only the atlas passes that actually re-emit casters this frame.
        const u32 localPassCount =
            static_cast<u32>(m_rtAtlasDraws.Size()) + static_cast<u32>(m_staticRenderDraws.Size());

        {
            PROFILE_SCOPE("Compose.Prepare"); // per-frame GPU buffer sizing and pool resets
            for (Renderer* r : m_registry->Unique())
            {
                r->SetShadowMap(shadowMap, shadowGen);
            }
            for (Renderer* r : m_registry->Unique())
            {
                r->SetShadowAtlas(atlasView, atlasGen, localPassCount);
            }
            // Probe capture re-emits the draws once per face (capture is capped at one probe a frame, 6 forward
            // passes); count them into the per-object rings, or the extra passes would starve the forward.
            const u32 captureFaces =
                (m_probeSystem != nullptr && !m_probeSystem->Captures().IsEmpty()) ? 6u : 0u;
            for (Renderer* r : m_registry->Unique())
            {
                r->SetCaptureFacePasses(captureFaces);
            }
            const u32 pickPasses = (m_pick != nullptr) ? m_pick->PendingTotal() : 0u;
            for (Renderer* r : m_registry->Unique())
            {
                r->SetPickPasses(pickPasses);
            }
            u32 sceneLights = 0;
            for (usize k = 0; k < sceneCount; ++k)
            {
                sceneLights += static_cast<u32>(m_sceneShadowPool[k]->scene->Lights().Size());
            }
            for (Renderer* r : m_registry->Unique())
            {
                r->SetSceneLights(sceneLights);
                r->SetViewCount(static_cast<u32>(m_views.ActiveCount()));
            }
            // Each view draws its own cascades from its scene's caster list.
            u32 casterDraws = 0;
            for (usize i = 0; i < m_views.ActiveCount(); ++i)
            {
                if (m_viewSceneIndex[i] != ~0u)
                {
                    const SceneShadowCtx& sctx = *m_sceneShadowPool[m_viewSceneIndex[i]];
                    // The retained meshes' casters draw from its batches, at most one each per pass.
                    casterDraws += static_cast<u32>(sctx.casters.Size()) +
                                   (sctx.meshScene != nullptr ? sctx.meshScene->ObjectCount() : 0u);
                }
            }
            for (Renderer* r : m_registry->Unique())
            {
                r->SetShadowCasterDraws(casterDraws);
            }
            // Reflection probes: upload this frame's records and bind the prefiltered cube array (t8),
            // the probe-metadata SRV (t9) and the count. The forward loops over and blends them. 0 means no probe.
            if (m_probeSystem != nullptr && m_probeSystem->ActiveCount() > 0)
            {
                m_probeSystem->Upload();
                for (Renderer* r : m_registry->Unique())
                {
                    r->SetProbes(m_probeSystem->PrefilterArrayView(), m_probeSystem->ProbeBuffer(),
                                 m_probeSystem->ActiveCount());
                }
            }
            else
            {
                for (Renderer* r : m_registry->Unique())
                {
                    r->SetProbes({}, {}, 0);
                }
            }
            if (m_ibl != nullptr && m_ibl->Ready())
            {
                m_ibl->Upload(
                    *m_encoder); // pending equirect and cubemap uploads, before the graph executes
            }
            // IBL products are per scene: each view's binding rides ResolveAndEmit's
            // RenderRecordContext rather than a frame-global renderer setting.
            for (Renderer* r : m_registry->Unique())
            {
                r->PrepareFrame(totalDraws, m_frameIndex);
            }
            for (Renderer* r : m_registry->Unique())
            {
                r->UploadLocalShadows(
                    Span<const GpuLocalShadow>{m_localShadows.Data(), m_localShadows.Size()},
                    m_frameIndex);
            }
            // Skinning bone upload: write each distinct skeleton instance's matrices once into the bone
            // pool and copy staging to device, before any pass reads them. Every distinct scene goes in
            // one call (a scene's instances cover every view of it), since uploading one scene at a time
            // would overwrite the previous scene's upload.
            if (m_encoder != nullptr)
            {
                m_frameScenes.Clear();
                for (usize k = 0; k < sceneCount; ++k)
                    m_frameScenes.PushBack(m_sceneShadowPool[k]->scene);
                // The retained mesh scenes the camera views draw from, each once: their records, and what
                // the skinning upload then gives bones (their skinned objects' palettes).
                InlineArray<const MeshScene*, 16> meshScenes; // a frame draws few scenes
                for (usize v = 0; v < m_views.ActiveCount(); ++v)
                {
                    const MeshScene* meshScene = m_views.At(v)->MeshSceneToDraw();
                    bool seen = meshScene == nullptr;
                    for (const MeshScene* listed : meshScenes.AsSpan())
                        seen = seen || listed == meshScene;
                    if (!seen)
                        meshScenes.Add(meshScene);
                }
                if (meshScenes.Size() > 0)
                {
                    for (Renderer* r : m_registry->Unique())
                    {
                        r->UploadMeshScenes(meshScenes.AsSpan(), *m_encoder);
                    }
                }
                for (Renderer* r : m_registry->Unique())
                {
                    r->UploadSkinning(m_frameScenes.AsSpan(), *m_encoder);
                }
            }
            if (m_clusters != nullptr)
            {
                m_clusters->PrepareFrame(m_frameIndex, static_cast<u32>(m_views.ActiveCount()));
            } // size the cluster build's per-frame buffers
            m_pass.BeginFrame(m_frameIndex); // reset per-worker pools once (before any view)
        }

        // Declare every view's forward pass into the one frame graph, then let the graph compile
        // (barriers, transient depth allocation) and execute. One graph serves all views.
        {
            PROFILE_SCOPE(
                "Compose.Declare"); // build the frame graph (pass and resource declarations)
            if (m_views.ActiveCount() > 0)
            {
                m_graph.SetOutputSize(m_views.At(0)->Width(), m_views.At(0)->Height());
            }

            // Per-view CSM: import the shared cascade array once; each view fits its own cascades to its
            // camera and renders them into its layer range (so split-screen views don't share a fit).
            rendergraph::RGHandle shadowH;
            const bool shadowActive = hasShadow && shadowMap.IsValid();
            const u32 cascadeCount = (m_shadows != nullptr) ? m_shadows->CascadeCount() : 4u;
            const u32 shadowRes = (m_shadows != nullptr) ? m_shadows->Resolution() : 1024u;

            // IBL precompute, per scene: each scene's authored sky builds into its context's persistent
            // products (env, SH, prefilter; the BRDF LUT is shared) when dirty; each view samples its own
            // scene's set below. The procedural sky tracks the scene's key light (sun disc and ambient).
            if (m_ibl != nullptr && m_ibl->Ready())
            {
                m_ibl->BeginFrame(m_graph);
                for (usize k = 0; k < sceneCount; ++k)
                {
                    SceneShadowCtx& sctx = *m_sceneShadowPool[k];
                    const DirectionalShadow& ds = sctx.scene->DirectionalShadowData();
                    const Float3 sceneSun = ds.valid ? ds.direction : Float3{0.0f, -1.0f, 0.0f};
                    sctx.ibl = m_ibl->Prepare(sctx.scene, sctx.scene->Sky(), sceneSun, m_graph);
                }
            }

            // Local-light shadow atlas: a 2-layer array. Layer 0 (realtime) re-renders every frame;
            // layer 1 (static) only its dirty tiles (renderStatic). Each pass targets its layer
            // (subresource) and renders its tiles (per-tile viewport and scissor). The realtime pass
            // clears its layer; the static pass loads its layer, which holds the clean tiles, and
            // clears each tile it redraws (staticTileClear), or clears whole when it redraws every
            // tile. Every forward pass reads the array, which orders both passes ahead and makes it
            // readable.
            rendergraph::RGHandle atlasH;
            const bool atlasActive =
                atlasView.IsValid() && (!m_rtAtlasDraws.IsEmpty() || staticTileCount > 0);
            if (atlasActive)
            {
                atlasH = m_shadows->ImportAtlas(m_graph, m_frameIndex);
                RendererRegistry* reg = m_registry;
                const u32 atlasRes = m_shadows->AtlasResolution();
                // Declare one layer's depth pass over a draw list (tiles across all scenes; each draw
                // records its own scene's casters). The graph runs each pass's lambda at execute time,
                // ordered before the forward by its ReadTexture of atlasH.
                const auto declareLayer = [&](u32 layer, Array<AtlasDraw>* draws, rhi::RenderPipelineHandle tileClear)
                {
                    if (draws->IsEmpty())
                    {
                        return;
                    }
                    m_graph.AddRenderPass(
                        u8"shadow.atlas",
                        [this, atlasH, reg, draws, atlasRes, layer, tileClear](rendergraph::PassBuilder& b)
                        {
                            rendergraph::RGSubresourceRange sub{};
                            sub.baseArrayLayer = layer;
                            sub.arrayLayerCount = 1;
                            b.SetDepthTarget(atlasH, tileClear.IsValid() ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
                                             rhi::StoreOp::Store, rhi::depth::ClearValue(), sub);
                            b.SetViewport(0, 0, atlasRes,
                                          atlasRes); // pass default; each tile sets its own below
                            b.SetExecute(
                                [this, reg, draws, tileClear](rhi::RenderPassEncoder& rp)
                                {
                                    for (const AtlasDraw& d : *draws)
                                    {
                                        const LocalShadowTile& t = d.tile;
                                        const Span<const DrawItem> casters{d.ctx->casters.Data(),
                                                                           d.ctx->casters.Size()};
                                        rp.SetViewport(static_cast<f32>(t.x), static_cast<f32>(t.y),
                                                       static_cast<f32>(t.w),
                                                       static_cast<f32>(t.h));
                                        rp.SetScissor(static_cast<i32>(t.x), static_cast<i32>(t.y),
                                                      t.w, t.h);
                                        if (tileClear.IsValid())
                                        {
                                            rp.SetPipeline(tileClear); // this tile to the far depth
                                            rp.Draw(3, 1, 0, 0);
                                        }
                                        RecordShadowCasters(rp, casters, *reg, t.viewProj,
                                                            t.cullCenter, t.cullRadius,
                                                            /*frustumCull*/ false, {}, nullptr,
                                                            d.ctx->scene, /*clampCasters*/ false,
                                                            d.ctx->meshScene);
                                    }
                                });
                        });
                };
                declareLayer(0u, &m_rtAtlasDraws, rhi::RenderPipelineHandle{}); // realtime layer, every frame
                if (renderStatic)
                {
                    declareLayer(1u, &m_staticRenderDraws, staticTileClear);
                } // static layer, only dirty tiles
            }
            if (shadowActive)
            {
                shadowH = m_shadows->ImportTarget(m_graph, m_frameIndex);
            }

            // Declare every view's cascade depth passes up front, before any forward pass. The cascade
            // array is one imported resource: if a forward pass sampling the whole array were declared
            // before a later view's cascade writes, those layers would still be in DepthStencilAttachment
            // (not Read) when sampled (VUID-vkCmdExecuteCommands depth-layout). Fitting all cascades first
            // means every layer is written and moved to Read before the first forward sample.
            Array<ShadowBinding> viewShadows;
            viewShadows.Resize(m_views.ActiveCount());
            m_viewShadowDebug.Clear();
            m_viewShadowDebug.Resize(m_views.ActiveCount());
            for (f64& sum : m_shadowCasterSums)
            {
                sum = 0.0;
            }
            for (usize i = 0; i < m_views.ActiveCount(); ++i)
            {
                // Every view (shadowed or not) carries its scene's local-shadow entry base: its lights'
                // scene-relative shadowIndex values offset into the frame's concatenated entry buffer.
                SceneShadowCtx* sctx = (m_viewSceneIndex[i] != ~0u)
                                           ? m_sceneShadowPool[m_viewSceneIndex[i]].Get()
                                           : nullptr;
                viewShadows[i].localShadowEntryBase = (sctx != nullptr) ? sctx->entryBase : 0;
                m_viewShadowDebug[i].localEntryBase = viewShadows[i].localShadowEntryBase;

                if (!shadowActive)
                {
                    continue;
                }
                // The map exists this frame: every view (caster-less scenes and views beyond the
                // cascade budget included) must bind and declare it; see ShadowBinding::MapBound.
                viewShadows[i].sampleView = shadowMap;
                viewShadows[i].handle = shadowH;
                m_viewShadowDebug[i].mapBound = true;
                if (i >= ShadowSystem::kMaxShadowViews)
                {
                    continue;
                }
                // Per-view directional: this view's scene must have a caster (another scene's key light
                // must never shadow, or leak light into, this one).
                if (sctx == nullptr || !sctx->scene->DirectionalShadowData().valid)
                {
                    continue;
                }
                RenderView* v = m_views.At(i);
                const Float3 viewLightDir = sctx->scene->DirectionalShadowData().direction;
                // Shadow distance: how far directional shadows reach. Per-cascade frustum culling keeps
                // this affordable (casters only touch the one cascade they fall in), and SampleCSM
                // far-fades over the last cascade so the boundary dissolves instead of popping. Larger
                // reach covers more ground but spreads cascade texel density (softer near shadows).
                // The scene's reach (its environment settings), from the view's eye (ShadowReach).
                const SceneShadowSettings& reach = sctx->scene->ShadowSettings();
                const f32 shadowDistance = ShadowReach(v->Camera(), reach.distance);
                // Fitted to what the scene draws: a slice over its edge shrinks to the overlap, and
                // one with nothing in it (up into the sky) draws no casters.
                ShadowCascades cascades =
                    ComputeCascades(v->Camera(), viewLightDir, shadowDistance, shadowRes,
                                    Clamp(reach.cascadeSplit, 0.0f, 1.0f), &sctx->receiverBounds);
                for (u32 c = 0; c < cascadeCount; ++c)
                {
                    m_viewShadowDebug[i].cascadesWithReceivers += cascades.hasReceivers[c] ? 1u : 0u;
                }
                cascades.farFade = reach.fadeDistance;
                // The caster light's own biases and strength ride with its cascades.
                const DirectionalShadow& caster = sctx->scene->DirectionalShadowData();
                cascades.normalBias = caster.normalBias;
                cascades.depthBias = caster.depthBias;
                cascades.strength = caster.strength;
                const u32 layerBase = static_cast<u32>(i) * cascadeCount;
                RendererRegistry* reg = m_registry;
                // The casters whose shadow can reach this view. They come from the scene's
                // camera-independent list (built above), not the view's culled draw list, since an
                // off-camera caster can shadow what the view sees; but one whose shadow, swept along
                // the light as far as a cascade carries it, misses everything the view receives
                // shadows on is dropped here, once for all four cascades. Per-cascade frustum culling
                // then keeps each one left to about one cascade.
                {
                    PROFILE_SCOPE("shadow.viewCull");
                    const BoundingFrustum receivers = ShadowReceiverFrustum(v->Camera(), shadowDistance);
                    const Float3 lightDir = Normalized(viewLightDir);
                    // Each cascade draws only the casters whose shadow lands on what it shades: its
                    // slice of the view and the blend band before it (CascadeReceiverDepths). Without
                    // this every cascade whose box holds a forest draws all of it, four times over.
                    // A shadow lookup reaches past its texel (the PCF kernel, the normal offset): the
                    // caster's sphere is widened by that much in the cascade's texels.
                    BoundingFrustum slices[ShadowCascades::kCount];
                    f32 margins[ShadowCascades::kCount] = {};
                    for (u32 c = 0; c < cascadeCount; ++c)
                    {
                        f32 nearDepth = 0.0f;
                        f32 farDepth = 0.0f;
                        CascadeReceiverDepths(cascades, v->Camera().NearZ(), c, nearDepth, farDepth);
                        slices[c] = ShadowSliceFrustum(v->Camera(), nearDepth, farDepth);
                        margins[c] = cascades.texelWorldSize[c] * (2.0f + cascades.normalBias);
                        m_cascadeCasters[i][c].Clear();
                        m_cascadeCasterBounds[i][c].Clear();
                    }
                    u32 reaching = 0;
                    for (usize k = 0; k < sctx->casters.Size(); ++k)
                    {
                        const Float4 bounds = sctx->casterBounds[k];
                        // Its shadow runs along the light no further than the scene's bounds: past
                        // them there is nothing to land on (a tree's shadow ends at the ground).
                        const f32 sweep = ShadowSweepLength(bounds, lightDir, cascades.casterReach, sctx->receiverBounds);
                        if (!CasterShadowReachesView(receivers, lightDir, sweep, bounds))
                        {
                            continue;
                        }
                        ++reaching;
                        for (u32 c = 0; c < cascadeCount; ++c)
                        {
                            const Float4 widened{bounds.x, bounds.y, bounds.z, bounds.w + margins[c]};
                            if (cascades.hasReceivers[c] &&
                                CasterShadowReachesView(slices[c], lightDir, sweep + margins[c], widened))
                            {
                                m_cascadeCasters[i][c].PushBack(sctx->casters[k]);
                                m_cascadeCasterBounds[i][c].PushBack(bounds);
                            }
                        }
                    }
                    // The mesh scene's casters, chosen the same way: a bit per cascade, per object.
                    m_cascadeMeshCasters[i].Clear();
                    if (const MeshScene* meshScene = sctx->meshScene)
                    {
                        const Span<const Float4> spheres = meshScene->Spheres();
                        const Span<const u8> casts = meshScene->Casters();
                        m_cascadeMeshCasters[i].Resize(spheres.Size(), u8{0});
                        for (usize k = 0; k < spheres.Size(); ++k)
                        {
                            const Float4 bounds = spheres[k];
                            if (bounds.w < 0.0f || casts[k] == 0)
                            {
                                continue;
                            }
                            const f32 sweep = ShadowSweepLength(bounds, lightDir, cascades.casterReach, sctx->receiverBounds);
                            if (!CasterShadowReachesView(receivers, lightDir, sweep, bounds))
                            {
                                continue;
                            }
                            ++reaching;
                            u8 mask = 0;
                            for (u32 c = 0; c < cascadeCount; ++c)
                            {
                                const Float4 widened{bounds.x, bounds.y, bounds.z, bounds.w + margins[c]};
                                if (cascades.hasReceivers[c] &&
                                    CasterShadowReachesView(slices[c], lightDir, sweep + margins[c], widened))
                                {
                                    mask = static_cast<u8>(mask | (1u << c));
                                }
                            }
                            m_cascadeMeshCasters[i][k] = mask;
                        }
                    }
                    m_viewShadowDebug[i].directionalCasters = reaching;
                    for (u32 c = 0; c < cascadeCount; ++c)
                    {
                        m_viewShadowDebug[i].cascadeCasters[c] = static_cast<u32>(m_cascadeCasters[i][c].Size());
                    }
                    // The profiler's counters (set as each view adds its share: the frame keeps the
                    // last, the total), which show how many casters each cascade draws.
                    profiler::Profiler& prof = profiler::Profiler::Get();
                    if (!m_shadowCountersRegistered)
                    {
                        m_shadowCounterIds[0] = prof.RegisterCounter(StringView(u8"Shadow casters"), profiler::CounterUnit::Count);
                        for (u32 c = 0; c < ShadowCascades::kCount; ++c)
                        {
                            const String name = Format(u8"Shadow casters cascade {}", c + 1);
                            m_shadowCounterIds[1 + c] = prof.RegisterCounter(name.AsView(), profiler::CounterUnit::Count);
                        }
                        m_shadowCountersRegistered = true;
                    }
                    m_shadowCasterSums[0] += static_cast<f64>(reaching);
                    prof.SetCounter(m_shadowCounterIds[0], m_shadowCasterSums[0]);
                    for (u32 c = 0; c < cascadeCount; ++c)
                    {
                        m_shadowCasterSums[1 + c] += static_cast<f64>(m_cascadeCasters[i][c].Size());
                        prof.SetCounter(m_shadowCounterIds[1 + c], m_shadowCasterSums[1 + c]);
                    }
                }
                for (u32 c = 0; c < cascadeCount; ++c)
                {
                    const Float4x4 cascadeVP = cascades.viewProj[c];
                    const u32 layer = layerBase + c;
                    // Still cleared when it has nothing to shadow, so its layer never holds an old frame.
                    const bool draws = cascades.hasReceivers[c];
                    m_graph.AddRenderPass(
                        u8"shadow.cascade",
                        [this, shadowH, cascadeVP, shadowRes, layer, reg, sctx, i, c, draws,
                         v](rendergraph::PassBuilder& b)
                        {
                            rendergraph::RGSubresourceRange sub{};
                            sub.baseArrayLayer = layer;
                            sub.arrayLayerCount = 1;
                            b.SetDepthTarget(shadowH, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                             rhi::depth::ClearValue(), sub);
                            b.SetViewport(0, 0, shadowRes, shadowRes);
                            b.SetExecute(
                                [this, cascadeVP, reg, sctx, i, c, draws, v](rhi::RenderPassEncoder& rp)
                                {
                                    if (!draws)
                                    {
                                        return;
                                    }
                                    const Span<const DrawItem> casters{m_cascadeCasters[i][c].Data(),
                                                                       m_cascadeCasters[i][c].Size()};
                                    const Span<const Float4> bounds{m_cascadeCasterBounds[i][c].Data(),
                                                                    m_cascadeCasterBounds[i][c].Size()};
                                    // Cascades follow their owning view's LOD selection, so
                                    // the shadow matches what the view draws.
                                    RecordShadowCasters(rp, casters, *reg, cascadeVP, {}, 0.0f,
                                                        /*frustumCull*/ true, bounds, v,
                                                        sctx->scene, /*clampCasters*/ true,
                                                        sctx->meshScene,
                                                        Span<const u8>{m_cascadeMeshCasters[i].Data(),
                                                                       m_cascadeMeshCasters[i].Size()},
                                                        static_cast<u8>(1u << c));
                                });
                        });
                }
                ShadowBinding& sb = viewShadows[i];
                sb.cascades = cascades;
                sb.layerBase = layerBase;
                sb.valid = true;
                m_viewShadowDebug[i].directional = true;
            }

            // Reflection probe: initialize the captured-cube layout once (so uncaptured slices are ShaderRead,
            // not UNDEFINED, under the whole-array SRV) and import it once, so the capture passes and the main
            // forward's ReadTexture share one imported resource (which orders capture before forward).
            rendergraph::RGHandle probeCapturedH, probePrefilteredH;
            bool probeActive = false;
            if (m_probeSystem != nullptr && m_probeSystem->ActiveCount() > 0 &&
                m_encoder != nullptr)
            {
                m_probeSystem->InitLayouts(*m_encoder);
                probeCapturedH = m_probeSystem->ImportCaptured(m_graph);
                probePrefilteredH = m_probeSystem->ImportPrefiltered(
                    m_graph); // the separate texture the forward samples
                probeActive = true;
            }

            // ---- Reflection probe capture -------------------------------------------------------------
            // Render each dirty probe's 6 faces (lit forward and sky, HDR) into its captured-cube slices before
            // the main views, which sample the result. Feedback-safe: the capture forward samples only its
            // scene's IBL, never the probe array. Capped at one probe a frame.
            if (probeActive && m_ibl != nullptr && m_ibl->Ready() &&
                !m_probeSystem->Captures().IsEmpty())
            {
                const rendergraph::RGHandle capturedH = probeCapturedH;
                const u32 res = m_probeSystem->Resolution(); // the arrays' size (BeginFrame keeps them at it)
                const f32 nearZ = ReflectionProbeSystem::kCaptureNear;
                const f32 farZ = ReflectionProbeSystem::kCaptureFar;
                // Round-robin: capture one dirty probe per frame, cycling through them. Keeps the capture to 6
                // faces a frame (fits the sky-uniform slots 2..7) and spreads multi-probe and Realtime re-capture.
                const Span<const ReflectionProbeSystem::CaptureTask> captures =
                    m_probeSystem->Captures();
                const ReflectionProbeSystem::CaptureTask task =
                    captures[m_probeCaptureCursor % captures.Size()];
                ++m_probeCaptureCursor;
                // The capture renders the probe's owning scene (a probe in scene B must never bake
                // scene A's geometry) and lights with its own scene's IBL context, never another sky's.
                const ExtractedScene* captureScene = task.scene;
                IBLSystem::Context* capCtx = nullptr;
                const MeshScene* captureMeshes = nullptr; // the scene's retained meshes, if its views draw them
                for (usize k = 0; k < sceneCount; ++k)
                {
                    if (m_sceneShadowPool[k]->scene == captureScene)
                    {
                        capCtx = m_sceneShadowPool[k]->ibl;
                        captureMeshes = m_sceneShadowPool[k]->meshScene;
                        break;
                    }
                }
                if (captureScene != nullptr && capCtx != nullptr)
                {
                    IblBinding capIbl;
                    capIbl.prefilterHandle = capCtx->PrefilterHandle();
                    capIbl.brdfHandle = m_ibl->BrdfHandle();
                    capIbl.shHandle = capCtx->ShHandle();
                    capIbl.shBuffer = capCtx->ShBuffer();
                    capIbl.prefilterView = capCtx->PrefilterView();
                    capIbl.brdfView = m_ibl->BrdfView();
                    capIbl.maxLod = m_ibl->MaxLod();
                    capIbl.generation = capCtx->Generation();
                    capIbl.valid = true;
                    // Reuse the primary view's CSM binding (handle and cascades) and the local atlas. The capture
                    // forward's shader statically samples both depth textures, so the binding must be valid or the
                    // graph won't move them to DEPTH_STENCIL_READ_ONLY (they'd still be in ATTACHMENT layout).
                    // The cascades are geometrically the primary camera's, an approximation for a face.
                    ShadowBinding capShadow =
                        viewShadows.IsEmpty() ? ShadowBinding{} : viewShadows[0];
                    capShadow.atlasHandle = atlasH;
                    capShadow.atlasValid = atlasActive;
                    const u32 layerBase = ReflectionProbeSystem::LayerBase(task.slot);
                    const f32 sunInt = capCtx->HasSunDisc() ? capCtx->SunIntensity() : 0.0f;
                    for (u32 face = 0; face < 6; ++face)
                    {
                        const ViewCamera fc = ProbeFaceCamera(task.center, face, nearZ, farZ);
                        RenderView& cv = m_captureViews[face];
                        cv.Bind(*captureScene, fc, ViewSettings{}, {},
                                ReflectionProbeSystem::kCubeFormat, res, res);
                        cv.SetMeshScene(captureMeshes); // a face draws what the scene's cameras draw from
                        cv.BuildDrawList(m_sortScratch);

                        const rendergraph::RGHandle capDepth = m_graph.CreateTransient(
                            u8"probe.depth",
                            rendergraph::RGTextureDesc(m_pass.DepthFormat(), res, res));
                        const rendergraph::RGHandle capNormal = m_graph.CreateTransient(
                            u8"probe.normal", rendergraph::RGTextureDesc(kGNormalFormat, res, res));
                        const rendergraph::RGHandle capVel = m_graph.CreateTransient(
                            u8"probe.velocity",
                            rendergraph::RGTextureDesc(kGVelocityFormat, res, res));
                        const rendergraph::RGHandle capMaterial = m_graph.CreateTransient(
                            u8"probe.material",
                            rendergraph::RGTextureDesc(kGMaterialFormat, res, res));
                        const rendergraph::RGHandle capAlbedo = m_graph.CreateTransient(
                            u8"probe.albedo", rendergraph::RGTextureDesc(kGAlbedoFormat, res, res));

                        rendergraph::RGSubresourceRange sub{};
                        sub.baseArrayLayer = layerBase + face;
                        sub.arrayLayerCount = 1;

                        const Float4x4 faceVP = fc.ViewProjection();
                        // Lit forward: cluster {} binds the dummy cluster, so the all-lights fallback
                        // runs (no per-face build); clear depth (no prepass); write only color slot 0
                        // into this cube face.
                        m_pass.DeclarePass(
                            cv, *m_registry, m_graph, m_frameIndex,
                            /*viewIndex*/ kCaptureViewIndexBase + face, capturedH, capDepth,
                            /*clearColor*/ true, ReflectionProbeSystem::kCubeFormat, capNormal,
                            capVel, capMaterial, capAlbedo, faceVP, Float2{0, 0}, Float2{0, 0},
                            ClusterBinding{}, capShadow, capIbl, rhi::LoadOp::Clear, sub);
                        // Sky into the same face, after the forward (loads the captured depth).
                        // The capture's own view indices (the forward's, above): never a main view's, so the
                        // capture never shares SkyPass's per-view slot with one, or with another face; otherwise
                        // the last recorder wins the shared slot and the captured sky reads a main view's camera.
                        m_sky->DeclareSky(m_graph, capturedH, capVel, capDepth, capCtx->EnvHandle(),
                                          capCtx->EnvView(), ReflectionProbeSystem::kCubeFormat,
                                          m_pass.DepthFormat(), Inverse(faceVP), faceVP,
                                          Float2{0, 0}, Float2{0, 0}, task.center,
                                          capCtx->SkyBackgroundIntensity(), capCtx->SunDir(),
                                          capCtx->SunAngularSize(), Float3{1.0f, 0.98f, 0.92f},
                                          sunInt, 0, 0, res, res, m_frameIndex,
                                          /*viewIndex*/ kCaptureViewIndexBase + face, capCtx->Uid(),
                                          /*samples*/ 1u, sub); // probe capture is single-sample
                    }
                    // Blit captured into prefiltered mip 0 (a flip that corrects the RH-LookAt mirror) so the
                    // forward samples a separate texture, never the captured cube it just wrote; then
                    // GGX-convolve mip 0 into the rougher mips (roughness reflections).
                    m_probeSystem->DeclareBlit(m_graph, capturedH, probePrefilteredH, task.slot);
                    m_probeSystem->DeclarePrefilter(m_graph, probePrefilteredH, task.slot);
                    m_probeSystem->MarkCaptured(task.slot);
                } // captureScene and capCtx valid
            }

            // Import each distinct target once (so the graph orders all views writing it as one
            // resource). The first view to a target clears it; later views into the same target Load,
            // preserving earlier views' regions (split-screen). Targets are few, so a linear scan is fine.
            struct TargetImport
            {
                rhi::TextureViewHandle target;
                rendergraph::RGHandle handle;
                u32 w;
                u32 h;
                rhi::TextureFormat fmt;
            };
            Array<TargetImport> imported;
            // Bracket the decal ring once for the whole per-view loop (each view accumulates its own slots).
            if (m_decalPass != nullptr)
            {
                m_decalPass->BeginFrame(m_frameIndex);
            }
            // Resources declared before the per-view loop (shadow atlas, IBL, cluster data)
            // are frame-global; the debug-view lookup below searches this view's own range
            // first (names repeat per view: every view has a "forward.depth"), then falls
            // back to the frame-global prefix.
            const usize frameGlobalResourceEnd = m_graph.Resources().Size();
            for (usize i = 0; i < m_views.ActiveCount(); ++i)
            {
                RenderView* v = m_views.At(i);
                const usize viewResourceBase = m_graph.Resources().Size();
                // Semantic debug views blit the scene HDR raw (tonemap would grade the
                // encoded terms); set on the tonemap path, invalid when no blit is needed.
                rendergraph::RGHandle debugSemanticSrc{};
                rhi::TextureViewHandle tgt = v->Target();
                if (!tgt.IsValid())
                {
                    continue;
                }

                rendergraph::RGHandle colorH;
                bool found = false;
                for (const TargetImport& ti : imported)
                {
                    if (ti.target == tgt)
                    {
                        colorH = ti.handle;
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    // Backbuffer (targetTexture null): current and final are both RenderTarget; the host did
                    // Undefined to RenderTarget and will Present, so the graph adds no barrier. Offscreen
                    // (targetTexture set): the graph moves it from current to RenderTarget to final (ShaderRead
                    // or CopySrc, say, so the caller can sample or blit the result).
                    const ViewSettings& s = v->Settings();
                    colorH = m_graph.ImportTarget(u8"forward.color", s.targetTexture, tgt,
                                                  s.targetFinalState, s.targetCurrentState);
                    if (s.targetAlternateView.IsValid())
                    {
                        m_graph.SetAlternateView(colorH, s.targetAlternateView);
                    }
                    imported.PushBack(TargetImport{tgt, colorH, v->OutputWidth(), v->OutputHeight(),
                                                   v->TargetFormat()});
                }
                // A view drawn at a scene size of its own renders the whole chain into a scene
                // sized image of the target's format, every pass unchanged at that size, and a last
                // pass scales the finished image into the view's rectangle of the real target
                // (the present copy below), which is where the target's clear then happens.
                const rendergraph::RGHandle targetH = colorH;
                const bool clearTarget = !found; // first view to a target clears it; later views Load
                const bool scaled = v->IsScaled() && m_tonemap != nullptr;
                // A camera that blends encoded draws its post tonemap pass through the target's
                // UNORM twin; an intermediate standing in for the target is made with one.
                const bool encodedBlending =
                    v->Settings().encodedBlending && rhi::IsSrgb(v->TargetFormat());
                if (scaled)
                {
                    colorH = m_graph.CreateTransient(u8"view.scene",
                                                     IntermediateDesc(*v, encodedBlending));
                }
                const bool clearColor = scaled || clearTarget;

                // Cluster build (compute) declared before the forward pass so the graph orders the
                // light-binning write ahead of the shading read. viewIndex isolates per-view buffers.
                const u32 viewIndex = static_cast<u32>(i);
                // The view's between-frame state lives in its history slot, found by its key
                // (not its place in the list, which a render texture drawn only on some frames
                // shifts). A slot new to this view starts clean, and so does a view drawn from
                // another camera than last frame (a cut).
                bool historyFresh = false;
                const u32 historySlot = HistorySlotFor(v->Settings().historyKey, viewIndex, historyFresh,
                                                       v->Settings().cameraKey);
                if (historyFresh)
                {
                    if (m_taa != nullptr)
                    {
                        m_taa->InvalidateHistory(historySlot);
                    }
                    if (m_ssr != nullptr)
                    {
                        m_ssr->InvalidateHistory(historySlot);
                    }
                    if (m_ssgi != nullptr)
                    {
                        m_ssgi->InvalidateHistory(historySlot);
                    }
                    if (m_exposurePass != nullptr)
                    {
                        m_exposurePass->InvalidateHistory(historySlot);
                    }
                }
                ClusterBinding cluster;
                if (m_clusters != nullptr)
                {
                    cluster = m_clusters->DeclareBuild(m_graph, *v, m_frameIndex, viewIndex);
                }

                // This view's CSM cascades (fit and declared up front, above). Cascades stay on the view's
                // camera-culled draw list; they're already camera-coupled (refit per frame).
                ShadowBinding shadow = viewShadows[i];
                // The local-light atlas is scene-global (one pass for all views); every view depends on it.
                shadow.atlasHandle = atlasH;
                shadow.atlasValid = atlasActive;

                // This view's scene context (shadow, probe and IBL composition all key off it).
                SceneShadowCtx* viewScene = (m_viewSceneIndex[i] != ~0u)
                                                ? m_sceneShadowPool[m_viewSceneIndex[i]].Get()
                                                : nullptr;

                // This view's scene's probe-record range (the records buffer is the scenes' ranges
                // concatenated in extraction order; the shader offsets its probe loop by the base).
                ReflectionProbeSystem::ProbeRange probeRange;
                if (m_probeSystem != nullptr && probeActive)
                {
                    probeRange = m_probeSystem->RangeFor(v->Scene());
                }

                // This view's scene's IBL products for the forward to sample and order against this
                // frame (per-scene contexts; the BRDF LUT is the shared piece).
                IblBinding ibl;
                IBLSystem::Context* viewIblCtx = (viewScene != nullptr) ? viewScene->ibl : nullptr;
                if (viewIblCtx != nullptr)
                {
                    ibl.prefilterHandle = viewIblCtx->PrefilterHandle();
                    ibl.brdfHandle = m_ibl->BrdfHandle();
                    ibl.shHandle = viewIblCtx->ShHandle();
                    ibl.shBuffer = viewIblCtx->ShBuffer();
                    ibl.prefilterView = viewIblCtx->PrefilterView();
                    ibl.brdfView = m_ibl->BrdfView();
                    ibl.maxLod = m_ibl->MaxLod();
                    ibl.generation = viewIblCtx->Generation();
                    ibl.valid = true;
                }

                // Scene-pass MSAA: the opaque G-buffer (depth, aux and HDR) renders
                // multisampled at the view's count, then resolves to 1x after opaque, sky and decals for the
                // 1x post stack. msaaSamples == 1 (off, or no resolve pass) leaves every desc single-
                // sample, the same as the single-sample path.
                // MSAA engages only in the HDR (tonemap) path: it resolves into a 1x HDR the post stack
                // consumes. The no-tonemap fallback renders forward straight into the 1x target, where an
                // MSAA depth and aux would mismatch, so it stays single-sample.
                const u8 msaaSamples = (m_msaaResolve != nullptr && m_tonemap != nullptr &&
                                        v->Settings().post.msaaSamples > 1)
                                           ? v->Settings().post.msaaSamples
                                           : static_cast<u8>(1);
                const auto msaaDesc = [msaaSamples](rhi::TextureFormat fmt, u32 w, u32 h)
                {
                    rendergraph::RGTextureDesc d(fmt, w, h);
                    d.sampleCount = msaaSamples;
                    return d;
                };
                // Per-view depth, shared by the forward pass and the sky pass (sky depth-tests against it).
                const rendergraph::RGHandle depth = m_graph.CreateTransient(
                    u8"forward.depth", msaaDesc(m_pass.DepthFormat(), v->Width(), v->Height()));
                // Per-view MRT G-buffer aux targets (view-space normal and motion vector), written by the
                // forward pass and consumed by the post stack (TAA, GTAO).
                const rendergraph::RGHandle normalT = m_graph.CreateTransient(
                    u8"forward.normal", msaaDesc(kGNormalFormat, v->Width(), v->Height()));
                const rendergraph::RGHandle velocityT = m_graph.CreateTransient(
                    u8"forward.velocity", msaaDesc(kGVelocityFormat, v->Width(), v->Height()));
                // Roughness and metallic G-buffer, consumed by the SSR pass (roughness gates and fades reflections).
                const rendergraph::RGHandle materialT = m_graph.CreateTransient(
                    u8"forward.material", msaaDesc(kGMaterialFormat, v->Width(), v->Height()));
                // Diffuse albedo G-buffer, consumed by SSGI (the bounce it gathers is tinted by it).
                const rendergraph::RGHandle albedoT = m_graph.CreateTransient(
                    u8"forward.albedo", msaaDesc(kGAlbedoFormat, v->Width(), v->Height()));
                // Depth for 1x overlay passes that render into the final LDR after post (debug draw): the
                // scene `depth` when off, but the resolved 1x depth under MSAA (a 1x overlay can't depth-
                // test a 4x attachment). Set to postDepth inside the HDR MSAA block below.
                rendergraph::RGHandle overlayDepth = depth;

                // Per-view authored post (exposure, tonemap, bloom, AO, AA, SSR), resolved by the RenderSubsystem
                // from the scene's PostProcessSettings (or the legacy global override). Read per view here.
                const ViewPostConfig& post = v->Settings().post;

                // GPU picking: a view whose viewport has pending pick requests re-emits its draws
                // as id writers into per-request rect-sized targets. Declared before the TAA jitter
                // below mutates the camera: a pick must see the unjittered pixel grid (a 1x1 crop
                // would otherwise slide up to half a pixel).
                if (m_pick != nullptr && v->Settings().viewportKey != nullptr &&
                    m_pick->PendingCount(v->Settings().viewportKey) > 0)
                {
                    m_pick->DeclarePasses(m_graph, v->Settings().viewportKey, v->Camera().view,
                                          v->Camera().projection, v->ViewportWidth(),
                                          v->ViewportHeight(), m_pass.DepthFormat(), m_frameIndex,
                                          &RenderFrame::RecordPickIdsThunk, this, v);
                }

                // TAA jitter: sub-pixel-offset the projection so the resolve accumulates supersamples. Applied
                // before reading the view-proj, so the prepass, forward and sky all use the same jittered matrix
                // (mismatched depth would break the prepass early-Z). Off when TAA is disabled (per view).
                const Float4x4 unjitteredVP =
                    v->Camera()
                        .ViewProjection(); // captured before jitter (transparent draws with this, after TAA)
                // The sky's own view-projection. A perspective view's is the view's; an orthographic
                // view's rays are parallel, which would paint the whole background one colour, so the
                // sky draws as a 60 degree perspective with the same view would see it, and its motion
                // comes from that stand-in turning.
                const Float4x4 skyViewProj = SkyViewProjection(v->Camera());
                Float2 jitter{0.0f, 0.0f};
                if (post.taaEnabled && m_taa != nullptr)
                {
                    jitter = HaltonJitter(m_jitterIndex, v->Width(), v->Height());
                    v->ApplyProjectionJitter(jitter.x, jitter.y);
                    m_anyViewTaa =
                        true; // advance the Halton phase once this frame (any view used TAA)
                }
                // Motion vectors: this view's previous-frame (jittered) view-proj and jitter (no motion on first
                // sight). Record this frame's for next frame.
                const Float4x4 curViewProj = v->Camera().ViewProjection(); // jittered when TAA is on
                const Float4x4 prevViewProj = (!historyFresh && historySlot < m_prevViewProj.Size())
                                                  ? m_prevViewProj[historySlot]
                                                  : curViewProj;
                if (m_curViewProj.Size() <= historySlot)
                {
                    m_curViewProj.Resize(historySlot + 1u, curViewProj);
                }
                m_curViewProj[historySlot] = curViewProj;
                const Float2 prevJitter = (!historyFresh && historySlot < m_prevJitter.Size())
                                              ? m_prevJitter[historySlot]
                                              : jitter;
                if (m_curJitter.Size() <= historySlot)
                {
                    m_curJitter.Resize(historySlot + 1u, jitter);
                }
                m_curJitter[historySlot] = jitter;
                const Float4x4 prevSkyViewProj =
                    (!historyFresh && historySlot < m_prevSkyViewProj.Size())
                        ? m_prevSkyViewProj[historySlot]
                        : skyViewProj;
                if (m_curSkyViewProj.Size() <= historySlot)
                {
                    m_curSkyViewProj.Resize(historySlot + 1u, skyViewProj);
                }
                m_curSkyViewProj[historySlot] = skyViewProj;

                // Depth prepass: opaque only, clears and writes the camera depth so the forward pass shades
                // each opaque pixel once (early-Z via LessEqual). Declared before the forward, which Loads it.
                {
                    RenderView* pv = v;
                    RendererRegistry* reg = m_registry;
                    const u32 vi = viewIndex;
                    m_graph.AddRenderPass(
                        u8"depth.prepass",
                        [this, depth, pv, reg, vi](rendergraph::PassBuilder& b)
                        {
                            b.SetDepthTarget(depth, rhi::LoadOp::Clear, rhi::StoreOp::Store);
                            b.SetViewport(pv->ViewportX(), pv->ViewportY(), pv->ViewportWidth(),
                                          pv->ViewportHeight());
                            b.NeverCull();
                            b.SetExecute([this, pv, reg, vi](rhi::RenderPassEncoder& rp)
                                         { RecordDepthPrepass(rp, *pv, *reg, vi); });
                        });
                }

                // Declare the visible sky into `colorTarget` after the forward pass (if IBL and sky are active).
                const auto declareSky = [&](rendergraph::RGHandle colorTarget,
                                            rendergraph::RGHandle velocityTarget,
                                            rhi::TextureFormat colorFmt)
                {
                    if (m_sky == nullptr || viewIblCtx == nullptr)
                    {
                        return;
                    }
                    // Reconstruct the sky ray from the unjittered view-proj: the background is at infinity, so
                    // jittering its sampling buys almost no AA but makes it oscillate sub-pixel each frame, a
                    // wobble TAA can only partly cancel. Unjittered, the sky is temporally invariant under a
                    // static camera; the sky pass still writes a geometric motion vector so rotation reprojects.
                    // An orthographic view's stand-in is unjittered both frames: no jitter to remove.
                    const bool standIn = v->Camera().IsOrthographic();
                    const Float4x4 invVP = Inverse(skyViewProj);
                    // The crisp analytic sun disc is for untextured skies; textured envs carry their own sun.
                    const f32 sunInt = viewIblCtx->HasSunDisc() ? viewIblCtx->SunIntensity() : 0.0f;
                    m_sky->DeclareSky(m_graph, colorTarget, velocityTarget, depth,
                                      viewIblCtx->EnvHandle(), viewIblCtx->EnvView(), colorFmt,
                                      m_pass.DepthFormat(), invVP,
                                      standIn ? prevSkyViewProj : prevViewProj,
                                      standIn ? Float2{0, 0} : jitter,
                                      standIn ? Float2{0, 0} : prevJitter, v->Camera().position,
                                      viewIblCtx->SkyBackgroundIntensity(),
                                      viewIblCtx->SunDir(), viewIblCtx->SunAngularSize(),
                                      Float3{1.0f, 0.98f, 0.92f}, sunInt, v->ViewportX(),
                                      v->ViewportY(), v->ViewportWidth(), v->ViewportHeight(),
                                      m_frameIndex, viewIndex, viewIblCtx->Uid(), msaaSamples);
                };

                if (m_tonemap != nullptr)
                {
                    // HDR path: forward renders linear HDR into a transient, then the tonemap pass
                    // resolves it (exposure, tonemap, OETF) into the LDR target.
                    const rendergraph::RGHandle hdr = m_graph.CreateTransient(
                        u8"forward.hdr", msaaDesc(m_tonemap->HdrFormat(), v->Width(), v->Height()));
                    m_pass.DeclarePass(*v, *m_registry, m_graph, m_frameIndex, viewIndex, hdr,
                                       depth, /*clear*/ true, m_tonemap->HdrFormat(), normalT,
                                       velocityT, materialT, albedoT, prevViewProj, jitter, prevJitter,
                                       cluster, shadow, ibl, rhi::LoadOp::Load,
                                       rendergraph::RGSubresourceRange{}, probePrefilteredH,
                                       probeActive, probeRange.base, probeRange.count);
                    declareSky(
                        hdr, velocityT,
                        m_tonemap
                            ->HdrFormat()); // sky into HDR (and camera-motion velocity), before TAA
                    // Scene-pass MSAA resolve:
                    // opaque and sky wrote the MSAA G-buffer; resolve the scene color (hardware
                    // averaged resolve attachment) and the depth and aux (first-sample shader resolve) to
                    // 1x here, so the whole post stack (SSR, AO, TAA) and transparent run on 1x exactly as
                    // in the single-sample path. The graph schedules the resolves by dependency, after the
                    // last G-buffer writer and before the first 1x consumer. When msaaSamples == 1 the
                    // post* handles alias the originals and no resolve passes are emitted.
                    rendergraph::RGHandle postHdr = hdr, postDepth = depth, postNormal = normalT,
                                          postVelocity = velocityT, postMaterial = materialT,
                                          postAlbedo = albedoT;
                debugSemanticSrc = hdr; // updated to the 1x resolve below when MSAA is on
                    if (msaaSamples > 1)
                    {
                        postHdr = m_graph.CreateTransient(
                            u8"forward.hdr.resolved",
                            rendergraph::RGTextureDesc(m_tonemap->HdrFormat(), v->Width(),
                                                       v->Height()));
                        const rendergraph::RGHandle msaaHdr = hdr;
                        const rendergraph::RGHandle resolvedHdr = postHdr;
                        // Empty pass: the MSAA color loads and resolves to 1x at pass end (fixed-function
                        // resolve attachment on both backends: no draws, never a blit).
                        m_graph.AddRenderPass(u8"msaa.colorResolve",
                                              [msaaHdr, resolvedHdr](rendergraph::PassBuilder& b)
                                              {
                                                  b.SetColorTarget(0, msaaHdr, rhi::LoadOp::Load,
                                                                   rhi::StoreOp::Store);
                                                  b.SetResolveTarget(0, resolvedHdr);
                                                  b.NeverCull();
                                                  b.SetExecute([](rhi::RenderPassEncoder&) {});
                                              });
                        const MsaaResolveOutputs r = m_msaaResolve->DeclareResolve(
                            m_graph, depth, normalT, velocityT, materialT, albedoT, m_pass.DepthFormat(),
                            v->Width(), v->Height());
                        postDepth = r.depth;
                        postNormal = r.normal;
                        postVelocity = r.velocity;
                        postMaterial = r.material;
                        postAlbedo = r.albedo;
                        overlayDepth = postDepth; // 1x overlays (debug draw) test the resolved depth
                        debugSemanticSrc = postHdr;
                    }
                    // Screen-space decals: reconstruct world position from the scene depth and blend the decal
                    // texture into the lit HDR. Placed after the resolve so that, like AO and SSR, decals sample
                    // the 1x resolved depth, never the MSAA attachment (WebGPU forbids sampling a multisampled
                    // texture through a Texture2D and sampler; sample 0 of the MSAA depth is the resolved depth,
                    // so reconstruction is identical). Still before SSR, AO and TAA, so decals feed SSR and are
                    // TAA-resolved. With MSAA off, postHdr and postDepth alias hdr and depth. Uses the jittered
                    // view-proj (it matches the depth).
                    if (m_decalPass != nullptr && v->Scene() != nullptr)
                    {
                        m_decalPass->DeclareDecals(m_graph, postHdr, postDepth, v->Scene()->Decals(),
                                                   curViewProj, v->Width(), v->Height(),
                                                   v->ViewportX(), v->ViewportY(),
                                                   v->ViewportWidth(), v->ViewportHeight(),
                                                   /*samples*/ 1u);
                    }
                    // Screen-space GI: one diffuse bounce gathered from the lit HDR, before
                    // SSR so reflections see the bounce. Where a ray hits, the bounce (tinted by the
                    // albedo G-buffer) replaces the ambient the forward lit with, so the composite is
                    // given that ambient: the same SH sky, dimmer and flat fill (see :ssgi). Produces
                    // a fresh HDR the rest of the chain consumes.
                    rendergraph::RGHandle sceneHdr = postHdr;
                    if (m_ssgi != nullptr && post.ssgiEnabled)
                    {
                        SsgiPass::Params ssgiParams;
                        ssgiParams.intensity = post.ssgiIntensity;
                        ssgiParams.rayCount = Clamp(static_cast<i32>(post.ssgiRayCount), 1, 4);
                        ssgiParams.maxSteps = Max(static_cast<i32>(post.ssgiMaxSteps), 1);
                        SsgiPass::Sky sky;
                        // The forward's own test for using the scene's IBL (MeshRenderer view set).
                        if (ibl.valid && ibl.shBuffer.IsValid() && ibl.prefilterView.IsValid() &&
                            ibl.brdfView.IsValid())
                        {
                            sky.shBuffer = ibl.shBuffer;
                            sky.shHandle = ibl.shHandle;
                            sky.generation = ibl.generation;
                        }
                        if (v->Scene() != nullptr)
                        {
                            sky.ambient = v->Scene()->Ambient();
                            sky.iblDiffuse = v->Scene()->Sky().iblDiffuseIntensity;
                        }
                        sky.viewToWorld = Inverse(v->Camera().view);
                        sceneHdr = m_ssgi->DeclareSsgi(
                            m_graph, sceneHdr, postDepth, postNormal, postVelocity, postAlbedo, sky,
                            v->Width(), v->Height(), v->ViewportX(), v->ViewportY(),
                            v->ViewportWidth(), v->ViewportHeight(), Inverse(v->Camera().projection),
                            v->Camera().projection, ssgiParams, historySlot, m_noiseFrame);
                    }
                    // Screen-space reflections: reflect the lit HDR (sky, opaque, decals) into itself, after
                    // decals and before AO and TAA (so the resolve stabilizes the march). Reads the roughness
                    // G-buffer to gate and fade; lerps over the IBL specular where it hits. Produces a fresh HDR.
                    if (m_ssr != nullptr && post.ssrEnabled)
                    {
                        // Per-view enable, intensity and step budget over the frame-global SSR config
                        // (a lower frame-global step count, a debug panel's, stands).
                        SsrPass::Params ssrParams = m_ssrParams;
                        ssrParams.intensity = post.ssrIntensity;
                        ssrParams.maxSteps = Min(ssrParams.maxSteps, Max(static_cast<i32>(post.ssrMaxSteps), 1));
                        sceneHdr = m_ssr->DeclareSsr(
                            m_graph, sceneHdr, postDepth, postNormal, postMaterial, postVelocity,
                            v->Width(), v->Height(), v->ViewportX(), v->ViewportY(), v->ViewportWidth(),
                            v->ViewportHeight(), Inverse(v->Camera().projection),
                            v->Camera().projection, ssrParams, historySlot);
                    }
                    // AO (GTAO or SSAO) from the opaque depth and normal G-buffer, computed before the TAA resolve
                    // and multiplied into the HDR before TAA, so TAA stabilizes it (applying AO after TAA wobbles,
                    // since the AO is computed from the jittered G-buffer and shifts sub-pixel each frame).
                    // AO debug stays a frame-global renderer toggle (not authored content).
                    const AoMode viewAoMode = static_cast<AoMode>(post.aoMode);
                    const bool aoActive = (viewAoMode != AoMode::Off) || m_aoDebug != 0;
                    const AoMode aoMode = (viewAoMode != AoMode::Off)
                                              ? viewAoMode
                                              : AoMode::GTAO; // debug needs a generator
                    rendergraph::RGHandle aoH{};
                    if (m_ao != nullptr && aoActive)
                    {
                        aoH = m_ao->DeclareAo(m_graph, postDepth, postNormal, v->Width(), v->Height(),
                                              v->ViewportX(), v->ViewportY(), v->ViewportWidth(),
                                              v->ViewportHeight(), Inverse(v->Camera().projection),
                                              v->Camera().projection, post.aoRadius,
                                              post.aoIntensity, m_frameIndex, aoMode,
                                              AoBudget{post.ssaoSamples, post.gtaoSlices, post.gtaoSteps},
                                              m_aoDebug);
                    }
                    const bool showAo =
                        aoH.IsValid() && m_aoDebug != 0; // debug: AO or channel straight to screen
                    rendergraph::RGHandle litHdr = sceneHdr;
                    if (aoH.IsValid() && viewAoMode != AoMode::Off && m_aoDebug == 0)
                    {
                        litHdr = m_ao->DeclareApply(m_graph, sceneHdr, aoH, v->Width(), v->Height(),
                                                    post.aoStrength);
                    }
                    // TAA resolves the jittered opaque, sky and AO HDR into a stable HDR. Transparent then
                    // composites on the resolved image (see below), so it's never temporally accumulated (no
                    // ghost) or jittered (no wobble). Bloom and tonemap run on the resolved color.
                    rendergraph::RGHandle sceneColor = litHdr;
                    if (post.taaEnabled && m_taa != nullptr)
                    {
                        sceneColor = m_taa->DeclareTaa(
                            m_graph, litHdr, postVelocity, postDepth, historySlot, v->Width(),
                            v->Height(), v->ViewportX(), v->ViewportY(), v->ViewportWidth(),
                            v->ViewportHeight(), post.taaBlend, post.taaGamma, m_taaMotionScale,
                            v->Camera().NearZ(), v->Camera().FarZ(),
                            v->Camera().IsOrthographic());
                    }
                    // Transparent (blended) after TAA, into the resolved image, with the unjittered projection:
                    // color-only, depth read-only against the opaque depth, back to front. Under MSAA it
                    // tests against the sample-0-resolved 1x depth:
                    // along an opaque silhouette the averaged color says "edge" where sample-0 depth may
                    // say "empty", so a transparent crossing an opaque edge can show a halo of up to 1px.
                    // A transparent-MSAA path that resolves edge AA would fix this.
                    m_pass.DeclareTransparent(
                        *v, *m_registry, m_graph, m_frameIndex, viewIndex, sceneColor, postDepth,
                        m_tonemap->HdrFormat(), unjitteredVP, prevViewProj, jitter, prevJitter,
                        cluster, shadow, ibl, probeRange.base, probeRange.count);
                    // The distortion AFTER the blended work, which it bends with everything
                    // behind it, and before bloom and the tone map, which then see the bent
                    // picture. Nothing is declared when the view has nothing that distorts.
                    if (m_distortion != nullptr)
                    {
                        const rendergraph::RGHandle offsets = m_pass.DeclareDistortion(
                            *v, *m_registry, m_graph, m_frameIndex, viewIndex, postDepth,
                            unjitteredVP, prevViewProj);
                        sceneColor = m_distortion->DeclareApply(
                            m_graph, sceneColor, offsets, postDepth, v->Width(), v->Height(),
                            v->ViewportX(), v->ViewportY(), v->ViewportWidth(),
                            v->ViewportHeight(), m_frameIndex, viewIndex);
                    }
                    // Bloom pyramid over the resolved scene, composited by the tonemap.
                    rendergraph::RGHandle bloomH{};
                    if (m_bloom != nullptr && post.bloomEnabled && post.bloomIntensity > 0.0f)
                    {
                        bloomH = m_bloom->DeclareBloom(m_graph, sceneColor, v->Width(), v->Height(),
                                                       post.bloomThreshold, post.bloomKnee,
                                                       post.bloomMaxLevels);
                    }
                    const f32 bloomStrength = bloomH.IsValid() ? post.bloomIntensity : 0.0f;
                    const rendergraph::RGHandle bloomTex =
                        bloomH.IsValid() ? bloomH : sceneColor; // valid binding even when off
                    // AO already applied pre-TAA; tonemap only needs the AO handle for the debug view.
                    const f32 aoStrength = 0.0f;
                    const rendergraph::RGHandle aoTex =
                        aoH.IsValid() ? aoH : sceneColor; // valid binding when off
                    // Map the tonemap's fullscreen uv to this view's sub-rect of the full-size HDR and bloom,
                    // so split-screen views resolve their own region (the forward renders into the sub-rect).
                    const f32 fullW = static_cast<f32>(v->Width()),
                              fullH = static_cast<f32>(v->Height());
                    const Float2 uvScale{static_cast<f32>(v->ViewportWidth()) / fullW,
                                         static_cast<f32>(v->ViewportHeight()) / fullH};
                    const Float2 uvOffset{static_cast<f32>(v->ViewportX()) / fullW,
                                          static_cast<f32>(v->ViewportY()) / fullH};
                    // FXAA (the fallback when TAA is off) runs after tonemap: tonemap writes an LDR intermediate,
                    // FXAA the final. Never stacked with TAA, which already resolves aliasing. With FXAA off or
                    // TAA on, tonemap writes the final.
                    const bool fxaa = m_fxaa != nullptr && post.fxaaEnabled && !post.taaEnabled;
                    const rendergraph::RGHandle tonemapOut =
                        fxaa ? m_graph.CreateTransient(u8"post.ldr",
                                                       IntermediateDesc(*v, encodedBlending))
                             : colorH;
                    // Auto-exposure: measure and adapt the pre-tonemap HDR into the view's 1x1,
                    // then hand the tonemap the adapted binding (a graph edge orders them).
                    TonemapAutoExposure autoExposure;
                    if (post.autoExposure && m_exposurePass != nullptr)
                    {
                        const ExposurePass::Result adapted = m_exposurePass->DeclareExposure(
                            m_graph, sceneColor, historySlot, m_frameIndex, uvScale, uvOffset,
                            m_deltaSeconds, post.autoExposureSpeed,
                            v->Scene() != nullptr ? v->Scene()->SceneSerial() : 0);
                        autoExposure.enabled = adapted.view.IsValid();
                        autoExposure.handle = adapted.handle;
                        autoExposure.view = adapted.view;
                        autoExposure.generation = adapted.generation;
                        autoExposure.key = post.autoExposureKey;
                        autoExposure.minExposure = post.autoExposureMin;
                        autoExposure.maxExposure = post.autoExposureMax;
                    }
                    TonemapGrading grading;
                    grading.view = post.gradingLut;
                    grading.uid = post.gradingLutUid;
                    grading.lutSize = post.gradingLutSize;
                    grading.intensity = post.gradingIntensity;
                    m_tonemap->DeclareTonemap(
                        m_graph, sceneColor, bloomTex, aoTex, tonemapOut,
                        /*clearColor*/ fxaa || clearColor, v->Settings().clear, v->TargetFormat(),
                        v->ViewportX(), v->ViewportY(), v->ViewportWidth(), v->ViewportHeight(),
                        m_frameIndex, viewIndex, post.exposure, bloomStrength, uvScale, uvOffset,
                        aoStrength, showAo, post.agxTonemap,
                        /*sceneYFlipped*/ !post.taaEnabled, autoExposure, grading, /*copyOnly*/ false,
                        ContentRotation::None, post.fade);
                    // World-space UI draws between tonemap and FXAA: authored colors survive
                    // (FXAA doesn't grade) and the quad silhouettes get antialiased. With
                    // FXAA off the pass lands directly on the final LDR (TAA never touches
                    // transparents either). World UI renders into the 1x LDR, so it depth-tests
                    // the resolved 1x depth (postDepth); the MSAA depth would mismatch the
                    // single-sample color target.
                    const rendergraph::RGHandle uiTarget = fxaa ? tonemapOut : colorH;
                    m_pass.DeclarePostTonemapUI(*v, *m_registry, m_graph, m_frameIndex, viewIndex,
                                                uiTarget, postDepth, v->TargetFormat(),
                                                unjitteredVP, prevViewProj,
                                                encodedBlending &&
                                                    m_graph.HasAlternateView(uiTarget));
                    if (fxaa)
                    {
                        const Float2 texel{1.0f / fullW, 1.0f / fullH};
                        m_fxaa->DeclareFxaa(m_graph, tonemapOut, colorH, clearColor,
                                            v->Settings().clear, v->TargetFormat(), v->ViewportX(),
                                            v->ViewportY(), v->ViewportWidth(), v->ViewportHeight(),
                                            m_frameIndex, viewIndex, texel, uvScale, uvOffset,
                                            post.fxaaSubpixel);
                    }
                }
                else
                {
                    // No tonemap: forward writes the LDR target directly. This path is the
                    // fallback for a tone map that failed to start, and it draws no distortion:
                    // the bend reads the image it would write, which here is the target itself.
                    m_pass.DeclarePass(*v, *m_registry, m_graph, m_frameIndex, viewIndex, colorH,
                                       depth, clearColor, v->TargetFormat(), normalT, velocityT,
                                       materialT, albedoT, prevViewProj, jitter, prevJitter, cluster,
                                       shadow,
                                       ibl, rhi::LoadOp::Load, rendergraph::RGSubresourceRange{},
                                       probePrefilteredH, probeActive, probeRange.base,
                                       probeRange.count);
                    declareSky(colorH, velocityT, v->TargetFormat());
                    m_pass.DeclareTransparent(*v, *m_registry, m_graph, m_frameIndex, viewIndex,
                                              colorH, depth, v->TargetFormat(), unjitteredVP,
                                              prevViewProj, jitter, prevJitter, cluster, shadow,
                                              ibl, probeRange.base, probeRange.count);
                    // No-tonemap path: world UI straight onto the LDR target.
                    m_pass.DeclarePostTonemapUI(*v, *m_registry, m_graph, m_frameIndex, viewIndex,
                                                colorH, depth, v->TargetFormat(), unjitteredVP,
                                                prevViewProj,
                                                encodedBlending && m_graph.HasAlternateView(colorH));
                }

                // Editor debug view: overwrite this view's sub-rect with the selected graph
                // texture (channel and range remap in the blit shader). Declared before overlays,
                // so gizmos and HUD stay on top of the visualization. The read is a real graph
                // dependency, so transient aliasing keeps the source alive to this pass.
                if (m_debugBlit != nullptr && v->Settings().debug.resource.IsEmpty() &&
                    v->Settings().debug.semantic != ViewDebugSemantic::Off &&
                    debugSemanticSrc.IsValid())
                {
                    // The forward shader already encoded the semantic term into the scene
                    // color; show it untouched (identity range, RGB).
                    ViewDebugView raw;
                    m_debugBlit->DeclareDebugBlit(
                        m_graph, debugSemanticSrc, colorH, v->TargetFormat(), v->ViewportX(),
                        v->ViewportY(), v->ViewportWidth(), v->ViewportHeight(), m_frameIndex,
                        viewIndex, static_cast<f32>(v->Width()), static_cast<f32>(v->Height()),
                        /*srcIsDepth*/ false, raw);
                }
                if (m_debugBlit != nullptr && !v->Settings().debug.resource.IsEmpty())
                {
                    const StringView wanted = v->Settings().debug.resource.AsView();
                    const auto findIn = [&](usize begin, usize end) -> i64
                    {
                        const Array<rendergraph::RenderGraphResource*>& all = m_graph.Resources();
                        for (usize r = begin; r < end && r < all.Size(); ++r)
                        {
                            const rendergraph::RenderGraphResource* res = all[r];
                            if (res != nullptr &&
                                res->resourceType == rendergraph::RGResourceType::Texture &&
                                res->lifetime == rendergraph::RGResourceLifetime::Transient &&
                                res->textureDesc.width > 0 && res->textureDesc.height > 0 &&
                                res->name == wanted)
                            {
                                return static_cast<i64>(r);
                            }
                        }
                        return -1;
                    };
                    i64 foundResource = findIn(viewResourceBase, m_graph.Resources().Size());
                    if (foundResource < 0)
                    {
                        foundResource = findIn(0, frameGlobalResourceEnd);
                    }
                    if (foundResource >= 0)
                    {
                        const rendergraph::RenderGraphResource* res =
                            m_graph.Resources()[static_cast<usize>(foundResource)];
                        // Multisampled sources can't Load through a Texture2D binding
                        // (WebGPU rule); the resolved twin is in the list instead.
                        if (res->textureDesc.sampleCount <= 1)
                        {
                            const rendergraph::RGHandle srcH = res->handle;
                            m_debugBlit->DeclareDebugBlit(
                                m_graph, srcH, colorH, v->TargetFormat(), v->ViewportX(),
                                v->ViewportY(), v->ViewportWidth(), v->ViewportHeight(),
                                m_frameIndex, viewIndex,
                                static_cast<f32>(res->textureDesc.width),
                                static_cast<f32>(res->textureDesc.height),
                                rhi::IsDepthFormat(res->textureDesc.format),
                                v->Settings().debug);
                        }
                    }
                }

                // Scene-tier overlays (game UI: HUD canvases, billboards): one shared Load-op pass on the
                // view's final LDR output, after post (never smeared by TAA or tonemapped over), before
                // debug draw so gizmos and diagnostic text stay on top. Sources match views by SceneKey
                // and draw with the view's real camera.
                if (m_sceneOverlays != nullptr && !m_sceneOverlays->IsEmpty() &&
                    v->Settings().sceneOverlays)
                {
                    // Stencil attachment for overlay UI (stencil-then-cover fills): a
                    // transient DS cleared to 0, in a device-probed format the sources
                    // check against their own pipelines before recording stencil draws.
                    if (!m_overlayStencilProbed)
                    {
                        m_overlayStencilFormat = PickStencilFormat(*m_device);
                        m_overlayStencilProbed = true;
                    }
                    // A camera that blends encoded has its overlays drawn through the target's
                    // UNORM twin, as its post tonemap pass is.
                    const bool encodedOverlay = encodedBlending && m_graph.HasAlternateView(colorH);
                    SceneOverlayView overlayView;
                    overlayView.sceneKey = v->SceneKey();
                    overlayView.viewProjection = unjitteredVP;
                    overlayView.cameraPosition = v->Camera().position;
                    overlayView.viewportX = v->ViewportX();
                    overlayView.viewportY = v->ViewportY();
                    overlayView.viewportWidth = v->ViewportWidth();
                    overlayView.viewportHeight = v->ViewportHeight();
                    overlayView.targetWidth = v->Width();
                    overlayView.targetHeight = v->Height();
                    overlayView.targetFormat =
                        encodedOverlay ? rhi::SrgbTwin(v->TargetFormat()) : v->TargetFormat();
                    overlayView.encodedTarget = encodedOverlay;
                    overlayView.depthStencilFormat = m_overlayStencilFormat;
                    overlayView.frameIndex = m_frameIndex;
                    rendergraph::RGHandle overlayDs = rendergraph::RGHandle::Invalid();
                    if (m_overlayStencilFormat != rhi::TextureFormat::Undefined)
                    {
                        overlayDs = m_graph.CreateTransient(
                            u8"scene.overlay.ds",
                            rendergraph::RGTextureDesc(m_overlayStencilFormat, v->Width(),
                                                       v->Height()));
                    }
                    const Array<ISceneOverlay*>* overlays = m_sceneOverlays;
                    // The step before the pass, on the frame's encoder: a source's offscreen layers
                    // (the GUI's filters and blurs) are drawn there, since passes do not nest.
                    const rendergraph::PassHandle prepare = m_graph.AddCopyPass(
                        u8"scene.overlay.prepare",
                        [overlays, overlayView](rendergraph::PassBuilder& b)
                        {
                            b.NeverCull();
                            b.SetCopyExecute(
                                [overlays, overlayView](rhi::CommandEncoder& encoder)
                                {
                                    for (ISceneOverlay* overlay : *overlays)
                                    {
                                        overlay->PrepareOverlay(encoder, overlayView);
                                    }
                                });
                        });
                    m_graph.AddRenderPass(
                        u8"scene.overlay",
                        [colorH, overlayDs, overlays, overlayView, prepare,
                         encodedOverlay](rendergraph::PassBuilder& b)
                        {
                            b.DependsOn(prepare);
                            b.SetColorTarget(0, colorH, rhi::LoadOp::Load, rhi::StoreOp::Store,
                                             rhi::ClearColor::Black(), {}, encodedOverlay);
                            if (overlayDs.IsValid())
                            {
                                // Depth unused; stencil cleared to 0 for stencil-then-cover.
                                b.SetDepthTarget(overlayDs, rhi::LoadOp::Clear,
                                                 rhi::StoreOp::DontCare, rhi::depth::ClearValue(), {},
                                                 rhi::LoadOp::Clear, rhi::StoreOp::DontCare, 0);
                            }
                            b.NeverCull();
                            b.SetExecute(
                                [overlays, overlayView](rhi::RenderPassEncoder& rp)
                                {
                                    for (ISceneOverlay* overlay : *overlays)
                                    {
                                        overlay->Render(rp, overlayView);
                                    }
                                });
                        });
                }

                // Debug draw (per view): the global list, this view's scene list and this view's own
                // list, projected by the unjittered VP into the final LDR (geometry depth-tested against
                // the scene depth; screen text on top). The scene list draws in every view of the
                // scene (physics and nav debug); the view list only here (editor chrome, which must not
                // show in a camera preview of the same scene).
                if (m_debugPass != nullptr)
                {
                    const debug::DebugDraw* sceneDbg =
                        static_cast<const debug::DebugDraw*>(v->DebugScene());
                    const debug::DebugDraw* viewDbg =
                        static_cast<const debug::DebugDraw*>(v->DebugViewList());
                    if (m_debugGlobal != nullptr || sceneDbg != nullptr || viewDbg != nullptr)
                    {
                        m_debugPass->DeclareGeometry(
                            m_graph, colorH, overlayDepth, unjitteredVP, m_debugGlobal, sceneDbg,
                            viewDbg, v->TargetFormat(), m_pass.DepthFormat(), v->ViewportX(),
                            v->ViewportY(), v->ViewportWidth(), v->ViewportHeight(), m_frameIndex,
                            viewIndex);
                        m_debugPass->DeclareScreen(m_graph, colorH, unjitteredVP, m_debugGlobal,
                                                   sceneDbg, viewDbg, v->TargetFormat(),
                                                   v->ViewportX(), v->ViewportY(),
                                                   v->ViewportWidth(), v->ViewportHeight(),
                                                   m_frameIndex, viewIndex);
                    }
                }

                // A scaled view's finished image (its shown part, for a crop) scaled, filtered, into
                // its rectangle of the real target: the tone map's fullscreen pass as a plain copy.
                // The first view to the target clears it, black, which is the bars a letterbox
                // leaves.
                if (scaled)
                {
                    const SceneSize& shown = v->Settings().scene;
                    m_tonemap->DeclareTonemap(m_graph, colorH, colorH, colorH, targetH, clearTarget,
                                              rhi::ClearColor::Black(), v->TargetFormat(),
                                              v->OutputViewportX(), v->OutputViewportY(),
                                              v->OutputViewportWidth(), v->OutputViewportHeight(),
                                              m_frameIndex, viewIndex, 1.0f, 0.0f,
                                              Float2{shown.sourceWidth, shown.sourceHeight},
                                              Float2{shown.sourceX, shown.sourceY}, 0.0f, false, false,
                                              false, {}, {}, /*copyOnly*/ true, shown.rotation);
                }
            }

            // View-independent screen HUD: drawn once per distinct target at that target's full extent
            // (not per viewport), so a whole-window overlay isn't duplicated across split-screen views.
            // Declared after every view's passes so it composites on top. Screen-space only (identity VP;
            // 3D calls need a camera and are ignored here). Each target gets its own buffer slot.
            if (m_debugPass != nullptr && m_debugScreen != nullptr)
            {
                u32 overlayIndex = static_cast<u32>(m_views.ActiveCount());
                for (const TargetImport& ti : imported)
                {
                    m_debugPass->DeclareScreen(m_graph, ti.handle, Float4x4::Identity(),
                                               m_debugScreen, nullptr, nullptr, ti.fmt, 0, 0,
                                               ti.w, ti.h,
                                               m_frameIndex, overlayIndex);
                    ++overlayIndex;
                }
            }
        } // end Compose.Declare
        if (m_decalPass != nullptr)
        {
            m_decalPass->EndFrame();
        } // unmap the decal ring before execute
        {
            PROFILE_SCOPE(
                "Compose.Execute"); // graph compile (barriers, transients) and record all passes
            (void)m_graph.Execute(m_encoder);
            // Age out the transient texture pool. Execute() only returns transients to the pool; EndFrame()
            // is the sole caller of TransientTexturePool::EndFrame(), which destroys entries unused for
            // maxUnusedFrames. Without it the pool would keep every size ever seen alive, which is invisible
            // in steady state (one size recurs) but leaks device memory without bound as viewports resize.
            m_graph.EndFrame();
        }

        for (Renderer* r : m_registry->Unique())
        {
            r->FinishFrame();
        }
        m_prevViewProj = m_curViewProj; // this frame's view-projs become next frame's "previous"
        m_prevSkyViewProj = m_curSkyViewProj;
        m_prevJitter = m_curJitter;     // ...and jitters (for the motion-vector unjitter)
        if (m_anyViewTaa)
        {
            m_jitterIndex = (m_jitterIndex + 1u) % 8u;
        } // Halton phase advances per frame (any view used TAA)
        m_anyViewTaa = false; // reset for next frame (accumulated again during the view loop)
        m_encoder = nullptr;
    }

    void RenderFrame::CollectDebugResources(Array<DebugResourceInfo>& out) const
    {
        out.Clear();
        for (const rendergraph::RenderGraphResource* res : m_graph.Resources())
        {
            if (res == nullptr || res->resourceType != rendergraph::RGResourceType::Texture ||
                res->lifetime != rendergraph::RGResourceLifetime::Transient ||
                res->textureDesc.width == 0 || res->textureDesc.height == 0)
            {
                // Transients only: the view's imported color target is the blit's own
                // write target (reading it deadlocks the layout tracking), and
                // persistent registrations carry no desc,
                // so there are no dimensions to sample by. Both list as 0x0 otherwise.
                continue;
            }
            // Names repeat per view (every view declares its own "forward.depth"); the picker
            // wants the set of names, so dedupe; the blit resolves per view at declare time.
            bool seen = false;
            for (const DebugResourceInfo& row : out)
            {
                if (row.name == res->name)
                {
                    seen = true;
                    break;
                }
            }
            if (seen)
            {
                continue;
            }
            DebugResourceInfo row;
            row.name = res->name;
            row.width = res->textureDesc.width;
            row.height = res->textureDesc.height;
            row.samples = static_cast<u8>(res->textureDesc.sampleCount);
            row.isDepth = rhi::IsDepthFormat(res->textureDesc.format);
            out.PushBack(row);
        }
    }
}
