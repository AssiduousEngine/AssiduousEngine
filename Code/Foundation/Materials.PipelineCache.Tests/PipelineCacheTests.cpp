// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The render-side PSO cache: build a pipeline from a PipelineConfig pulling variants
// from the ShaderSystem, verify it caches, and verify the version-polling hot-reload
// path, where invalidating the shader makes GetPipeline rebuild and retire the stale PSO.
// Nothing here compiles shaders: the cache needs a shader module to point at and a
// version to poll, so the ShaderSystem runs without a compiler over a cooked pack of
// placeholder bytes (the Null device accepts any bytecode). That lets these tests run on
// every machine, with or without DXC.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.rhi;
import foundation.rhi.null;
import foundation.shaders;
import foundation.shaders.system;
import foundation.materials;
import foundation.materials.pipelinecache;

using namespace foundation::core;
using namespace foundation::materials;
namespace rhi = foundation::rhi;
namespace shaders = foundation::shaders;

namespace
{
    // One placeholder variant per stage, under every cooked format so the pack answers
    // whatever format the device reports, with the entry point the cook records.
    void AddPlaceholder(shaders::CookedShaderPack& pack, StringView name,
                        shaders::ShaderStage stage)
    {
        static constexpr byte kBlob[4] = {byte{1}, byte{2}, byte{3}, byte{4}};
        static constexpr shaders::CookedShaderFormat kFormats[] = {
            shaders::CookedShaderFormat::SpirV, shaders::CookedShaderFormat::Dxil,
            shaders::CookedShaderFormat::Wgsl};
        for (const shaders::CookedShaderFormat format : kFormats)
        {
            pack.Add(name, stage, shaders::ShaderFlags::None, format, Span<const byte>(kBlob, 4));
        }
        pack.AddEntryPoint(name, stage, shaders::kCorpusEntryPoint); // as the cook records it
    }
}

TEST_CASE("pso cache: builds + caches a pipeline; shader reload rebuilds via version poll")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    shaders::CookedShaderPack pack;
    AddPlaceholder(pack, u8"forward", shaders::ShaderStage::Vertex);
    AddPlaceholder(pack, u8"forward", shaders::ShaderStage::Fragment);
    AddPlaceholder(pack, u8"other", shaders::ShaderStage::Vertex);
    AddPlaceholder(pack, u8"other", shaders::ShaderStage::Fragment);
    shaders::ShaderSystem shaderSystem(device);
    shaderSystem.SetCookedPack(&pack);

    rhi::PipelineLayoutHandle layout{};
    REQUIRE(device.CreatePipelineLayout(rhi::PipelineLayoutDesc{}, layout).IsOk());

    PipelineStateCache cache(shaderSystem, device);
    const PipelineConfig config = PipelineConfig::ForOpaqueMesh(u8"forward");

    rhi::RenderPipelineHandle p0 = cache.GetPipeline(config, layout);
    REQUIRE(p0.IsValid());
    CHECK(cache.Size() == 1);

    // the same request gives the same pipeline (cache hit, no rebuild)
    rhi::RenderPipelineHandle p1 = cache.GetPipeline(config, layout);
    CHECK(p1 == p0);
    CHECK(cache.Size() == 1);
    const u32 live = device.m_renderPipelines.Size();

    // reload the shader: the version bumps, so the next GetPipeline rebuilds and destroys the old
    // PSO (the device keeps it while a frame in flight draws with it)
    shaderSystem.InvalidateShader(u8"forward");
    rhi::RenderPipelineHandle p2 = cache.GetPipeline(config, layout);
    REQUIRE(p2.IsValid());
    CHECK(p2 != p0);          // rebuilt against the new shader
    CHECK(cache.Size() == 1); // same key, replaced in place
    CHECK(device.m_renderPipelines.Size() == live); // the stale one left the device's table

    // versions are per shader: invalidating another shader rebuilds nothing here
    rhi::RenderPipelineHandle pOther =
        cache.GetPipeline(PipelineConfig::ForOpaqueMesh(u8"other"), layout);
    REQUIRE(pOther.IsValid());
    shaderSystem.InvalidateShader(u8"other");
    CHECK(cache.GetPipeline(config, layout) == p2);
    CHECK(cache.GetPipeline(PipelineConfig::ForOpaqueMesh(u8"other"), layout) != pOther);

    // a distinct render state is a distinct cache entry
    rhi::RenderPipelineHandle pT =
        cache.GetPipeline(PipelineConfig::ForTransparentMesh(u8"forward"), layout);
    REQUIRE(pT.IsValid());
    CHECK(cache.Size() == 3);

    cache.Clear();
    CHECK(cache.Size() == 0);

    device.DestroyPipelineLayout(layout);
}

