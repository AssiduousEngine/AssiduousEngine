// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Render - the `:distortion` partition.
///
/// Bends the lit image by the view's distortion offsets: one full screen pass, declared only when
/// the view has something that distorts (ForwardPass::DeclareDistortion answers the offsets, or an
/// invalid handle). After the blended pass and before bloom and the tone map, so the bent picture
/// holds the blended work and is still in high range for the passes after it.

module;
#include "Core/Prelude.h"

export module foundation.render:distortion;

import foundation.core;
import foundation.rhi;
import foundation.rendergraph;
import foundation.shaders;
import foundation.shaders.system;
import :bind_group_cache; // ViewSlots, BindGroupInputs

using namespace foundation::core;
namespace rendergraph = foundation::rendergraph;
namespace shaders = foundation::shaders;
namespace rhi = foundation::rhi;

export namespace foundation::render
{
    // The apply's push block (DistortionApplyPush, distortion_apply.ps.hlsl): the view's rectangle
    // of the images, in texture coordinates, which a bent sample is kept inside so a split screen
    // view never reads its neighbour's picture. Integration.ShaderBlocks checks it against the
    // compiled shader, member by member.
    struct GpuDistortionApplyPush
    {
        Float2 viewportMin{0.0f, 0.0f};
        Float2 viewportMax{1.0f, 1.0f};
    };
    static_assert(sizeof(GpuDistortionApplyPush) == 16, "push DistortionApplyPush layout drift");

    class DistortionPass
    {
    public:
        // Matches the scene's own.
        static constexpr rhi::TextureFormat kHdrFormat = rhi::TextureFormat::RGBA16Float;

        DistortionPass(rhi::Device& device, shaders::ShaderSystem& shaders, u32 framesInFlight) noexcept
            : m_device(&device), m_shaders(&shaders)
        {
            m_slots.SetFramesInFlight(framesInFlight < 1 ? 1 : framesInFlight);
        }
        ~DistortionPass() { Shutdown(); }
        DistortionPass(const DistortionPass&) = delete;
        DistortionPass& operator=(const DistortionPass&) = delete;

        Status Initialize()
        {
            // The scene sampled linearly, so a fraction of a pixel of offset moves the picture
            // smoothly; the offsets and the depth sampled by point, and declared unfilterable, as
            // one backend requires for a depth.
            rhi::BindGroupLayoutEntry entries[] = {
                rhi::BindGroupLayoutEntry::SampledTexture(0, rhi::ShaderStage::Fragment),
                rhi::BindGroupLayoutEntry::SampledTexture(1, rhi::ShaderStage::Fragment),
                rhi::BindGroupLayoutEntry::SampledTexture(2, rhi::ShaderStage::Fragment),
                rhi::BindGroupLayoutEntry::Sampler(0, rhi::ShaderStage::Fragment),
                rhi::BindGroupLayoutEntry::Sampler(1, rhi::ShaderStage::Fragment),
            };
            entries[1].textureSampleType = rhi::TextureSampleType::UnfilterableFloat;
            entries[2].textureSampleType = rhi::TextureSampleType::UnfilterableFloat;
            entries[4].samplerNonFiltering = true;
            rhi::BindGroupLayoutDesc ld{};
            ld.entries = Span<const rhi::BindGroupLayoutEntry>{entries, 5};
            if (!m_device->CreateBindGroupLayout(ld, m_layout).IsOk())
            {
                return Status{ErrorCode::Unknown};
            }

            rhi::BindGroupLayoutHandle layouts[] = {m_layout};
            rhi::PushConstantRange pc{};
            pc.stages = rhi::ShaderStage::Fragment;
            pc.offset = 0;
            pc.size = sizeof(GpuDistortionApplyPush);
            rhi::PipelineLayoutDesc pld{};
            pld.bindGroupLayouts = Span<rhi::BindGroupLayoutHandle const>{layouts, 1};
            pld.pushConstantRanges = Span<const rhi::PushConstantRange>{&pc, 1};
            if (!m_device->CreatePipelineLayout(pld, m_pipelineLayout).IsOk())
            {
                return Status{ErrorCode::Unknown};
            }

            rhi::SamplerDesc linear{};
            linear.minFilter = rhi::FilterMode::Linear;
            linear.magFilter = rhi::FilterMode::Linear;
            linear.mipmapFilter = rhi::MipmapFilterMode::Nearest;
            linear.addressU = rhi::AddressMode::ClampToEdge;
            linear.addressV = rhi::AddressMode::ClampToEdge;
            linear.addressW = rhi::AddressMode::ClampToEdge;
            linear.label = u8"distortion.linear";
            if (!m_device->CreateSampler(linear, m_linearSampler).IsOk())
            {
                return Status{ErrorCode::Unknown};
            }

            // Nearest THROUGHOUT, the mip filter included: a linear mip filter counts as
            // filtering, which an unfilterable binding refuses.
            rhi::SamplerDesc point = linear;
            point.minFilter = rhi::FilterMode::Nearest;
            point.magFilter = rhi::FilterMode::Nearest;
            point.label = u8"distortion.point";
            if (!m_device->CreateSampler(point, m_pointSampler).IsOk())
            {
                return Status{ErrorCode::Unknown};
            }
            return Status{};
        }

