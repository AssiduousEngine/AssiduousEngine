// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Render - the `:sprite_renderer` partition.
///
/// A Renderer that draws textured billboard quads (sprites). A 6-vertex quad is generated in the
/// vertex shader from SV_VertexID and hardware-instanced, with per-sprite data (position, size, uv
/// rect, tint, orientation) fed as instance-stepped vertex attributes. Sprites register for the
/// Transparent category and interleave with transparent meshes by depth (per-item renderer
/// dispatch), sharing the blended forward pass: alpha or additive blend, depth-test LessEqual against
/// the scene depth, no depth write, cull none. A sprite whose blend is a distortion registers for
/// the Distortion category instead and draws, with its own shaders, how far to move the picture
/// behind it into the view's offset image.
///
/// Batching: within a resolved run, consecutive sprites sharing (texture, blend mode) fuse into one
/// instanced draw. Non-indexed geometry isn't expressible through ResolvedDraw/EmitDraw (it always
/// DrawIndexed), so a static 6-index buffer [0..5] drives the SV_VertexID quad.

module;
#include "Core/Prelude.h"

module foundation.render;

import foundation.core;
import foundation.rhi;
import foundation.shaders;
import foundation.shaders.system;
import :data;
import :pipeline;
import :resources;
import :bind_group_cache;

using namespace foundation::core;
namespace shaders = foundation::shaders;
namespace rhi = foundation::rhi;

namespace foundation::render
{
    Status SpriteRenderer::Initialize()
    {
        // set 0: view UBO (dynamic offset, VS). set 1: sprite texture and sampler (FS).
        rhi::BindGroupLayoutEntry viewEntry =
            rhi::BindGroupLayoutEntry::UniformBuffer(0, rhi::ShaderStage::Vertex);
        viewEntry.hasDynamicOffset = true;
        rhi::BindGroupLayoutDesc vld{};
        vld.entries = Span<const rhi::BindGroupLayoutEntry>{&viewEntry, 1};
        if (!m_device->CreateBindGroupLayout(vld, m_viewLayout).IsOk())
        {
            return Status{ErrorCode::Unknown};
        }

        rhi::BindGroupLayoutEntry texEntries[] = {
            rhi::BindGroupLayoutEntry::SampledTexture(0, rhi::ShaderStage::Fragment),
            rhi::BindGroupLayoutEntry::Sampler(0, rhi::ShaderStage::Fragment),
        };
        rhi::BindGroupLayoutDesc tld{};
        tld.entries = Span<const rhi::BindGroupLayoutEntry>{texEntries, 2};
        if (!m_device->CreateBindGroupLayout(tld, m_texLayout).IsOk())
        {
            return Status{ErrorCode::Unknown};
        }

        rhi::BindGroupLayoutHandle layouts[] = {m_viewLayout, m_texLayout};
        rhi::PipelineLayoutDesc pld{};
        pld.bindGroupLayouts = Span<rhi::BindGroupLayoutHandle const>{layouts, 2};
        if (!m_device->CreatePipelineLayout(pld, m_pipelineLayout).IsOk())
        {
            return Status{ErrorCode::Unknown};
        }

        rhi::SamplerDesc sd{};
        sd.minFilter = rhi::FilterMode::Linear;
        sd.magFilter = rhi::FilterMode::Linear;
        sd.addressU = rhi::AddressMode::ClampToEdge;
        sd.addressV = rhi::AddressMode::ClampToEdge;
        sd.addressW = rhi::AddressMode::ClampToEdge;
        if (!m_device->CreateSampler(sd, m_sampler).IsOk())
        {
            return Status{ErrorCode::Unknown};
        }

        // Static 6-index buffer [0..5] so the SV_VertexID quad renders through DrawIndexed.
        const u16 indices[6] = {0, 1, 2, 3, 4, 5};
        rhi::BufferDesc ibd{};
        ibd.size = sizeof(indices);
        ibd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        ibd.memory = rhi::MemoryLocation::CpuToGpu;
        ibd.label = u8"sprite.indices";
        if (!m_device->CreateBuffer(ibd, m_indexBuffer).IsOk())
        {
            return Status{ErrorCode::Unknown};
        }
        if (void* p = m_device->Map(m_indexBuffer))
        {
            MemCopy(p, indices, sizeof(indices));
            m_device->Unmap(m_indexBuffer);
        }

        return CreateWhiteTexture() ? Status{} : Status{ErrorCode::Unknown};
    }