TEST_CASE("pso cache: depth-only config builds without a fragment shader")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    shaders::CookedShaderPack pack;
    AddPlaceholder(pack, u8"shadow", shaders::ShaderStage::Vertex);
    // no fragment variant in the pack
    shaders::ShaderSystem shaderSystem(device);
    shaderSystem.SetCookedPack(&pack);

    rhi::PipelineLayoutHandle layout{};
    REQUIRE(device.CreatePipelineLayout(rhi::PipelineLayoutDesc{}, layout).IsOk());

    PipelineStateCache cache(shaderSystem, device);
    PipelineConfig config = PipelineConfig::ForOpaqueMesh(u8"shadow");
    config.depthOnly = true;
    config.vertexLayout = VertexLayoutType::PositionOnly;

    rhi::RenderPipelineHandle p = cache.GetPipeline(config, layout);
    CHECK(p.IsValid()); // vertex-only pipeline, no fragment fetched

    cache.Clear();
    device.DestroyPipelineLayout(layout);
}

TEST_CASE("pso cache: configs apart in any field are apart; a failed build waits for the shader to change")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    shaders::CookedShaderPack pack;
    AddPlaceholder(pack, u8"shadow", shaders::ShaderStage::Vertex);
    AddPlaceholder(pack, u8"shadow", shaders::ShaderStage::Fragment);
    shaders::ShaderSystem shaderSystem(device);
    shaderSystem.SetCookedPack(&pack);
    rhi::PipelineLayoutHandle layout{};
    REQUIRE(device.CreatePipelineLayout(rhi::PipelineLayoutDesc{}, layout).IsOk());
    PipelineStateCache cache(shaderSystem, device);

    // Two depth passes apart only in their slope bias are two pipelines (the hash left it out, so
    // they were one).
    PipelineConfig caster = PipelineConfig::ForOpaqueMesh(u8"shadow");
    caster.depthBiasSlopeScale = 1.5f;
    PipelineConfig prepass = caster;
    prepass.depthBiasSlopeScale = 0.0f;
    rhi::RenderPipelineHandle a = cache.GetPipeline(caster, layout);
    rhi::RenderPipelineHandle b = cache.GetPipeline(prepass, layout);
    REQUIRE(a.IsValid());
    REQUIRE(b.IsValid());
    CHECK(a != b);
    CHECK(cache.Size() == 2u);

    // A name held elsewhere (a view into other storage) finds the same entry: the name is matched.
    String sameName(u8"shadow");
    PipelineConfig again = caster;
    again.shaderName = sameName.AsView();
    CHECK(cache.GetPipeline(again, layout) == a);

    // A shader with no variants fails once, and is not built again on every draw after.
    const PipelineConfig broken = PipelineConfig::ForOpaqueMesh(u8"missing");
    CHECK(!cache.GetPipeline(broken, layout).IsValid());
    const u64 tried = cache.BuildAttempts();
    for (int draw = 0; draw < 10; ++draw)
    {
        CHECK(!cache.GetPipeline(broken, layout).IsValid());
    }
    CHECK(cache.BuildAttempts() == tried);
    shaderSystem.InvalidateShader(u8"missing"); // an edit: worth trying again
    (void)cache.GetPipeline(broken, layout);
    CHECK(cache.BuildAttempts() == tried + 1u);

    // A pipeline a reload superseded is destroyed as its replacement is made.
    const u32 before = device.m_renderPipelines.Size();
    shaderSystem.InvalidateShader(u8"shadow");
    REQUIRE(cache.GetPipeline(caster, layout) != a);
    CHECK(device.m_renderPipelines.Size() == before);

    cache.Clear();
    device.DestroyPipelineLayout(layout);
}

namespace
{
    // The Null device, remembering whether the last pipeline it built clips depth.
    class ClipRecordingDevice final : public rhi::null::NullDevice
    {
    public:
        using rhi::null::NullDevice::NullDevice;
        bool lastDepthClip = true;
        Status CreateRenderPipeline(const rhi::RenderPipelineDesc& desc, rhi::RenderPipelineHandle& out) override
        {
            lastDepthClip = desc.primitive.depthClipEnabled;
            return rhi::null::NullDevice::CreateRenderPipeline(desc, out);
        }
    };
}