        // Bends `scene` by `offsets` into a fresh image of its size, which it answers; `scene`
        // itself when `offsets` is invalid. `depth` is the single sampled scene depth the offsets
        // were drawn against. The viewport is the view's rectangle of the width x height images.
        rendergraph::RGHandle DeclareApply(rendergraph::RenderGraph& graph, rendergraph::RGHandle scene,
                                           rendergraph::RGHandle offsets, rendergraph::RGHandle depth,
                                           u32 width, u32 height, i32 vpX, i32 vpY, u32 vpW, u32 vpH,
                                           u32 frameIndex, u32 viewIndex)
        {
            if (width == 0 || height == 0 || !offsets.IsValid())
            {
                return scene;
            }
            const rhi::RenderPipelineHandle pipeline = EnsurePipeline();
            if (!pipeline.IsValid())
            {
                return scene;
            }

            const rendergraph::RGHandle bent = graph.CreateTransient(
                u8"distortion.applied", rendergraph::RGTextureDesc(kHdrFormat, width, height));

            // Half a texel inside the view's rectangle, so a linear sample at its edge does not
            // blend in a neighbour's.
            const Float2 texel{1.0f / static_cast<f32>(width), 1.0f / static_cast<f32>(height)};
            GpuDistortionApplyPush push{};
            push.viewportMin = Float2{(static_cast<f32>(vpX) + 0.5f) * texel.x,
                                      (static_cast<f32>(vpY) + 0.5f) * texel.y};
            push.viewportMax = Float2{(static_cast<f32>(vpX) + static_cast<f32>(vpW) - 0.5f) * texel.x,
                                      (static_cast<f32>(vpY) + static_cast<f32>(vpH) - 0.5f) * texel.y};

            graph.AddRenderPass(
                u8"distortion.apply",
                [this, &graph, scene, offsets, depth, bent, width, height, pipeline, frameIndex,
                 viewIndex, push](rendergraph::PassBuilder& b)
                {
                    b.SetColorTarget(0, bent, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                     rhi::ClearColor{0.0f, 0.0f, 0.0f, 0.0f});
                    b.ReadTexture(scene);
                    b.ReadTexture(offsets);
                    b.ReadTexture(depth);
                    b.SetViewport(0, 0, width, height);
                    b.NeverCull();
                    b.SetExecute(
                        [this, &graph, scene, offsets, depth, pipeline, frameIndex, viewIndex,
                         push](rhi::RenderPassEncoder& rp)
                        {
                            BindGroupInputs<3> inputs;
                            inputs.Set(0, graph.GetTextureView(scene), graph.GetTextureGeneration(scene));
                            inputs.Set(1, graph.GetTextureView(offsets),
                                       graph.GetTextureGeneration(offsets));
                            inputs.Set(2, graph.GetTextureView(depth), graph.GetTextureGeneration(depth));
                            const rhi::BindGroupHandle group = EnsureBindGroup(viewIndex, frameIndex, inputs);
                            if (!group.IsValid())
                            {
                                return;
                            }
                            rp.SetPipeline(pipeline);
                            rp.SetBindGroup(0, group, Span<const u32>{});
                            rp.SetPushConstants(rhi::ShaderStage::Fragment, 0, sizeof(push), &push);
                            rp.Draw(3, 1, 0, 0);
                        });
                });
            return bent;
        }