    bool SpriteRenderer::CreateWhiteTexture()
    {
        rhi::TextureDesc td{};
        td.format = rhi::TextureFormat::RGBA8Unorm;
        td.width = 1;
        td.height = 1;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        td.label = u8"sprite.white";
        if (!m_device->CreateTexture(td, m_whiteTexture).IsOk())
        {
            return false;
        }
        rhi::Queue* queue = m_device->GetQueue(rhi::QueueType::Graphics);
        rhi::TransferBatch* batch = nullptr;
        if (queue == nullptr || !queue->CreateTransferBatch(batch).IsOk() || batch == nullptr)
        {
            return false;
        }
        const u8 pixel[4] = {255, 255, 255, 255};
        rhi::TextureDataLayout layout{};
        layout.bytesPerRow = 4;
        layout.rowsPerImage = 1;
        batch->WriteTexture(m_whiteTexture, Span<const u8>{pixel, sizeof(pixel)}, layout, rhi::Extent3D{1, 1, 1});
        const bool submitted = batch->Submit().IsOk();
        queue->DestroyTransferBatch(batch);
        rhi::TextureViewDesc vd{};
        vd.format = rhi::TextureFormat::RGBA8Unorm;
        return submitted && m_device->CreateTextureView(m_whiteTexture, vd, m_whiteView).IsOk();
    }

    Span<const RenderCategory> SpriteRenderer::SupportedCategories() const
    {
        static const RenderCategory cats[] = {RenderCategories::Transparent, RenderCategories::Distortion};
        return Span<const RenderCategory>{cats, 2};
    }

    void SpriteRenderer::PrepareFrame(u32 maxDraws, u32 frameIndex)
    {
        // One draw pass (blended forward), so the instance ring only needs `maxDraws` (no cascade or prepass
        // re-emit factor). The view ring holds a slot per view (ViewUniformRing).
        m_instanceRing.Reserve(maxDraws == 0 ? 1u : maxDraws);
        m_instanceRing.BeginFrame(frameIndex);
        (void)m_viewRing.BeginFrame(frameIndex);
    }

