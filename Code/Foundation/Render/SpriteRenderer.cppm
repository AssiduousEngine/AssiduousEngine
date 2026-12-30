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
#include <cstddef> // offsetof

export module foundation.render:sprite_renderer;

import foundation.core;
import foundation.rhi;
import foundation.shaders;
import foundation.shaders.system;
import :data;
import :pipeline;
import :resources;

using namespace foundation::core;
namespace shaders = foundation::shaders;
namespace rhi = foundation::rhi;

export namespace foundation::render
{
    // The sprite pass's view (cbuffer SpriteView, sprite.vs.hlsl); Integration.ShaderBlocks checks it
    // against the compiled shader, member by member.
    struct GpuSpriteView
    {
        Float4x4 viewProj;
        Float4x4 view;
    };
    static_assert(sizeof(GpuSpriteView) == 128, "cbuffer SpriteView layout drift");

    // One instance record uploaded to the instance stream (96 bytes). The vertex layout reads it as
    // six float4s at locations 0 to 5; sprite.vs.hlsl names each attribute for the fields it
    // carries, so the offsets below are the shader's contract.
    struct SpriteInstance
    {
        Float3 position; // world centre
        f32 width;
        f32 height;
        f32 orientation; // the orientation mode's ordinal, as a float (the shader rounds it)
        Float2 offset;   // the quad's centre from position, along its right and up, in world units
        Float4 tint;
        Float4 uvRect;    // xy uv min, zw uv size
        Float3 axisRight; // the entity's right (EntityOriented)
        f32 _pad2;
        Float3 axisUp; // the entity's up (EntityOriented)
        f32 _pad3;
        f32 uvRotated; // one when the sheet holds the frame turned a quarter clockwise, else nought
        f32 roll; // the quad's turn about its normal, radians, counter clockwise from the front
        f32 _pad5, _pad6;
        // A distorting sprite's shape (its ordinal, as a float), its strength in world units, and
        // how far its offset map has slid, in texture coordinates.
        f32 distortionShape;
        f32 distortionStrength;
        Float2 distortionScroll;
        // A ring's centre line and width, from the centre (0) to the edge (1).
        f32 distortionRadius;
        f32 distortionWidth;
        f32 _pad7, _pad8;
    };
    static_assert(sizeof(SpriteInstance) == 144);
    static_assert(offsetof(SpriteInstance, position) == 0);
    static_assert(offsetof(SpriteInstance, width) == 12);
    static_assert(offsetof(SpriteInstance, height) == 16);
    static_assert(offsetof(SpriteInstance, orientation) == 20);
    static_assert(offsetof(SpriteInstance, offset) == 24);
    static_assert(offsetof(SpriteInstance, tint) == 32);
    static_assert(offsetof(SpriteInstance, uvRect) == 48);
    static_assert(offsetof(SpriteInstance, axisRight) == 64);
    static_assert(offsetof(SpriteInstance, axisUp) == 80);
    static_assert(offsetof(SpriteInstance, uvRotated) == 96);
    static_assert(offsetof(SpriteInstance, roll) == 100);
    static_assert(offsetof(SpriteInstance, distortionShape) == 112);
    static_assert(offsetof(SpriteInstance, distortionStrength) == 116);
    static_assert(offsetof(SpriteInstance, distortionScroll) == 120);
    static_assert(offsetof(SpriteInstance, distortionRadius) == 128);
    static_assert(offsetof(SpriteInstance, distortionWidth) == 132);

    class SpriteRenderer final : public Renderer
    {
    public:
        SpriteRenderer(rhi::Device& device, shaders::ShaderSystem& shaders,
                       u32 framesInFlight) noexcept
            : m_device(&device), m_shaders(&shaders),
              m_instanceRing(device, framesInFlight, sizeof(SpriteInstance),
                             rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst,
                             u8"sprite.instances"),
              m_viewRing(device, framesInFlight, kViewSlotSize, kMinViews, u8"sprite.view")
        {
        }
        ~SpriteRenderer() override { Shutdown(); }
        SpriteRenderer(const SpriteRenderer&) = delete;
        SpriteRenderer& operator=(const SpriteRenderer&) = delete;