TEST_CASE("pso cache: a depth-clamp config clamps where the device can, and clips where it cannot")
{
    ClipRecordingDevice device{DefaultAllocator()};
    shaders::CookedShaderPack pack;
    AddPlaceholder(pack, u8"shadow", shaders::ShaderStage::Vertex);
    shaders::ShaderSystem shaderSystem(device);
    shaderSystem.SetCookedPack(&pack);
    rhi::PipelineLayoutHandle layout{};
    REQUIRE(device.CreatePipelineLayout(rhi::PipelineLayoutDesc{}, layout).IsOk());

    PipelineConfig clipped = PipelineConfig::ForOpaqueMesh(u8"shadow");
    clipped.depthOnly = true;
    clipped.vertexLayout = VertexLayoutType::PositionOnly;
    PipelineConfig clamped = clipped;
    clamped.depthClamp = true;
    CHECK_FALSE(clamped == clipped); // a config of its own
    CHECK(clamped.HashCode() != clipped.HashCode());

    {
        device.features.depthClamp = true;
        PipelineStateCache cache(shaderSystem, device);
        REQUIRE(cache.GetPipeline(clamped, layout).IsValid());
        CHECK_FALSE(device.lastDepthClip);
        REQUIRE(cache.GetPipeline(clipped, layout).IsValid());
        CHECK(device.lastDepthClip);
        cache.Clear();
    }
    {
        device.features.depthClamp = false; // asking for it without the feature is invalid
        PipelineStateCache cache(shaderSystem, device);
        REQUIRE(cache.GetPipeline(clamped, layout).IsValid());
        CHECK(device.lastDepthClip);
        cache.Clear();
    }
    device.DestroyPipelineLayout(layout);
}

namespace
{
    // The Null device, remembering the blend of the last pipeline it built (its first target's).
    class BlendRecordingDevice final : public rhi::null::NullDevice
    {
    public:
        using rhi::null::NullDevice::NullDevice;
        bool lastBlends = false;
        rhi::BlendState lastBlend{};
        Status CreateRenderPipeline(const rhi::RenderPipelineDesc& desc, rhi::RenderPipelineHandle& out) override
        {
            lastBlends = false;
            if (desc.fragment.HasValue() && !desc.fragment->targets.IsEmpty() &&
                desc.fragment->targets[0].blend.HasValue())
            {
                lastBlends = true;
                lastBlend = *desc.fragment->targets[0].blend;
            }
            return rhi::null::NullDevice::CreateRenderPipeline(desc, out);
        }
    };
}

// An additive material adds its colour weighted by its alpha, the blend additive particles draw
// with: a mesh particle under one fades with its tint's alpha rather than only darkening.
TEST_CASE("pso cache: an additive material adds its colour weighted by its alpha")
{
    BlendRecordingDevice device{DefaultAllocator()};
    shaders::CookedShaderPack pack;
    AddPlaceholder(pack, u8"forward", shaders::ShaderStage::Vertex);
    AddPlaceholder(pack, u8"forward", shaders::ShaderStage::Fragment);
    shaders::ShaderSystem shaderSystem(device);
    shaderSystem.SetCookedPack(&pack);
    rhi::PipelineLayoutHandle layout{};
    REQUIRE(device.CreatePipelineLayout(rhi::PipelineLayoutDesc{}, layout).IsOk());

    PipelineConfig additive = PipelineConfig::ForOpaqueMesh(u8"forward");
    additive.blendMode = BlendMode::Additive;
    {
        PipelineStateCache cache(shaderSystem, device);
        REQUIRE(cache.GetPipeline(additive, layout).IsValid());
        REQUIRE(device.lastBlends);
        const rhi::BlendState expected = rhi::BlendState::AlphaAdditive();
        CHECK(device.lastBlend.color.srcFactor == rhi::BlendFactor::SrcAlpha);
        CHECK(device.lastBlend.color.dstFactor == rhi::BlendFactor::One);
        CHECK(device.lastBlend.color.operation == expected.color.operation);
        CHECK(device.lastBlend.alpha.srcFactor == expected.alpha.srcFactor);
        CHECK(device.lastBlend.alpha.dstFactor == expected.alpha.dstFactor);
        cache.Clear();
    }
    device.DestroyPipelineLayout(layout);
}