    void SpriteRenderer::Resolve(const RenderRecordContext& ctx, Span<const DrawItem> items,
                                 Array<ResolvedDraw>& out)
    {
        if (items.IsEmpty())
        {
            return;
        }
        m_depthFormat = ctx.depthFormat; // match the blended pass's depth attachment (for the PSO)
        rhi::BindGroupHandle viewBg = EnsureViewBindGroup();
        if (!viewBg.IsValid())
        {
            return;
        }

        // This view's ViewProj and View in the view ring (dynamic-offset uniform), once a frame per
        // view however many runs it resolves.
        const GpuSpriteView ubo{ctx.viewProj, ctx.viewMatrix};
        u32 viewOffset = 0;
        if (!m_viewRing.SlotFor(&ubo, sizeof(ubo), viewOffset))
        {
            return;
        }

        // Fuse consecutive sprites sharing (texture, blend) into one instanced draw. A distorting
        // sprite draws into the view's offset image and nothing else, so it never shares a run
        // with a coloured one.
        usize i = 0;
        while (i < items.Size())
        {
            const auto* head = static_cast<const SpriteRenderData*>(items[i].data);
            usize j = i + 1;
            while (j < items.Size())
            {
                const auto* nd = static_cast<const SpriteRenderData*>(items[j].data);
                if (nd->texture != head->texture || nd->sampler != head->sampler || nd->additive != head->additive ||
                    nd->category != head->category)
                {
                    break;
                }
                ++j;
            }
            const u32 count = static_cast<u32>(j - i);
            const DynamicUniformRing::Range ir = m_instanceRing.AllocateRange(count);
            if (ir.ok)
            {
                auto* inst = static_cast<SpriteInstance*>(ir.ptr);
                for (usize k = i; k < j; ++k)
                {
                    const auto* s = static_cast<const SpriteRenderData*>(items[k].data);
                    SpriteInstance& si = inst[k - i];
                    si.position = s->worldCenter;
                    si.width = s->size.x;
                    si.height = s->size.y;
                    si.orientation = static_cast<f32>(s->orientation);
                    si.offset = s->offset;
                    si.tint = Float4{s->tint.r, s->tint.g, s->tint.b, s->tint.a};
                    si.uvRect = s->uvRect;
                    si.axisRight = s->axisRight;
                    si._pad2 = 0.0f;
                    si.axisUp = s->axisUp;
                    si._pad3 = 0.0f;
                    si.uvRotated = s->uvRotated ? 1.0f : 0.0f;
                    si.roll = s->roll;
                    si._pad5 = 0.0f;
                    si._pad6 = 0.0f;
                    si.distortionShape = static_cast<f32>(s->distortion.shape);
                    si.distortionStrength = s->distortion.strength;
                    si.distortionScroll = s->distortion.SlidAt(ctx.timeSeconds);
                    si.distortionRadius = s->distortion.radius;
                    si.distortionWidth = s->distortion.width;
                    si._pad7 = 0.0f;
                    si._pad8 = 0.0f;
                }
                const bool distorts = head->category == RenderCategories::Distortion;
                rhi::RenderPipelineHandle pso = EnsurePipeline(ctx.colorFormat, head->additive, distorts,
                                                                ctx.encodedTarget && !distorts);
                const rhi::TextureViewHandle texture = head->texture.IsValid() ? head->texture : m_whiteView;
                rhi::BindGroupHandle texBg = EnsureTextureBindGroup(texture, head->sampler);
                if (pso.IsValid() && texBg.IsValid())
                {
                    ResolvedDraw d{};
                    d.pso = pso;
                    d.viewSet = viewBg;
                    d.viewDynamic = true;
                    d.viewOffset = viewOffset;
                    d.drawSet = texBg; // set 1: sprite texture (see shader register space1)
                    d.vertexBuffer0 = m_instanceRing.Buffer();
                    d.vertexOffset0 = ir.byteOffset;
                    d.indexBuffer = m_indexBuffer;
                    d.indexFormat = rhi::IndexFormat::UInt16;
                    d.indexCount = 6;
                    d.instanceCount = count;
                    out.PushBack(d);
                }
            }
            i = j;
        }
    }

    void SpriteRenderer::FinishFrame()
    {
        m_instanceRing.EndFrame();
        m_viewRing.EndFrame();
    }

    rhi::BindGroupHandle SpriteRenderer::EnsureViewBindGroup()
    {
        const u32 gen = m_viewRing.Generation();
        if (m_viewBg.IsValid() && m_viewBgGen == gen)
        {
            return m_viewBg;
        }
        if (m_viewBg.IsValid())
        {
            m_device->DestroyBindGroup(m_viewBg); // kept by the device while a frame in flight uses it
            m_viewBg = {};
        }
        if (!m_viewRing.Buffer().IsValid())
        {
            return {};
        }
        rhi::BindGroupEntry e =
            rhi::BindGroupEntry::BufferEntry(m_viewRing.Buffer(), 0, kViewSlotSize);
        rhi::BindGroupDesc bgd{};
        bgd.layout = m_viewLayout;
        bgd.entries = Span<const rhi::BindGroupEntry>{&e, 1};
        if (!m_device->CreateBindGroup(bgd, m_viewBg).IsOk())
        {
            m_viewBg = {};
            return {};
        }
        m_viewBgGen = gen;
        return m_viewBg;
    }