        Status Initialize();

        // ---- Renderer ----
        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override;

        void PrepareFrame(u32 maxDraws, u32 frameIndex) override;

        void Resolve(const RenderRecordContext& ctx, Span<const DrawItem> items,
                     Array<ResolvedDraw>& out) override;

        void FinishFrame() override;

        /// View slots the ring holds per frame, and those this frame took (tests pin them).
        [[nodiscard]] u32 ViewSlotsPerFrame() const noexcept { return m_viewRing.SlotsPerFrame(); }
        [[nodiscard]] u32 ViewSlotsUsed() const noexcept { return m_viewRing.FrameSlots(); }

    private:
        static constexpr u32 kMinViews = 8; // the view ring's start; it grows to the views a frame has
        static constexpr u64 kViewSlotSize = 256; // GpuSpriteView padded to the dynamic-uniform alignment

        // One bind group over the whole view ring (a per-draw dynamic offset selects the slot). Rebuilt
        // when the ring grows (generation bump); the old one is destroyed, the device keeping it
        // while a frame in flight uses it.
        rhi::BindGroupHandle EnsureViewBindGroup();

        rhi::BindGroupHandle EnsureTextureBindGroup(rhi::TextureViewHandle tex, rhi::SamplerHandle sampler);

        rhi::RenderPipelineHandle EnsurePipeline(rhi::TextureFormat colorFormat, bool additive, bool distorts,
                                                 bool encoded);

        // What a ring or a swirl with no picture of its own samples: white, so its alpha masks
        // nothing.
        bool CreateWhiteTexture();

        void Shutdown();

        // One cached pipeline per (target format, blend mode, distorts): in-scene sprites render into
        // the HDR pass while post-tonemap sprites render into the LDR target in the same
        // frame, and a single slot per blend mode would destroy and recreate mid-recording a
        // pipeline the frame's command buffer already bound.
        struct Pipelines
        {
            rhi::RenderPipelineHandle pso{};
            rhi::TextureFormat format = rhi::TextureFormat::Undefined;
            bool additive = false;
            bool distorts = false; // draws offsets into the view's distortion image rather than colour
            bool encoded = false;  // writes encoded colour, for a pass that blends encoded
            u64 shaderVersion = 0; // ShaderSystem::Version at build (hot reload)
        };

        rhi::Device* m_device;
        shaders::ShaderSystem* m_shaders;
        DynamicUniformRing m_instanceRing;
        ViewUniformRing m_viewRing;
        rhi::BindGroupLayoutHandle m_viewLayout{};
        rhi::BindGroupLayoutHandle m_texLayout{};
        rhi::PipelineLayoutHandle m_pipelineLayout{};
        rhi::SamplerHandle m_sampler{};
        rhi::BufferHandle m_indexBuffer{};
        rhi::BindGroupHandle m_viewBg{};
        u32 m_viewBgGen = 0xFFFFFFFFu; // generation the view bind group was built for
        Array<Pipelines> m_pipelines; // one entry per (format, additive, distorts) seen
        rhi::TextureHandle m_whiteTexture{};
        rhi::TextureViewHandle m_whiteView{};
        rhi::TextureFormat m_depthFormat = rhi::TextureFormat::Depth32Float;
        // Cached per-texture bind groups, keyed by the view's handle and the sampler's: a view made
        // where a destroyed one was has another handle, so a group built for the old view is never
        // handed back. A texture destroys its view and its sampler together, so a destroyed view's
        // group goes when the next group is made (DropGroupsOfDestroyedViews).
        struct TextureKey
        {
            rhi::TextureViewHandle view{};
            rhi::SamplerHandle sampler{};
            [[nodiscard]] bool operator==(const TextureKey&) const noexcept = default;
        };
        struct TextureKeyHash
        {
            [[nodiscard]] u64 operator()(const TextureKey& key) const noexcept
            {
                return HashInteger(key.view.Key()) * 31u + HashInteger(key.sampler.Key());
            }
        };
        HashMap<TextureKey, rhi::BindGroupHandle, TextureKeyHash> m_texBindGroups;
    };

} // namespace foundation::render
