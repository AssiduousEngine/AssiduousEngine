// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// engine.particles:renderdata - the render-data the particle billboard path produces.
//
// A ParticleBillboardRenderData is a batch: one item per (system, texture, blend) carrying a
// borrowed pointer to `count` packed billboard instances. This is the key difference from the
// sprite path (one item per sprite): particle counts would otherwise flood the draw-list sort. The
// ParticleRenderer packs the batch into its instance ring and emits one instanced draw.

module;
#include "Core/Prelude.h"
#include <cstddef> // offsetof
#include <type_traits>

export module particles.engine:renderdata;

import foundation.core;
import foundation.rhi;
import foundation.render;    // RenderData base, RenderCategories
import particles.foundation; // ParticleBlendMode
import foundation.materials;  // Distortion

using namespace foundation::core;
namespace rhi = foundation::rhi;

export namespace particles
{
    // A particle's colour as simulated (authored sRGB: the effect's colours, curves and trail
    // colour, interpolated as entered) decoded to linear for the renderer. Applied where the
    // colour leaves the simulation: billboards, trails, mesh tints and particle lights.
    [[nodiscard]] inline Float4 ParticleColorToLinear(Float4 c) noexcept
    {
        const Color l = ToLinear(Color{c.x, c.y, c.z, c.w});
        return Float4{l.r, l.g, l.b, l.a};
    }

    // One packed billboard instance (112 bytes). The vertex layout reads it as seven float4s at
    // locations 0 to 6 (ParticleRenderer's billboard pipeline); particle_common.hlsli unpacks each
    // into the fields named here, so the offsets below are the shader's contract.
    struct ParticleBillboardInstance
    {
        Float3 position;  // world centre
        f32 width;
        f32 height;
        f32 rotation;     // radians, the camera-facing roll
        f32 mode;         // the orientation mode's ordinal, as a float (the shader rounds it)
        f32 softDistance; // the soft-particle fade band (0 = off)
        Float4 color;     // rgba, linear (decoded from the simulated sRGB colour)
        Float4 uvRect;    // xy uv min, zw uv size (flipbook)
        Float3 velocity;  // world velocity
        f32 stretch;      // the stretch scale (0 = plain billboard)
        f32 depthBias;    // how far toward the camera its depth is tested, in world units (0 = where it is)
        // The distortion's shape's ordinal, as a float (the shader rounds it). The distortion
        // fields are the renderer's to fill, for a distorting system's draw alone.
        f32 distortionShape;
        Float2 distortionScroll; // how far the offset map has slid, kept within one repeat
        f32 distortionStrength;
        f32 distortionRadius;
        f32 distortionWidth;
        f32 pad0;
    };
    static_assert(sizeof(ParticleBillboardInstance) == 112);
    static_assert(offsetof(ParticleBillboardInstance, position) == 0);
    static_assert(offsetof(ParticleBillboardInstance, width) == 12);
    static_assert(offsetof(ParticleBillboardInstance, height) == 16);
    static_assert(offsetof(ParticleBillboardInstance, rotation) == 20);
    static_assert(offsetof(ParticleBillboardInstance, mode) == 24);
    static_assert(offsetof(ParticleBillboardInstance, softDistance) == 28);
    static_assert(offsetof(ParticleBillboardInstance, color) == 32);
    static_assert(offsetof(ParticleBillboardInstance, uvRect) == 48);
    static_assert(offsetof(ParticleBillboardInstance, velocity) == 64);
    static_assert(offsetof(ParticleBillboardInstance, stretch) == 76);
    static_assert(offsetof(ParticleBillboardInstance, depthBias) == 80);
    static_assert(offsetof(ParticleBillboardInstance, distortionShape) == 84);
    static_assert(offsetof(ParticleBillboardInstance, distortionScroll) == 88);
    static_assert(offsetof(ParticleBillboardInstance, distortionStrength) == 96);
    static_assert(offsetof(ParticleBillboardInstance, distortionRadius) == 100);
    static_assert(offsetof(ParticleBillboardInstance, distortionWidth) == 104);

    // Both particle render-data kinds ride the one particle rendererId; this tells them apart in Resolve.
    struct ParticleRenderDataBase : foundation::render::RenderData
    {
        u8 particleKind = 0; // 0 = billboard batch, 1 = trail ribbon
    };

    // Batched billboard draw for one system (or texture/blend group). `instances` is borrowed and
    // valid for the frame (owned by the component manager's scratch). Rides the Transparent
    // category, or the Distortion one when it distorts.
    struct ParticleBillboardRenderData : ParticleRenderDataBase
    {
        const ParticleBillboardInstance* instances = nullptr;
        u32 count = 0;
        rhi::TextureViewHandle texture{};
        ParticleBlendMode blend = ParticleBlendMode::Alpha; // selects the renderer's blend PSO
        foundation::materials::Distortion distortion{};     // how a Distortion blend system moves the picture behind it
    };
    static_assert(std::is_trivially_destructible_v<ParticleBillboardRenderData>);

    // One ribbon vertex: world position, uv and color, already built camera-facing by the
    // extractor. The trail path draws these as a plain triangle list (no instancing, geometry
    // already oriented).
    struct TrailVertex
    {
        Float3 position{0.0f, 0.0f, 0.0f};
        Float2 texCoord{0.0f, 0.0f};
        Float4 color{1.0f, 1.0f, 1.0f, 1.0f};
    };

    // Batched trail ribbon for one system: a borrowed triangle-list vertex span (owned by the manager's
    // scratch for the frame).
    struct ParticleTrailRenderData : ParticleRenderDataBase
    {
        ParticleTrailRenderData() noexcept { particleKind = 1; }
        const TrailVertex* vertices = nullptr;
        u32 vertexCount = 0;
        rhi::TextureViewHandle texture{};
        ParticleBlendMode blend = ParticleBlendMode::Alpha;
        // How a Distortion blend ribbon moves the picture behind it: its texture as an offset map.
        foundation::materials::Distortion distortion{};
    };
    static_assert(std::is_trivially_destructible_v<ParticleTrailRenderData>);

    // A distorting ribbon's settings, one per draw, read through the draw's second vertex stream
    // at the instance rate of its single instance: what particletrail_distortion.vs.hlsl takes at
    // TEXCOORD3.
    struct TrailDistortion
    {
        f32 strength = 0.0f;
        Float2 slid{0.0f, 0.0f}; // how far the offset map has slid, kept within one repeat
        f32 pad0 = 0.0f;
    };
    static_assert(sizeof(TrailDistortion) == 16);
    static_assert(offsetof(TrailDistortion, slid) == 4);
}