    private:
        rhi::RenderPipelineHandle EnsurePipeline()
        {
            const u64 shaderVersion = m_shaders->Version(u8"distortion_apply"); // hot reload rebuilds
            if (m_pipeline.IsValid() && m_pipelineShaderVersion == shaderVersion)
            {
                return m_pipeline;
            }
            rhi::ShaderModuleHandle vs = m_shaders->GetVariant(
                u8"distortion_apply", shaders::ShaderStage::Vertex, shaders::ShaderFlags::None);
            rhi::ShaderModuleHandle ps = m_shaders->GetVariant(
                u8"distortion_apply", shaders::ShaderStage::Fragment, shaders::ShaderFlags::None);
            if (!vs.IsValid() || !ps.IsValid())
            {
                return {};
            }
            if (m_pipeline.IsValid())
            {
                m_device->DestroyRenderPipeline(m_pipeline);
                m_pipeline = {};
            }
            rhi::ColorTargetState color{};
            color.format = kHdrFormat;
            rhi::FragmentState frag{};
            frag.shader = rhi::StageOf(ps, rhi::ShaderStage::Fragment);
            frag.targets = Span<const rhi::ColorTargetState>{&color, 1};
            rhi::RenderPipelineDesc pd{};
            pd.layout = m_pipelineLayout;
            pd.vertex.shader = rhi::StageOf(vs, rhi::ShaderStage::Vertex);
            pd.fragment = frag;
            pd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            pd.primitive.cullMode = rhi::CullMode::None;
            pd.label = u8"distortion_apply";
            if (!m_device->CreateRenderPipeline(pd, m_pipeline).IsOk())
            {
                m_pipeline = {};
                return {};
            }
            m_pipelineShaderVersion = shaderVersion;
            return m_pipeline;
        }

        rhi::BindGroupHandle EnsureBindGroup(u32 viewIndex, u32 frameIndex, const BindGroupInputs<3>& inputs)
        {
            if (!inputs.Complete())
            {
                return {};
            }
            Slot& slot = m_slots.At(viewIndex, frameIndex);
            if (slot.group.IsValid() && slot.inputs == inputs)
            {
                return slot.group;
            }
            if (slot.group.IsValid())
            {
                m_device->DestroyBindGroup(slot.group);
                slot.group = {};
            }
            rhi::BindGroupEntry entries[] = {
                rhi::BindGroupEntry::TextureEntry(inputs.views[0]),
                rhi::BindGroupEntry::TextureEntry(inputs.views[1]),
                rhi::BindGroupEntry::TextureEntry(inputs.views[2]),
                rhi::BindGroupEntry::SamplerEntry(m_linearSampler),
                rhi::BindGroupEntry::SamplerEntry(m_pointSampler),
            };
            rhi::BindGroupDesc bgd{};
            bgd.layout = m_layout;
            bgd.entries = Span<const rhi::BindGroupEntry>{entries, 5};
            if (!m_device->CreateBindGroup(bgd, slot.group).IsOk())
            {
                slot.group = {};
                return {};
            }
            slot.inputs = inputs;
            return slot.group;
        }

        void Shutdown()
        {
            for (Slot& slot : m_slots.All())
            {
                if (slot.group.IsValid())
                {
                    m_device->DestroyBindGroup(slot.group);
                    slot.group = {};
                }
            }
            if (m_pipeline.IsValid())
            {
                m_device->DestroyRenderPipeline(m_pipeline);
                m_pipeline = {};
            }
            if (m_pipelineLayout.IsValid())
            {
                m_device->DestroyPipelineLayout(m_pipelineLayout);
                m_pipelineLayout = {};
            }
            if (m_linearSampler.IsValid())
            {
                m_device->DestroySampler(m_linearSampler);
                m_linearSampler = {};
            }
            if (m_pointSampler.IsValid())
            {
                m_device->DestroySampler(m_pointSampler);
                m_pointSampler = {};
            }
            if (m_layout.IsValid())
            {
                m_device->DestroyBindGroupLayout(m_layout);
                m_layout = {};
            }
        }

        rhi::Device* m_device;
        shaders::ShaderSystem* m_shaders;
        rhi::BindGroupLayoutHandle m_layout{};
        rhi::PipelineLayoutHandle m_pipelineLayout{};
        rhi::RenderPipelineHandle m_pipeline{};
        u64 m_pipelineShaderVersion = 0;
        rhi::SamplerHandle m_linearSampler{};
        rhi::SamplerHandle m_pointSampler{};
        // Per (view, frame in flight): one bind group and the views it was built from.
        struct Slot
        {
            rhi::BindGroupHandle group{};
            BindGroupInputs<3> inputs{};
        };
        ViewSlots<Slot> m_slots;
    };

} // namespace foundation::render