    rhi::BindGroupHandle SpriteRenderer::EnsureTextureBindGroup(rhi::TextureViewHandle tex, rhi::SamplerHandle sampler)
    {
        if (!tex.IsValid())
        {
            return {};
        }
        const TextureKey key{tex, sampler};
        if (rhi::BindGroupHandle* found = m_texBindGroups.Find(key))
        {
            return *found;
        }
        rhi::BindGroupEntry ent[] = {
            rhi::BindGroupEntry::TextureEntry(tex),
            rhi::BindGroupEntry::SamplerEntry(sampler.IsValid() ? sampler : m_sampler),
        };
        rhi::BindGroupDesc bgd{};
        bgd.layout = m_texLayout;
        bgd.entries = Span<const rhi::BindGroupEntry>{ent, 2};
        rhi::BindGroupHandle bg{};
        if (!m_device->CreateBindGroup(bgd, bg).IsOk())
        {
            return {};
        }
        DropGroupsOfDestroyedViews(*m_device, m_texBindGroups, [](const TextureKey& k) { return k.view; });
        m_texBindGroups.InsertOrAssign(key, bg);
        return bg;
    }

    rhi::RenderPipelineHandle SpriteRenderer::EnsurePipeline(rhi::TextureFormat colorFormat,
                                                        bool additive, bool distorts, bool encoded)
    {
        // A distorting sprite has its own pixel shader, which writes an offset rather than a
        // colour, and its own vertex stage, which hands that shader what it needs.
        const StringView shaderName = distorts ? StringView(u8"sprite_distortion") : StringView(u8"sprite");
        const u64 shaderVersion = m_shaders->Version(shaderName); // hot reload rebuilds
        Pipelines* entry = nullptr;
        for (Pipelines& candidate : m_pipelines)
        {
            if (candidate.format == colorFormat && candidate.additive == additive &&
                candidate.distorts == distorts && candidate.encoded == encoded)
            {
                entry = &candidate;
                break;
            }
        }
        if (entry == nullptr)
        {
            Pipelines fresh;
            fresh.format = colorFormat;
            fresh.additive = additive;
            fresh.distorts = distorts;
            fresh.encoded = encoded;
            m_pipelines.PushBack(fresh);
            entry = &m_pipelines[m_pipelines.Size() - 1];
        }
        Pipelines& p = *entry;
        if (p.pso.IsValid() && p.shaderVersion == shaderVersion)
        {
            return p.pso;
        }
        if (p.pso.IsValid())
        {
            m_device->DestroyRenderPipeline(p.pso);
            p.pso = {};
        }

        rhi::ShaderModuleHandle vs = m_shaders->GetVariant(shaderName, shaders::ShaderStage::Vertex,
                                                      shaders::ShaderFlags::None);
        rhi::ShaderModuleHandle ps = m_shaders->GetVariant(
            shaderName, shaders::ShaderStage::Fragment,
            encoded ? shaders::ShaderFlags::EncodedOutput : shaders::ShaderFlags::None);
        if (!vs.IsValid() || !ps.IsValid())
        {
            return {};
        }

        // Nine float4s, each carrying SpriteInstance's named fields at its offset asserts.
        const rhi::VertexAttribute attrs[] = {
            {rhi::VertexFormat::Float32x4, 0, 0},  {rhi::VertexFormat::Float32x4, 16, 1},
            {rhi::VertexFormat::Float32x4, 32, 2}, {rhi::VertexFormat::Float32x4, 48, 3},
            {rhi::VertexFormat::Float32x4, 64, 4}, {rhi::VertexFormat::Float32x4, 80, 5},
            {rhi::VertexFormat::Float32x4, 96, 6}, {rhi::VertexFormat::Float32x4, 112, 7},
            {rhi::VertexFormat::Float32x4, 128, 8},
        };
        rhi::VertexBufferLayout vbl{};
        vbl.stride = sizeof(SpriteInstance);
        vbl.stepMode = rhi::VertexStepMode::Instance;
        vbl.attributes = Span<const rhi::VertexAttribute>{attrs, 9};

        rhi::ColorTargetState target{};
        target.format = colorFormat;
        // Additive sprites use alpha-weighted additive (dst + src.rgb*src.a), not the plain {One,One}
        // accumulate preset, so a texture's transparent (alpha 0) texels add nothing instead of dumping
        // their (often white) RGB into the scene. Only the opaque texels glow.
        const rhi::BlendState addBlend{
            {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::One, rhi::BlendOperation::Add},
            {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOperation::Add}};
        // Distortion offsets ADD, so overlapping distortions sum in any order; the alpha keeps the
        // nearest one's depth.
        target.blend = distorts   ? rhi::BlendState::AdditiveMaxAlpha()
                       : additive ? addBlend
                                  : rhi::BlendState::AlphaBlend();

        rhi::FragmentState frag{};
        frag.shader = rhi::StageOf(ps, rhi::ShaderStage::Fragment);
        frag.targets = Span<const rhi::ColorTargetState>{&target, 1};

        rhi::DepthStencilState ds{};
        ds.format = m_depthFormat;
        ds.depthTestEnabled = true;
        ds.depthWriteEnabled = false;
        ds.depthCompare = rhi::depth::NearerOrEqual();

        rhi::RenderPipelineDesc pd{};
        pd.layout = m_pipelineLayout;
        pd.vertex.shader = rhi::StageOf(vs, rhi::ShaderStage::Vertex);
        pd.vertex.buffers = Span<const rhi::VertexBufferLayout>{&vbl, 1};
        pd.fragment = frag;
        pd.depthStencil = ds;
        pd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        pd.primitive.cullMode = rhi::CullMode::None;
        pd.label = distorts ? u8"sprite.distortion" : additive ? u8"sprite.additive" : u8"sprite.alpha";
        rhi::RenderPipelineHandle pso{};
        if (!m_device->CreateRenderPipeline(pd, pso).IsOk())
        {
            return {};
        }
        p.pso = pso;
        p.shaderVersion = shaderVersion;
        return pso;
    }

    void SpriteRenderer::Shutdown()
    {
        for (auto& kv : m_texBindGroups)
        {
            if (kv.value.IsValid())
            {
                m_device->DestroyBindGroup(kv.value);
            }
        }
        m_texBindGroups.Clear();
        if (m_viewBg.IsValid())
        {
            m_device->DestroyBindGroup(m_viewBg);
            m_viewBg = {};
        }
        for (Pipelines& p : m_pipelines)
        {
            if (p.pso.IsValid())
            {
                m_device->DestroyRenderPipeline(p.pso);
                p.pso = {};
            }
        }
        m_pipelines.Clear();
        if (m_indexBuffer.IsValid())
        {
            m_device->DestroyBuffer(m_indexBuffer);
            m_indexBuffer = {};
        }
        if (m_sampler.IsValid())
        {
            m_device->DestroySampler(m_sampler);
            m_sampler = {};
        }
        if (m_whiteView.IsValid())
        {
            m_device->DestroyTextureView(m_whiteView);
            m_whiteView = {};
        }
        if (m_whiteTexture.IsValid())
        {
            m_device->DestroyTexture(m_whiteTexture);
            m_whiteTexture = {};
        }
        if (m_pipelineLayout.IsValid())
        {
            m_device->DestroyPipelineLayout(m_pipelineLayout);
            m_pipelineLayout = {};
        }
        if (m_texLayout.IsValid())
        {
            m_device->DestroyBindGroupLayout(m_texLayout);
            m_texLayout = {};
        }
        if (m_viewLayout.IsValid())
        {
            m_device->DestroyBindGroupLayout(m_viewLayout);
            m_viewLayout = {};
        }
    }
}
