// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The mesh draw path: register a MeshRenderer with a RendererRegistry, drive a RenderFrame
// (Begin / AddView / End) over an ExtractedScene with a cube and a camera, into a color target.
// Run on the Null RHI with real DXC, it exercises the whole path (extraction snapshot, view
// draw-list sort, mesh upload, per-object UBO, PSO build, render pass, DrawIndexed) and verifies
// a pipeline was produced.
#include <initializer_list>
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs; // the engine data root (FindDataRoot / DataPath)
import foundation.rhi;
import foundation.rhi.null;
import foundation.geometry;
import foundation.materials;
import foundation.shaders;
import foundation.shaders.system;
import foundation.materials.pipelinecache;
import foundation.render;
import foundation.rendergraph;
import foundation.profiler;

using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace shaders = foundation::shaders;
namespace profiler = foundation::profiler;

namespace
{
    // Engine built-in shaders live as files under the data root's Shaders/;
    // tests wire the same dev file provider the RenderSubsystem does.
    shaders::FileShaderSourceProvider& EngineShaderProvider()
    {
        static shaders::FileShaderSourceProvider provider{DefaultAllocator()};
        static bool initialized = false;
        if (!initialized)
        {
            initialized = true;
            // The engine corpus, found the way every executable finds it: the data root's
            // Shaders/ through a mount over it (includes resolve through the same mount).
            static foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(),
                                                            DefaultAllocator());
            REQUIRE(provider.Initialize(dataFs, shaders::kShaderFolder).IsOk());
        }
        return provider;
    }

    void WireEngineShaders(shaders::ShaderSystem& ss)
    {
        ss.SetSourceProvider(&EngineShaderProvider());
        ss.SetIncludeResolver(&EngineShaderProvider());
    }

    // The forward shader with its material's constants in a buffer of the material's own: its stages'
    // declared variants leave out MATERIAL_TABLE, as a shader that declares its own block does.
    constexpr const char8_t* kBufferShader = u8"forward_own_buffer";
    void RegisterBufferShader(shaders::ShaderSystem& ss)
    {
        constexpr shaders::ShaderStage kStages[] = {shaders::ShaderStage::Vertex, shaders::ShaderStage::Fragment};
        for (const shaders::ShaderStage stage : kStages)
        {
            String hlsl;
            String entry;
            REQUIRE(EngineShaderProvider().FetchSource(u8"forward", stage, hlsl, entry));
            const shaders::ShaderFlags declared = ss.DeclaredVariants(u8"forward", stage);
            const shaders::ShaderFlags own = static_cast<shaders::ShaderFlags>(
                static_cast<u32>(declared) & ~static_cast<u32>(shaders::ShaderFlags::MaterialTable));
            CHECK(own != declared);
            ss.RegisterSource(kBufferShader, stage, hlsl.AsView(), entry.AsView(), own);
        }
    }

    // A small fixture holding the GPU-side systems, a color target and an encoder.
    struct RenderHarness
    {
        shaders::Compiler* compiler = nullptr;
        rhi::null::NullDevice device{DefaultAllocator()};
        rhi::TextureHandle color{};
        rhi::TextureViewHandle colorView{};
        rhi::CommandPool* pool = nullptr;
        rhi::CommandEncoder* encoder = nullptr;

        bool Init(u32 w, u32 h)
        {
            if (!shaders::createCompiler(shaders::CompilerDesc{}, compiler).IsOk())
            {
                return false;
            }
            if (!device
                     .CreateTexture(
                         rhi::TextureDesc::RenderTarget(rhi::TextureFormat::BGRA8Unorm, w, h),
                         color)
                     .IsOk())
            {
                return false;
            }
            rhi::TextureViewDesc cvd{};
            cvd.format = rhi::TextureFormat::BGRA8Unorm;
            if (!device.CreateTextureView(color, cvd, colorView).IsOk())
            {
                return false;
            }
            if (!device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk())
            {
                return false;
            }
            if (!pool->CreateEncoder(encoder).IsOk())
            {
                return false;
            }
            return true;
        }
        ~RenderHarness()
        {
            if (colorView)
            {
                device.DestroyTextureView(colorView);
            }
            if (color)
            {
                device.DestroyTexture(color);
            }
            if (pool)
            {
                device.DestroyCommandPool(pool);
            }
            if (compiler)
            {
                compiler->Destroy();
            }
        }
    };

} // namespace

TEST_CASE("RenderFrame draws a one-cube view (extract -> sort -> mesh upload -> PSO -> pass)")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);

    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    // a scene snapshot: one cube at the origin
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = cube.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;

    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    CHECK(frame.ViewCount() == 1);
    frame.End();

    CHECK(psoCache.Size() >= 1); // a pipeline was built for the cube's material

    // a second frame reuses the cached PSO and mesh buffers (no growth)
    frame.Begin(*h.encoder, 1);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.End();
    CHECK(psoCache.Size() >= 1); // cached PSOs reused across frames
}

TEST_CASE("RenderFrame: the bone pool starts small and grows the frame that needs more")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    // A minimal skinned mesh: one triangle, each vertex bound to one joint.
    RefPtr<geometry::SkinnedMesh> skinned = MakeRef<geometry::SkinnedMesh>(DefaultAllocator());
    for (u32 i = 0; i < 3; ++i)
    {
        skinned->vertices.PushBack(geometry::StaticMeshVertex{
            Float3{static_cast<f32>(i), 0, 0}, Float3{0, 1, 0}, Float2{0, 0}, 0xFFFFFFFFu,
            Float3{1, 0, 0}});
        geometry::VertexSkinning s{};
        s.joints[0] = static_cast<u16>(i);
        s.weights = Float4{1, 0, 0, 0};
        skinned->skinning.PushBack(s);
    }
    skinned->indices.Resize(3);
    skinned->indices.AddTriangle(0, 1, 2);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();

    // Distinct casters dedupe by their bone-matrix pointer, so each gets its own palette.
    constexpr u32 kBones = 64;
    constexpr u32 kCasters = 40; // 40 x 64 x 2 (current + previous slab) = 5120 > 4096
    Array<Array<Float4x4>> palettes;
    palettes.Resize(kCasters);
    ExtractedScene scene{DefaultAllocator()};
    for (u32 c = 0; c < kCasters; ++c)
    {
        palettes[c].Resize(kBones, Float4x4::Identity());
        MeshRenderData* rd = scene.Add<MeshRenderData>();
        rd->world = Float4x4::Identity();
        rd->mesh = skinned.Get();
        rd->material = material.Get();
        rd->category = RenderCategories::Opaque;
        rd->boneMatrices = palettes[c].Data();
        rd->boneCount = kBones;
    }
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;

    // Nothing is reserved before the first frame (PrepareFrame sizes the rings).
    CHECK(meshRenderer.BonePoolSlotsPerFrame() == 0u);

    // The first frame with 5120 matrices grows the pool to the next power of two in that same
    // frame, so nothing renders unskinned, and the next frame keeps it.
    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.End();
    CHECK(meshRenderer.BonePoolSlotsPerFrame() == 8192u);
    frame.Begin(*h.encoder, 1);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.End();
    CHECK(meshRenderer.BonePoolSlotsPerFrame() == 8192u);

    // A scene that fits never grows it.
    MeshRenderer small(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, 2);
    REQUIRE(small.Initialize().IsOk());
    RendererRegistry smallRegistry;
    smallRegistry.Register(&small);
    RenderFrame smallFrame(DefaultAllocator(), h.device, smallRegistry, 2);
    ExtractedScene one{DefaultAllocator()};
    MeshRenderData* rd = one.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = skinned.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;
    rd->boneMatrices = palettes[0].Data();
    rd->boneCount = kBones;
    smallFrame.Begin(*h.encoder, 0);
    smallFrame.AddView(one, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    smallFrame.End();
    CHECK(small.BonePoolSlotsPerFrame() == MeshRenderer::InitialBonePoolSlots());

    // Two scenes in one frame (editor pages side by side): both skinned, not only the last drawn.
    // Uploading one scene at a time would lose each upload to the next, and every page but the last
    // would draw its creatures in their bind pose.
    Array<Float4x4> otherPalette; // a skeleton of its own, in neither of the scenes above
    otherPalette.Resize(kBones, Float4x4::Identity());
    ExtractedScene other{DefaultAllocator()};
    MeshRenderData* otherRd = other.Add<MeshRenderData>();
    otherRd->world = Float4x4::Identity();
    otherRd->mesh = skinned.Get();
    otherRd->material = material.Get();
    otherRd->category = RenderCategories::Opaque;
    otherRd->boneMatrices = otherPalette.Data();
    otherRd->boneCount = kBones;
    smallFrame.Begin(*h.encoder, 1);
    smallFrame.AddView(one, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    smallFrame.AddView(other, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    smallFrame.End();
    CHECK(small.IsSkinUploaded(palettes[0].Data()));
    CHECK(small.IsSkinUploaded(otherPalette.Data()));
    // Each item carries its slot from the upload, which the passes read in place of the map: its
    // own palette's, the previous palette right after the current one.
    CHECK(rd->boneSlotted);
    CHECK(otherRd->boneSlotted);
    CHECK(rd->boneBase != otherRd->boneBase);
    CHECK(rd->prevBoneBase == rd->boneBase + kBones);
    CHECK(otherRd->prevBoneBase == otherRd->boneBase + kBones);

    // And when the second scene is the one that makes the pool grow, the first is not lost with the
    // old pool: the pool is sized for both before either is written.
    MeshRenderer grower(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, 2);
    REQUIRE(grower.Initialize().IsOk());
    RendererRegistry growerRegistry;
    growerRegistry.Register(&grower);
    RenderFrame growerFrame(DefaultAllocator(), h.device, growerRegistry, 2);
    growerFrame.Begin(*h.encoder, 0);
    growerFrame.AddView(other, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    growerFrame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256); // 40 casters
    growerFrame.End();
    CHECK(grower.BonePoolSlotsPerFrame() == 8192u);
    CHECK(grower.IsSkinUploaded(otherPalette.Data())); // the first scene's, drawn before the growth
    for (u32 c = 0; c < kCasters; ++c)
        CHECK(grower.IsSkinUploaded(palettes[c].Data()));
}

namespace
{
    // An external renderer's Opaque data: base fields and a payload that is not a MeshRenderData.
    // Every byte past the base is 0xFF, so a blind MeshRenderData downcast would read a non-null
    // boneMatrices with a huge boneCount and file it as an animated caster.
    struct JunkRenderData : RenderData
    {
        JunkRenderData() { MemSet(junk, 0xFF, sizeof(junk)); }
        u8 junk[512];
    };

    // A minimal external renderer that claims Opaque and draws nothing.
    class InertOpaqueRenderer final : public Renderer
    {
    public:
        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override
        {
            static const RenderCategory kCats[] = {RenderCategories::Opaque};
            return Span<const RenderCategory>{kCats, 1};
        }
        void Resolve(const RenderRecordContext&, Span<const DrawItem>, Array<ResolvedDraw>&) override
        {
        }
        void ResolveDepthOnly(const RenderRecordContext&, Span<const DrawItem>,
                              Array<ResolvedDraw>&) override
        {
        }
    };
}

TEST_CASE("RenderFrame uploads each scene's lights once a frame, into a ring sized for every scene")
{
    // Resolve runs per renderer run in every pass of every view, and each call uploaded the view's
    // lights again into a ring of 256 a frame: a scene with many lights, or two scenes, ran it out,
    // and a view whose upload failed read the lights of whichever scene went first.
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    constexpr u32 kLights = 200;
    ExtractedScene first{DefaultAllocator()}, second{DefaultAllocator()};
    ExtractedScene* const both[] = {&first, &second};
    for (ExtractedScene* scene : both)
    {
        MeshRenderData* rd = scene->Add<MeshRenderData>();
        rd->world = Float4x4::Identity();
        rd->worldRadius = 1.0f;
        rd->mesh = cube.Get();
        rd->material = material.Get();
        rd->category = RenderCategories::Opaque;
        for (u32 i = 0; i < kLights; ++i)
        {
            GpuLight light;
            light.type = 1.0f;
            light.positionWS = Float3{static_cast<f32>(i), 2, 0};
            light.range = 3.0f;
            scene->AddLight(light);
        }
    }
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;

    // Each scene drawn through two views: each scene's 200 lights go up once, and the ring holds
    // both scenes' in the first frame.
    frame.Begin(*h.encoder, 0);
    for (ExtractedScene* scene : both)
    {
        frame.AddView(*scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.AddView(*scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    }
    frame.End();
    CHECK(meshRenderer.LightSlotsPerFrame() >= 2 * kLights);
    CHECK(meshRenderer.LightSlotsUsed() == 2 * kLights);

    // One scene alone takes its lights once.
    frame.Begin(*h.encoder, 1);
    frame.AddView(first, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.AddView(first, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.End();
    CHECK(meshRenderer.LightSlotsUsed() == kLights);
}

TEST_CASE("SpriteRenderer draws every run of a view, however many the view resolves")
{
    // Each Resolve took a view slot from a ring of eight a frame: transparent sprites interleaved
    // with other renderers' draws resolve one run at a time, and past the eighth run of a frame
    // the rest drew nothing.
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    rhi::TextureDesc td{};
    td.format = rhi::TextureFormat::RGBA8Unorm;
    td.width = 4;
    td.height = 4;
    td.usage = rhi::TextureUsage::Sampled;
    rhi::TextureHandle texture{};
    REQUIRE(h.device.CreateTexture(td, texture).IsOk());
    rhi::TextureViewDesc vd{};
    vd.format = rhi::TextureFormat::RGBA8Unorm;
    rhi::TextureViewHandle view{};
    REQUIRE(h.device.CreateTextureView(texture, vd, view).IsOk());

    {
        SpriteRenderer sprites(h.device, shaderSystem, /*framesInFlight*/ 2);
        REQUIRE(sprites.Initialize().IsOk());
        SpriteRenderData sprite{};
        sprite.texture = view;
        sprite.category = RenderCategories::Transparent;
        const DrawItem item{0, &sprite};
        RenderRecordContext ctx{};
        Array<ResolvedDraw> out;
        constexpr u32 kRuns = 12;
        sprites.PrepareFrame(kRuns, 0);
        for (u32 run = 0; run < kRuns; ++run)
        {
            sprites.Resolve(ctx, Span<const DrawItem>{&item, 1}, out);
        }
        sprites.FinishFrame();
        CHECK(out.Size() == kRuns);
        CHECK(sprites.ViewSlotsUsed() == 1u); // one view, one slot
    } // the renderer, and its bind group over the texture, go first
    h.device.DestroyTextureView(view);
    h.device.DestroyTexture(texture);
}

TEST_CASE("SpriteRenderer: a sprite samples with its texture's own sampler")
{
    // Nearest for pixel art, as the sheet's asset sets it up; sprites of one texture but different
    // samplers draw apart, and one with none takes the renderer's.
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    rhi::TextureDesc td{};
    td.format = rhi::TextureFormat::RGBA8Unorm;
    td.width = 4;
    td.height = 4;
    td.usage = rhi::TextureUsage::Sampled;
    rhi::TextureHandle texture{};
    REQUIRE(h.device.CreateTexture(td, texture).IsOk());
    rhi::TextureViewDesc vd{};
    vd.format = rhi::TextureFormat::RGBA8Unorm;
    rhi::TextureViewHandle view{};
    REQUIRE(h.device.CreateTextureView(texture, vd, view).IsOk());
    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::FilterMode::Nearest;
    sd.magFilter = rhi::FilterMode::Nearest;
    rhi::SamplerHandle nearest{};
    REQUIRE(h.device.CreateSampler(sd, nearest).IsOk());

    {
        SpriteRenderer sprites(h.device, shaderSystem, /*framesInFlight*/ 2);
        REQUIRE(sprites.Initialize().IsOk());
        SpriteRenderData sprite[3]{};
        for (SpriteRenderData& s : sprite)
        {
            s.texture = view;
            s.category = RenderCategories::Transparent;
        }
        sprite[0].sampler = nearest;
        sprite[1].sampler = nearest;
        const DrawItem items[] = {{0, &sprite[0]}, {0, &sprite[1]}, {0, &sprite[2]}};
        RenderRecordContext ctx{};
        Array<ResolvedDraw> out;
        sprites.PrepareFrame(3, 0);
        sprites.Resolve(ctx, Span<const DrawItem>{items, 3}, out);
        sprites.FinishFrame();
        // The two nearest sprites draw as one run, the third apart, each with its own group.
        REQUIRE(out.Size() == 2u);
        CHECK(out[0].instanceCount == 2u);
        CHECK(out[1].instanceCount == 1u);
        CHECK(out[0].drawSet != out[1].drawSet);
    }
    h.device.DestroySampler(nearest);
    h.device.DestroyTextureView(view);
    h.device.DestroyTexture(texture);
}

TEST_CASE("MeshRenderer: a frame publishes the bytes it wrote for the GPU while the profiler records")
{
    // The rings are mapped memory the device's counters never see; a measurement reads these.
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData& rd = *scene.Add<MeshRenderData>();
    rd.worldRadius = 1.0f;
    rd.mesh = cube.Get();
    rd.material = material.Get();
    rd.rendererId = meshRenderer.RendererId();
    rd.category = RenderCategories::Opaque;
    const DrawItem item{0, &rd};
    const ExtractedScene* scenes[] = {&scene};

    profiler::Profiler& p = profiler::Profiler::Get();
    REQUIRE_FALSE(p.Armed());
    p.Arm();
    p.BeginFrame();
    meshRenderer.PrepareFrame(1, 0);
    meshRenderer.UploadSkinning(Span<const ExtractedScene* const>(scenes, 1u), *h.encoder);
    RenderRecordContext ctx{};
    Array<ResolvedDraw> out;
    meshRenderer.Resolve(ctx, Span<const DrawItem>{&item, 1}, out);
    meshRenderer.FinishFrame();
    p.EndFrame();
    const profiler::FrameRecord* frame = p.LatestFrame();
    REQUIRE(frame != nullptr);
    const auto counter = [&](StringView name)
    {
        for (const profiler::CounterValue& value : frame->counters)
        {
            if (StringView(p.Counters()[value.counter].name) == name)
            {
                return value.value;
            }
        }
        return -1.0;
    };
    // One lone mesh: one instance record and its draw offsets.
    CHECK(counter(u8"mesh.instances bytes") == static_cast<f64>(sizeof(GpuInstance)));
    CHECK(counter(u8"mesh.offsets bytes") == static_cast<f64>(sizeof(GpuDrawOffsets)));
    CHECK(counter(u8"mesh.bones bytes") == 0.0);
    p.Disarm();
}

TEST_CASE("MeshRenderer: a probe's faces each get a view slot, and a view's runs share one")
{
    // The view ring was sized by the frame's draws and took a slot per renderer run: one mesh and
    // a probe capturing its six faces asked for seven slots of a ring holding one, so the faces
    // past the first drew nothing and the probe baked empty.
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData& rd = *scene.Add<MeshRenderData>();
    rd.worldRadius = 1.0f;
    rd.mesh = cube.Get();
    rd.material = material.Get();
    rd.rendererId = meshRenderer.RendererId();
    rd.category = RenderCategories::Opaque;
    const DrawItem item{0, &rd};
    const ExtractedScene* scenes[] = {&scene};

    // A first frame of one view teaches the ring one view. Each frame uploads its meshes' records
    // before any pass resolves them, as a frame does.
    meshRenderer.SetCaptureFacePasses(0);
    meshRenderer.PrepareFrame(1, 0);
    meshRenderer.UploadSkinning(Span<const ExtractedScene* const>(scenes, 1u), *h.encoder);
    RenderRecordContext ctx{};
    Array<ResolvedDraw> out;
    meshRenderer.Resolve(ctx, Span<const DrawItem>{&item, 1}, out);
    meshRenderer.FinishFrame();
    REQUIRE(out.Size() == 1u);
    // A lone mesh draws as an instanced draw of one: its record from the instance table at set 1,
    // its slot in the draw offsets that set binds at the draw's own run (a dynamic offset, on the
    // device's storage alignment), and no vertex stream beside the mesh's; there is no per-object path.
    CHECK(out[0].instanceCount == 1u);
    CHECK(out[0].drawDynamic);
    CHECK(out[0].drawOffset % Max(16u, h.device.features.minStorageBufferOffsetAlignment) == 0u);
    CHECK_FALSE(out[0].vertexBuffer1.IsValid());

    // The capture frame: the main view, three runs of it, then six faces, each its own camera.
    constexpr u32 kFaces = 6;
    meshRenderer.SetCaptureFacePasses(kFaces);
    meshRenderer.PrepareFrame(1, 1);
    meshRenderer.UploadSkinning(Span<const ExtractedScene* const>(scenes, 1u), *h.encoder);
    out.Clear();
    for (u32 run = 0; run < 3; ++run)
    {
        meshRenderer.Resolve(ctx, Span<const DrawItem>{&item, 1}, out);
    }
    for (u32 face = 0; face < kFaces; ++face)
    {
        RenderRecordContext faceCtx{};
        faceCtx.viewProj = Float4x4::Translation(Float3{static_cast<f32>(face + 1), 0, 0});
        meshRenderer.Resolve(faceCtx, Span<const DrawItem>{&item, 1}, out);
    }
    CHECK(meshRenderer.ViewSlotsUsed() == 1u + kFaces);
    meshRenderer.FinishFrame();
    CHECK(out.Size() == 3u + kFaces); // every face drew
}

TEST_CASE("RenderData::kind says what an item is; the caster list never downcasts by renderer id")
{
    // The stamp: the base is Generic, MeshRenderData and everything derived from it is Mesh.
    CHECK(RenderData{}.kind == RenderDataKind::Generic);
    CHECK(MeshRenderData{}.kind == RenderDataKind::Mesh);
    CHECK(MultiMeshRenderData{}.kind == RenderDataKind::Mesh);
    CHECK(JunkRenderData{}.kind == RenderDataKind::Generic);

    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    // The external renderer registers first, so it, not the mesh renderer, holds id 0. That is
    // the terrain probe's shape (it registers terrain alone) and that of any embedding that adds
    // its own renderer before the built-in one.
    InertOpaqueRenderer external;
    RendererRegistry registry;
    registry.Register(&external);
    registry.Register(&meshRenderer);
    REQUIRE(external.RendererId() == 0u);
    REQUIRE(meshRenderer.RendererId() == 1u);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    // Two junk casters from the external renderer (id 0) and one skinned mesh caster (id 1).
    RefPtr<geometry::SkinnedMesh> skinned = MakeRef<geometry::SkinnedMesh>(DefaultAllocator());
    for (u32 i = 0; i < 3; ++i)
    {
        skinned->vertices.PushBack(geometry::StaticMeshVertex{
            Float3{static_cast<f32>(i), 0, 0}, Float3{0, 1, 0}, Float2{0, 0}, 0xFFFFFFFFu,
            Float3{1, 0, 0}});
        geometry::VertexSkinning vs{};
        vs.joints[0] = static_cast<u16>(i);
        vs.weights = Float4{1, 0, 0, 0};
        skinned->skinning.PushBack(vs);
    }
    skinned->indices.Resize(3);
    skinned->indices.AddTriangle(0, 1, 2);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    Array<Float4x4> palette;
    palette.Resize(8, Float4x4::Identity());

    ExtractedScene scene{DefaultAllocator()};
    for (int i = 0; i < 2; ++i)
    {
        JunkRenderData* junk = scene.Add<JunkRenderData>();
        junk->category = RenderCategories::Opaque;
        junk->rendererId = external.RendererId();
        junk->worldCenter = Float3{static_cast<f32>(i), 0, 0};
        junk->worldRadius = 1.0f;
    }
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = skinned.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;
    rd->rendererId = meshRenderer.RendererId();
    rd->boneMatrices = palette.Data();
    rd->boneCount = 8;
    rd->worldRadius = 1.0f;
    DirectionalShadow ds;
    ds.direction = Normalized(Float3{0.3f, -1.0f, 0.2f});
    ds.valid = true;
    scene.SetDirectionalShadow(ds);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();

    // All three are casters (base fields only); only the skinned mesh is an animated caster.
    // Gating on the renderer id would count the two junk casters as animated and miss the real one.
    CHECK(frame.ShadowCasterCount(&scene) == 3u);
    CHECK(frame.MovingShadowCasterCount(&scene) == 1u);
}

TEST_CASE("RenderFrame: a view's cascades draw only the casters whose shadow can reach it")
{
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    InertOpaqueRenderer external;
    RendererRegistry registry;
    registry.Register(&external);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    // The sun straight down over three casters: one in front of the camera, one 55 m behind it
    // (its shadow falls behind it too) and one far above anything a cascade carries a shadow from.
    ExtractedScene scene{DefaultAllocator()};
    const Float3 places[] = {Float3{0, 0, 0}, Float3{0, 0, 60}, Float3{0, 5000, 0}};
    for (const Float3& place : places)
    {
        JunkRenderData* caster = scene.Add<JunkRenderData>();
        caster->category = RenderCategories::Opaque;
        caster->rendererId = external.RendererId();
        caster->worldCenter = place;
        caster->worldRadius = 1.0f;
    }
    DirectionalShadow ds;
    ds.direction = Float3{0.0f, -1.0f, 0.0f};
    ds.valid = true;
    scene.SetDirectionalShadow(ds);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();

    // The scene's caster list keeps all three (another view, or a local light, may need them); this
    // view's cascades draw from the one whose shadow it can see.
    CHECK(frame.ShadowCasterCount(&scene) == 3u);
    const Span<const RenderFrame::ViewShadowDebug> info = frame.ViewShadowInfo();
    REQUIRE(info.Size() == 1u);
    CHECK(info[0].directional);
    CHECK(info[0].directionalCasters == 1u);
    // The scene lies within a few metres of the camera along its view: the nearer cascades hold it,
    // the furthest slices are past it and draw nothing.
    CHECK(info[0].cascadesWithReceivers >= 1u);
    CHECK(info[0].cascadesWithReceivers < ShadowCascades::kCount);

    // Turned to the sky from just above them, the view keeps none of the casters below it.
    camera.view = Float4x4::LookAtRH(Float3{0, 3, 0}, Float3{0, 4, 0}, Float3{0, 0, -1});
    frame.Begin(*h.encoder, 1);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();
    REQUIRE(frame.ViewShadowInfo().Size() == 1u);
    CHECK(frame.ViewShadowInfo()[0].directionalCasters == 0u);
}

namespace
{
    // An external Opaque renderer that notes each shadow pass it is asked to draw: whether the pass
    // clamps its casters' depth, and whether it is a cascade's (which follows its view's LOD, so it
    // carries the view) or a local light's tile (which carries none).
    class ClampRecordingRenderer final : public Renderer
    {
    public:
        struct Pass
        {
            bool cascade = false;
            bool clamp = false;
        };
        Array<Pass> passes;

        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override
        {
            static const RenderCategory kCats[] = {RenderCategories::Opaque};
            return Span<const RenderCategory>{kCats, 1};
        }
        void Resolve(const RenderRecordContext&, Span<const DrawItem>, Array<ResolvedDraw>&) override {}
        void ResolveDepthOnly(const RenderRecordContext& ctx, Span<const DrawItem>, Array<ResolvedDraw>&) override
        {
            if (!ctx.depthPrepass)
            {
                passes.PushBack(Pass{ctx.view != nullptr, ctx.clampShadowCasters});
            }
        }
    };
}

// Clamping a caster's depth onto the near plane suits a cascade: a tall caster toward the sun past
// it still shadows. A spot's shadow clamped too, and a lamp's own housing around its light landed on
// the near plane and shadowed the whole cone: a square under each post lamp in Lamplight.
TEST_CASE("RenderFrame: the sun's cascades clamp their casters' depth; a spot's shadow does not")
{
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    ClampRecordingRenderer recorder;
    RendererRegistry registry;
    registry.Register(&recorder);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    ExtractedScene scene{DefaultAllocator()};
    JunkRenderData* caster = scene.Add<JunkRenderData>();
    caster->category = RenderCategories::Opaque;
    caster->rendererId = recorder.RendererId();
    caster->worldCenter = Float3{0, 0, 0};
    caster->worldRadius = 1.0f;
    DirectionalShadow ds;
    ds.direction = Float3{0.0f, -1.0f, 0.0f};
    ds.valid = true;
    scene.SetDirectionalShadow(ds);
    LocalShadowCaster lamp;
    lamp.type = 2;
    lamp.positionWS = Float3{0, 3, 0};
    lamp.directionWS = Float3{0, -1, 0};
    lamp.range = 8.0f;
    lamp.outerAngle = 0.6f;
    scene.AddLocalShadowCaster(lamp);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 2, 6}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();

    u32 cascades = 0;
    u32 locals = 0;
    for (const ClampRecordingRenderer::Pass& pass : recorder.passes)
    {
        CHECK(pass.clamp == pass.cascade);
        (pass.cascade ? cascades : locals) += 1;
    }
    CHECK(cascades >= 1u);
    CHECK(locals == 1u);
}

TEST_CASE("RenderFrame: each cascade draws only the casters whose shadow lands on its slice")
{
    // A camera looking down -Z over 100 m (its far plane cuts the 300 m default shadow reach), the sun
    // straight down: its slices end near 12.8, 26.6, 46.4 and 100 m. A caster 5 m in front shadows
    // the first slice alone, one 65 m out the last alone: each is drawn into its own cascade, not
    // all four. (Before, every cascade whose box held a caster drew it.)
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    InertOpaqueRenderer external;
    RendererRegistry registry;
    registry.Register(&external);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    ExtractedScene scene{DefaultAllocator()};
    const Float3 places[] = {Float3{0, 0, 0}, Float3{0, 0, -60}};
    for (const Float3& place : places)
    {
        JunkRenderData* caster = scene.Add<JunkRenderData>();
        caster->category = RenderCategories::Opaque;
        caster->rendererId = external.RendererId();
        caster->worldCenter = place;
        caster->worldRadius = 1.0f;
    }
    DirectionalShadow ds;
    ds.direction = Float3{0.0f, -1.0f, 0.0f};
    ds.valid = true;
    scene.SetDirectionalShadow(ds);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    camera.farZ = 100.0f; // as a view's camera says it, the projection's far plane
    ViewSettings settings;
    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();

    const Span<const RenderFrame::ViewShadowDebug> info = frame.ViewShadowInfo();
    REQUIRE(info.Size() == 1u);
    CHECK(info[0].directionalCasters == 2u);
    CHECK(info[0].cascadeCasters[0] == 1u); // the near one
    CHECK(info[0].cascadeCasters[1] == 0u);
    CHECK(info[0].cascadeCasters[2] == 0u);
    CHECK(info[0].cascadeCasters[3] == 1u); // the far one
}

TEST_CASE("RenderFrame: a shadow ends at the ground's box, not its sphere")
{
    // A flat ground 200 m across (it casts nothing) and a grass tuft on it about 40 m ahead of a
    // camera looking down over it, the sun shining away from the camera. The ground's sphere reaches
    // 141 m below it; its box, 0.1 m. Swept to the sphere's bottom, the tuft's shadow would run some
    // 230 m along the light, deep into the furthest cascade; to the box's, it stays in its own slice.
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    InertOpaqueRenderer external;
    RendererRegistry registry;
    registry.Register(&external);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    const Float3 eye{0.0f, 30.0f, 0.0f};
    const Float3 forward = Normalized(Float3{0.0f, -0.563f, -0.826f});
    ExtractedScene scene{DefaultAllocator()};
    JunkRenderData* ground = scene.Add<JunkRenderData>();
    ground->category = RenderCategories::Opaque;
    ground->rendererId = external.RendererId();
    ground->castShadows = false;
    ground->worldCenter = Float3{0.0f, 0.0f, 0.0f};
    ground->worldRadius = Length(Float3{100.0f, 0.1f, 100.0f});
    ground->worldBounds = AABB{Float3{-100.0f, -0.1f, -100.0f}, Float3{100.0f, 0.1f, 100.0f}};
    Float3 tuft = eye + forward * 35.0f;
    tuft.y = 0.5f;
    JunkRenderData* grass = scene.Add<JunkRenderData>();
    grass->category = RenderCategories::Opaque;
    grass->rendererId = external.RendererId();
    grass->worldCenter = tuft;
    grass->worldRadius = 0.5f;
    DirectionalShadow ds;
    ds.direction = Normalized(Float3{-0.55f, -0.62f, -0.56f});
    ds.valid = true;
    scene.SetDirectionalShadow(ds);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(eye, eye + forward, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 200.0f);
    camera.farZ = 200.0f;
    camera.position = eye;
    ViewSettings settings;
    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();

    const Span<const RenderFrame::ViewShadowDebug> info = frame.ViewShadowInfo();
    REQUIRE(info.Size() == 1u);
    CHECK(info[0].directionalCasters == 1u);
    CHECK(info[0].cascadeCasters[1] == 1u); // its slice: about 40 m out
    CHECK(info[0].cascadeCasters[3] == 0u); // not the furthest
}

TEST_CASE("RenderFrame: a caster that moves, appears or goes counts as moving for cached shadows")
{
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    InertOpaqueRenderer external;
    RendererRegistry registry;
    registry.Register(&external);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    // A door and a wall (plain casters, no bones) by a torch whose shadow is cached.
    ExtractedScene scene{DefaultAllocator()};
    JunkRenderData* door = scene.Add<JunkRenderData>();
    JunkRenderData* wall = scene.Add<JunkRenderData>();
    u64 id = 7;
    JunkRenderData* both[] = {door, wall};
    for (JunkRenderData* d : both)
    {
        d->category = RenderCategories::Opaque;
        d->rendererId = external.RendererId();
        d->worldRadius = 1.0f;
        d->entityId = id++;
    }
    wall->worldCenter = Float3{3.0f, 1.5f, 0.0f};
    LocalShadowCaster torch;
    torch.type = 1;
    torch.positionWS = Float3{1.0f, 1.5f, 1.0f};
    torch.range = 6.0f;
    torch.isStatic = true;
    scene.AddLocalShadowCaster(torch);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    const auto render = [&]()
    {
        ViewSettings settings;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
        frame.End();
        return frame.MovingShadowCasterCount(&scene);
    };

    CHECK(render() == 2u); // both new to the cache
    CHECK(render() == 0u); // still
    door->worldCenter = Float3{0.5f, 1.0f, 0.5f}; // the door swings
    CHECK(render() == 1u);
    CHECK(render() == 0u); // and stops
    door->castShadows = false; // gone from the casters
    CHECK(render() == 1u);
    CHECK(render() == 0u);
}

TEST_CASE("RenderFrame batches same-mesh-same-material draws into an instanced draw")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();

    // Eight cubes, one shared mesh and material, distinct world and color: one instanced batch.
    ExtractedScene scene{DefaultAllocator()};
    for (int n = 0; n < 8; ++n)
    {
        MeshRenderData* rd = scene.Add<MeshRenderData>();
        rd->world = Float4x4::Identity();
        rd->worldCenter = Float3{static_cast<f32>(n), 0, 0};
        rd->color = Color{static_cast<f32>(n) / 8.0f, 0.5f, 0.5f, 1.0f};
        rd->mesh = cube.Get();
        rd->material = material.Get();
        rd->category = RenderCategories::Opaque;
    }

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 20}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;

    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.End();

    // The instanced permutation shares a pipeline across all eight draws.
    CHECK(psoCache.Size() >= 1);
}

TEST_CASE("RenderFrame keeps instances apart whose per-slot materials differ beyond the first")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> body = materials::MaterialBuilder(u8"body").Shader(u8"forward").Build();
    RefPtr<materials::Material> red = materials::MaterialBuilder(u8"red").Shader(u8"forward").Build();
    RefPtr<materials::Material> blue = materials::MaterialBuilder(u8"blue").Shader(u8"forward").Build();
    const RefPtr<materials::Material> redSlots[2] = {body, red};
    const RefPtr<materials::Material> blueSlots[2] = {body, blue};
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 20}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    // Draw calls of a frame of eight cubes: one mesh, slot 0 shared, slot 1 red or blue per cube.
    const auto drawsOf = [&](bool mixed)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (int n = 0; n < 8; ++n)
        {
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Translation(Float3{static_cast<f32>(n) - 4.0f, 0, 0});
            rd->worldCenter = Float3{static_cast<f32>(n) - 4.0f, 0, 0};
            rd->mesh = cube.Get();
            rd->material = body.Get();
            rd->submeshMaterials = (mixed && (n % 2) == 1) ? blueSlots : redSlots;
            rd->submeshMaterialCount = 2;
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material, rd->submeshMaterials, rd->submeshMaterialCount);
            rd->category = RenderCategories::Opaque;
        }
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return h.device.Counters().draws - before;
    };
    const u64 alike = drawsOf(false);
    const u64 mixed = drawsOf(true);
    CHECK(alike > 0u);
    CHECK(mixed > alike); // the blue-slotted cubes draw in a run of their own, not with the red ones'
}

TEST_CASE("RenderFrame: a shadow joins casters whose materials differ but draw alike in depth")
{
    // Eight cubes of one mesh, each with a material of its own that differs by its constants alone.
    // Every pass draws them as it does eight of one material: the prepass and a shadow cascade bind
    // no material for a plain opaque mesh, and the forward reads each one's constants from the
    // material table. Drawn by a shader that does not (its material's buffer is its own), the forward
    // draws them apart, and so does the prepass, whose ranges it reuses; the cascades still join them.
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    Array<RefPtr<materials::Material>> own(DefaultAllocator());
    Array<RefPtr<materials::Material>> bound(DefaultAllocator());
    RegisterBufferShader(shaderSystem);
    for (int n = 0; n < 8; ++n)
    {
        const Float4 color{static_cast<f32>(n) / 8.0f, 0.5f, 0.5f, 1.0f};
        own.PushBack(materials::CreatePBR(u8"own", color));
        bound.PushBack(materials::CreatePBR(u8"bound", color, 0.0f, 0.5f, kBufferShader));
    }
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 4, 12}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    const auto drawsOf = [&](const Array<RefPtr<materials::Material>>& from, bool distinct, bool sun)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (int n = 0; n < 8; ++n)
        {
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Translation(Float3{static_cast<f32>(n) - 4.0f, 0, 0});
            rd->worldCenter = Float3{static_cast<f32>(n) - 4.0f, 0, 0};
            rd->worldRadius = 1.0f;
            rd->mesh = cube.Get();
            rd->material = from[distinct ? static_cast<usize>(n) : 0u].Get();
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material, nullptr, 0);
            rd->category = rd->material->pipeline.blendMode == materials::BlendMode::Masked ? RenderCategories::Masked
                                                                                            : RenderCategories::Opaque;
        }
        if (sun)
        {
            DirectionalShadow ds;
            ds.direction = Normalized(Float3{0.3f, -1.0f, 0.2f});
            ds.valid = true;
            scene.SetDirectionalShadow(ds);
        }
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, frameIndex++ % 2);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return h.device.Counters().draws - before;
    };
    const u64 shared = drawsOf(own, false, false);
    CHECK(drawsOf(own, true, false) == shared);
    CHECK(drawsOf(own, true, true) == drawsOf(own, false, true));
    CHECK(drawsOf(own, false, true) > shared); // the sun's cascades do draw

    CHECK(drawsOf(bound, false, false) == shared);
    const u64 extraWithout = drawsOf(bound, true, false) - drawsOf(bound, false, false);
    const u64 extraWith = drawsOf(bound, true, true) - drawsOf(bound, false, true);
    CHECK(extraWithout > 0u); // the forward and its prepass draw each material apart
    CHECK(extraWith == extraWithout);

    // Cut-outs, each with a threshold of its own, join in the cascades as well from the table, and
    // draw apart there from their own buffers.
    Array<RefPtr<materials::Material>> cut(DefaultAllocator());
    Array<RefPtr<materials::Material>> cutBound(DefaultAllocator());
    for (int n = 0; n < 8; ++n)
    {
        constexpr bool kTables[] = {true, false};
        for (const bool table : kTables)
        {
            RefPtr<materials::Material> made =
                materials::CreatePBR(u8"cut", Float4{1, 1, 1, 1}, 0.0f, 0.5f, table ? StringView(u8"forward") : StringView(kBufferShader));
            made->pipeline.blendMode = materials::BlendMode::Masked;
            made->SetDefaultFloat(u8"AlphaCutoff", 0.1f * static_cast<f32>(n + 1));
            (table ? cut : cutBound).PushBack(made);
        }
    }
    CHECK(drawsOf(cut, false, true) > drawsOf(cut, false, false)); // the cascades draw them
    CHECK(drawsOf(cut, true, false) == drawsOf(cut, false, false));
    CHECK(drawsOf(cut, true, true) == drawsOf(cut, false, true));
    const u64 cutWithout = drawsOf(cutBound, true, false) - drawsOf(cutBound, false, false);
    const u64 cutWith = drawsOf(cutBound, true, true) - drawsOf(cutBound, false, true);
    CHECK(cutWith > cutWithout);
}

TEST_CASE("RenderFrame: a mesh scene's depth-like passes join objects whose materials differ but draw alike")
{
    // As for items, from a retained mesh scene: one draw a pass where the shader reads the material
    // table. Where it binds its material's buffer the cubes draw apart in the forward, and as one in
    // the prepass and the shadow: the extra a material each costs is the same with the sun's shadow
    // as without, and less than a draw a cube for each pass. An object's overrides are constants
    // too: each object with its own still draws with the rest.
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    Array<RefPtr<materials::Material>> own(DefaultAllocator());
    Array<RefPtr<materials::Material>> bound(DefaultAllocator());
    Array<MaterialPropertyOverride> overrides[8] = {
        Array<MaterialPropertyOverride>(DefaultAllocator()), Array<MaterialPropertyOverride>(DefaultAllocator()),
        Array<MaterialPropertyOverride>(DefaultAllocator()), Array<MaterialPropertyOverride>(DefaultAllocator()),
        Array<MaterialPropertyOverride>(DefaultAllocator()), Array<MaterialPropertyOverride>(DefaultAllocator()),
        Array<MaterialPropertyOverride>(DefaultAllocator()), Array<MaterialPropertyOverride>(DefaultAllocator())};
    RegisterBufferShader(shaderSystem);
    for (int n = 0; n < 8; ++n)
    {
        const Float4 color{static_cast<f32>(n) / 8.0f, 0.5f, 0.5f, 1.0f};
        own.PushBack(materials::CreatePBR(u8"own", color));
        bound.PushBack(materials::CreatePBR(u8"bound", color, 0.0f, 0.5f, kBufferShader));
        MaterialPropertyOverride roughness;
        roughness.name = String(u8"Roughness");
        roughness.value.x = 0.125f * static_cast<f32>(n);
        overrides[n].PushBack(roughness);
    }
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 4, 12}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    const auto drawsOf = [&](const Array<RefPtr<materials::Material>>& from, bool distinct, bool sun, bool overridden = false)
    {
        MeshScene meshes{DefaultAllocator()};
        materials::Material* slots[8] = {};
        for (int n = 0; n < 8; ++n)
        {
            slots[n] = from[distinct ? static_cast<usize>(n) : 0u].Get();
            MeshObjectDescription description;
            description.mesh = cube.Get();
            description.materials = Span<materials::Material* const>{&slots[n], 1};
            description.entityId = static_cast<u64>(n) + 1u;
            if (overridden)
            {
                description.overrides = overrides[n].AsSpan();
                description.overrideVersion = 1;
            }
            const Float4x4 world = Float4x4::Translation(Float3{static_cast<f32>(n) - 4.0f, 0, 0});
            (void)meshes.Add(description, world, cube->bounds);
        }
        ExtractedScene scene{DefaultAllocator()};
        if (sun)
        {
            DirectionalShadow ds;
            ds.direction = Normalized(Float3{0.3f, -1.0f, 0.2f});
            ds.valid = true;
            scene.SetDirectionalShadow(ds);
        }
        u64 draws = 0;
        for (u32 f = 0; f < 2; ++f) // the first frame uploads the scene; the second is measured
        {
            meshes.BeginFrame();
            const u64 before = h.device.Counters().draws;
            frame.Begin(*h.encoder, frameIndex++ % 2);
            RenderView* view = frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
            REQUIRE(view != nullptr);
            view->SetMeshScene(&meshes);
            frame.End();
            draws = h.device.Counters().draws - before;
        }
        return draws;
    };
    const u64 shared = drawsOf(own, false, false);
    CHECK(shared > 0u);
    CHECK(drawsOf(own, true, false) == shared);
    CHECK(drawsOf(own, true, true) == drawsOf(own, false, true));
    CHECK(drawsOf(own, false, true) > shared); // the sun's cascades do draw
    CHECK(drawsOf(own, false, false, /*overridden*/ true) == shared);

    CHECK(drawsOf(bound, false, false) == shared);
    const u64 extraWithout = drawsOf(bound, true, false) - shared;
    const u64 extraWith = drawsOf(bound, true, true) - drawsOf(bound, false, true);
    CHECK(extraWithout > 0u);      // the forward draws each material apart
    CHECK(extraWithout < 2u * 7u); // the prepass joins them: a forward's extra alone
    CHECK(extraWith == extraWithout);

    // Cut-outs, each with a threshold of its own, are one draw a pass too.
    Array<RefPtr<materials::Material>> cut(DefaultAllocator());
    for (int n = 0; n < 8; ++n)
    {
        RefPtr<materials::Material> made = materials::CreatePBR(u8"cut", Float4{1, 1, 1, 1});
        made->pipeline.blendMode = materials::BlendMode::Masked;
        made->SetDefaultFloat(u8"AlphaCutoff", 0.1f * static_cast<f32>(n + 1));
        cut.PushBack(made);
    }
    CHECK(drawsOf(cut, false, true) > drawsOf(cut, false, false)); // the cascades draw them
    CHECK(drawsOf(cut, true, true) == drawsOf(cut, false, true));
}

TEST_CASE("MeshRenderer: a drawn material's constants are in the material table, and go with the material")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2);
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 4, 12}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    u32 frameIndex = 0;
    const auto draw = [&](Span<materials::Material* const> drawn)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (materials::Material* material : drawn)
        {
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->mesh = cube.Get();
            rd->material = material;
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material, nullptr, 0);
            rd->category = RenderCategories::Opaque;
        }
        frame.Begin(*h.encoder, frameIndex++ % 2);
        frame.AddView(scene, camera, ViewSettings{}, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
    };
    const MaterialTable& table = meshRenderer.Materials();
    // Roughness is the second scalar after the colour (forward.ps.hlsl): the second row's y.
    const auto holds = [&](f32 roughness)
    {
        for (u32 row = 0; row < table.RowCount(); ++row)
        {
            if (table.Row(row).y == roughness)
            {
                return true;
            }
        }
        return false;
    };
    RefPtr<materials::Material> first = materials::CreatePBR(u8"first", Float4{1, 1, 1, 1}, 0.0f, 0.25f);
    RefPtr<materials::Material> second = materials::CreatePBR(u8"second", Float4{1, 1, 1, 1}, 0.0f, 0.75f);
    materials::Material* both[] = {first.Get(), second.Get()};
    draw(Span<materials::Material* const>{both, 2});
    CHECK(holds(0.25f));
    CHECK(holds(0.75f));
    const u32 rows = table.RowCount();
    CHECK(rows == 2u * MaterialTable::RowsFor(first->UniformDataSize()));
    CHECK(materialSystem.TextureGroupCount() == 1u); // neither has textures of its own

    draw(Span<materials::Material* const>{both, 2});
    CHECK(table.FrameStats().written == 0u); // nothing changed, so nothing goes up again

    // A material let go gives its rows to the next one drawn.
    materials::Material* kept[] = {first.Get()};
    second.Reset();
    RefPtr<materials::Material> third = materials::CreatePBR(u8"third", Float4{1, 1, 1, 1}, 0.0f, 0.5f);
    draw(Span<materials::Material* const>{kept, 1});
    materials::Material* next[] = {first.Get(), third.Get()};
    draw(Span<materials::Material* const>{next, 2});
    CHECK(holds(0.25f));
    CHECK(holds(0.5f));
    CHECK_FALSE(holds(0.75f));
    CHECK(table.RowCount() == rows);
}

TEST_CASE("MeshRenderer: materials that sway by their own wind draw together, its values before their constants")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2);
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const shaders::ShaderEffect* wind = shaderSystem.EffectForFlag(shaders::ShaderFlags::Wind);
    REQUIRE(wind != nullptr);
    RegisterBufferShader(shaderSystem);
    const auto card = [&](int n, StringView shader)
    {
        RefPtr<materials::Material> made =
            materials::CreatePBR(u8"card", Float4{1, 1, 1, 1}, 0.0f, 0.2f * static_cast<f32>(n + 1), shader);
        made->AddEffectGroup(*wind);
        made->SetDefaultFloat(u8"Wind.Strength", 0.5f + static_cast<f32>(n));
        made->SetDefaultFloat(u8"Wind.Speed", 3.0f);
        return made;
    };
    RefPtr<materials::Material> cards[4];
    RefPtr<materials::Material> bound[4];
    for (int n = 0; n < 4; ++n)
    {
        cards[n] = card(n, u8"forward");
        bound[n] = card(n, kBufferShader);
    }
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 4, 12}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    const auto drawsOf = [&](RefPtr<materials::Material>(&from)[4], bool distinct)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (int n = 0; n < 4; ++n)
        {
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Translation(Float3{static_cast<f32>(n) * 1.5f - 2.0f, 0, 0});
            rd->worldCenter = Float3{static_cast<f32>(n) * 1.5f - 2.0f, 0, 0};
            rd->worldRadius = 1.0f;
            rd->mesh = cube.Get();
            rd->material = from[distinct ? n : 0].Get();
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material, nullptr, 0);
            rd->category = RenderCategories::Opaque;
        }
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, frameIndex++ % 2);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return h.device.Counters().draws - before;
    };
    // The depth prepass and the forward read each one's wind from the table, so the four draw as one
    // does; from their own buffers they draw apart in both.
    const u64 alike = drawsOf(cards, false);
    CHECK(alike > 0u);
    CHECK(drawsOf(cards, true) == alike);
    CHECK(drawsOf(bound, true) == drawsOf(bound, false) + 6u);

    // Each one's wind is the row before its constants, whose second row holds its roughness.
    const MaterialTable& table = meshRenderer.Materials();
    for (int n = 0; n < 4; ++n)
    {
        bool found = false;
        for (u32 row = 0; row + 2u < table.RowCount() && !found; ++row)
        {
            found = table.Row(row).x == 0.5f + static_cast<f32>(n) && table.Row(row).y == 3.0f &&
                    table.Row(row + 2u).y == 0.2f * static_cast<f32>(n + 1);
        }
        CHECK(found);
    }
}

TEST_CASE("GpuTableDrawOffsets: a material's row and the fade share a lane without touching")
{
    constexpr u32 rowMask = GpuTableDrawOffsets::kMaxRows - 1u;
    CHECK(GpuTableDrawOffsets::Pack(5u, 0.0f) == 5u); // solid stays exactly 0
    const u32 last = GpuTableDrawOffsets::Pack(rowMask, 1.0f);
    CHECK((last & rowMask) == rowMask);
    CHECK((last >> GpuTableDrawOffsets::kRowBits) == GpuTableDrawOffsets::kFadeSteps);
    const u32 half = GpuTableDrawOffsets::Pack(7u, 0.5f);
    CHECK((half & rowMask) == 7u);
    CHECK(Abs(static_cast<f32>(half >> GpuTableDrawOffsets::kRowBits) / static_cast<f32>(GpuTableDrawOffsets::kFadeSteps) -
              0.5f) < 0.001f);
}

TEST_CASE("RenderFrame keeps skinned and unskinned instances of one mesh in runs of their own")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    const Float4x4 pose[1] = {Float4x4::Identity()};
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 20}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    const auto drawsOf = [&](bool mixed)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (int n = 0; n < 8; ++n)
        {
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Translation(Float3{static_cast<f32>(n) - 4.0f, 0, 0});
            rd->worldCenter = Float3{static_cast<f32>(n) - 4.0f, 0, 0};
            rd->mesh = cube.Get();
            rd->material = material.Get();
            const bool skinned = mixed && n >= 4;
            rd->boneMatrices = skinned ? pose : nullptr;
            rd->boneCount = skinned ? 1u : 0u;
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material) ^ (skinned ? 1u : 0u);
            rd->category = RenderCategories::Opaque;
        }
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return h.device.Counters().draws - before;
    };
    const u64 alike = drawsOf(false);
    const u64 mixed = drawsOf(true);
    CHECK(alike > 0u);
    CHECK(mixed > alike); // the posed half draws in a run of its own
}

TEST_CASE("RenderFrame: cut-outs join in a shadow skinned, and slot by slot on a mesh of two materials")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    constexpr u32 kCount = 6;
    // A mesh of two submeshes, a slot each, and a skinned triangle.
    RefPtr<geometry::StaticMesh> pair = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    REQUIRE(pair->subMeshes.Size() == 1u);
    const i32 half = pair->subMeshes[0].indexCount / 2;
    geometry::SubMesh second = pair->subMeshes[0];
    pair->subMeshes[0].indexCount = half;
    second.startIndex += half;
    second.indexCount = half;
    second.materialIndex = 1;
    pair->subMeshes.PushBack(second);
    RefPtr<geometry::SkinnedMesh> skinned = MakeRef<geometry::SkinnedMesh>(DefaultAllocator());
    for (u32 i = 0; i < 3; ++i)
    {
        skinned->vertices.PushBack(geometry::StaticMeshVertex{Float3{static_cast<f32>(i), 0, 0}, Float3{0, 1, 0},
                                                              Float2{0, 0}, 0xFFFFFFFFu, Float3{1, 0, 0}});
        geometry::VertexSkinning weights{};
        weights.weights = Float4{1, 0, 0, 0};
        skinned->skinning.PushBack(weights);
    }
    skinned->indices.Resize(3);
    skinned->indices.AddTriangle(0, 1, 2);
    const Float4x4 poses[kCount] = {Float4x4::Identity(), Float4x4::Identity(), Float4x4::Identity(),
                                    Float4x4::Identity(), Float4x4::Identity(), Float4x4::Identity()};

    // Slot materials of each object's own: thresholds that differ, over the same textures.
    RefPtr<materials::Material> slots[kCount][2];
    for (u32 n = 0; n < kCount; ++n)
    {
        for (u32 s = 0; s < 2; ++s)
        {
            slots[n][s] = materials::CreatePBR(u8"cut", Float4{1, 1, 1, 1});
            slots[n][s]->pipeline.blendMode = materials::BlendMode::Masked;
            slots[n][s]->SetDefaultFloat(u8"AlphaCutoff", 0.1f * static_cast<f32>(n + 1) + 0.05f * static_cast<f32>(s));
        }
    }
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 4, 12}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    const auto drawsOf = [&](bool posed, bool distinct, bool sun)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (u32 n = 0; n < kCount; ++n)
        {
            const RefPtr<materials::Material>* own = slots[distinct ? n : 0u];
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Translation(Float3{static_cast<f32>(n) - 3.0f, 0, 0});
            rd->worldCenter = Float3{static_cast<f32>(n) - 3.0f, 0, 0};
            rd->worldRadius = 1.0f;
            rd->mesh = posed ? static_cast<geometry::StaticMesh*>(skinned.Get()) : pair.Get();
            rd->material = own[0].Get();
            if (posed)
            {
                rd->boneMatrices = &poses[n];
                rd->boneCount = 1;
            }
            else
            {
                rd->submeshMaterials = own;
                rd->submeshMaterialCount = 2;
            }
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material, rd->submeshMaterials, rd->submeshMaterialCount);
            rd->category = RenderCategories::Masked;
        }
        if (sun)
        {
            DirectionalShadow ds;
            ds.direction = Normalized(Float3{0.3f, -1.0f, 0.2f});
            ds.valid = true;
            scene.SetDirectionalShadow(ds);
        }
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, frameIndex++ % 2);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return h.device.Counters().draws - before;
    };
    for (u32 kind = 0; kind < 2; ++kind)
    {
        const bool posed = kind == 1;
        CAPTURE(posed);
        const u64 alike = drawsOf(posed, false, true);
        CHECK(alike > drawsOf(posed, false, false)); // the cascades draw them
        CHECK(drawsOf(posed, true, true) == alike);
    }
}

TEST_CASE("RenderFrame: transparent meshes that are neighbours in depth draw together, and no others")
{
    // Blended draws are seen in their order, farthest first. Two whose materials differ only by
    // values are one draw when nothing is sorted between them, and draws apart when something is.
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2);
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const auto glass = [](f32 red, materials::CullModeConfig cull)
    {
        return materials::MaterialBuilder(u8"glass").Shader(u8"forward").Color(u8"BaseColor", Float4{red, 1, 1, 0.5f})
            .Transparent().Cull(cull).Build();
    };
    constexpr materials::CullModeConfig kBack = materials::CullModeConfig::Back;
    RefPtr<materials::Material> a = glass(0.2f, kBack);
    RefPtr<materials::Material> b = glass(0.4f, kBack);
    RefPtr<materials::Material> c = glass(0.6f, kBack);
    RefPtr<materials::Material> twoSided = glass(0.2f, materials::CullModeConfig::None);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    // Nearest first, so the order drawn is the list's reversed.
    const auto drawsOf = [&](std::initializer_list<materials::Material*> panes)
    {
        ExtractedScene scene{DefaultAllocator()};
        f32 z = 0.0f;
        for (materials::Material* material : panes)
        {
            MeshRenderData* pane = scene.Add<MeshRenderData>();
            pane->world = Float4x4::Translation(Float3{0, 0, z});
            pane->worldCenter = Float3{0, 0, z};
            pane->worldRadius = 1.0f;
            pane->mesh = cube.Get();
            pane->material = material;
            pane->sortBatchKey = BatchKey(cube.Get(), material);
            pane->category = RenderCategories::Transparent;
            z -= 2.0f;
        }
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, frameIndex++ % 2);
        REQUIRE(frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256) != nullptr);
        frame.End();
        return h.device.Counters().draws - before;
    };
    const u64 none = drawsOf({});
    const u64 one = drawsOf({a.Get()}) - none;
    CHECK(one == 1u);
    CHECK(drawsOf({a.Get(), b.Get(), c.Get()}) - none == one);
    CHECK(drawsOf({a.Get(), b.Get(), twoSided.Get()}) - none == 2u * one);
    CHECK(drawsOf({a.Get(), twoSided.Get(), b.Get()}) - none == 3u * one);
}

TEST_CASE("RenderFrame: a mesh scene's batches share draws only where theirs would be the same")
{
    // A pass resolves the first batch of a kind and adds the others' instances to its draws. A mesh of
    // two cut-out slots casts whole when both are one material and slot by slot when they are not; a
    // two-sided material, or a swaying one, is another kind again. Each scene of several draws what
    // its batches draw alone, less the draws they truly share.
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);
    RefPtr<geometry::StaticMesh> pair = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    geometry::SubMesh second = pair->subMeshes[0];
    pair->subMeshes[0].indexCount /= 2;
    second.startIndex += pair->subMeshes[0].indexCount;
    second.indexCount -= pair->subMeshes[0].indexCount;
    second.materialIndex = 1;
    pair->subMeshes.PushBack(second);
    const shaders::ShaderEffect* wind = shaderSystem.EffectForFlag(shaders::ShaderFlags::Wind);
    REQUIRE(wind != nullptr);
    const auto cut = [&](f32 cutoff, bool sways)
    {
        RefPtr<materials::Material> made = materials::CreatePBR(u8"cut", Float4{1, 1, 1, 1});
        made->AddEffectGroup(*wind);
        made->pipeline.blendMode = materials::BlendMode::Masked;
        made->SetDefaultFloat(u8"AlphaCutoff", cutoff);
        made->SetDefaultFloat(u8"Wind.Strength", sways ? 1.0f : 0.0f);
        return made;
    };
    RefPtr<materials::Material> a = cut(0.2f, false);
    RefPtr<materials::Material> b = cut(0.4f, false);
    RefPtr<materials::Material> c = cut(0.6f, false);
    RefPtr<materials::Material> d = cut(0.8f, false);
    RefPtr<materials::Material> sways = cut(0.2f, true);
    RefPtr<materials::Material> twoSided = cut(0.2f, false);
    twoSided->pipeline.cullMode = materials::CullModeConfig::None;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 4, 12}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    struct Slots
    {
        materials::Material* of[2];
    };
    const auto drawsOf = [&](Span<const Slots> objects)
    {
        MeshScene meshes{DefaultAllocator()};
        for (usize n = 0; n < objects.Size(); ++n)
        {
            MeshObjectDescription description;
            description.mesh = pair.Get();
            description.materials = Span<materials::Material* const>{objects[n].of, 2};
            description.category = RenderCategories::Masked;
            description.entityId = n + 1u;
            (void)meshes.Add(description, Float4x4::Translation(Float3{static_cast<f32>(n) * 1.5f - 1.0f, 0, 0}), pair->bounds);
        }
        ExtractedScene scene{DefaultAllocator()};
        DirectionalShadow ds;
        ds.direction = Normalized(Float3{0.3f, -1.0f, 0.2f});
        ds.valid = true;
        scene.SetDirectionalShadow(ds);
        u64 draws = 0;
        for (u32 f = 0; f < 2; ++f) // the first frame uploads the scene; the second is measured
        {
            meshes.BeginFrame();
            const u64 before = h.device.Counters().draws;
            frame.Begin(*h.encoder, frameIndex++ % 2);
            RenderView* view = frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
            REQUIRE(view != nullptr);
            view->SetMeshScene(&meshes);
            frame.End();
            draws = h.device.Counters().draws - before;
        }
        return draws;
    };
    const u64 none = drawsOf({});
    const auto alone = [&](materials::Material* first, materials::Material* other)
    {
        const Slots one[] = {{{first, other}}};
        return drawsOf(Span<const Slots>{one, 1}) - none;
    };
    const auto together = [&](materials::Material* a0, materials::Material* a1, materials::Material* b0, materials::Material* b1)
    {
        const Slots two[] = {{{a0, a1}}, {{b0, b1}}};
        return drawsOf(Span<const Slots>{two, 2}) - none;
    };
    const u64 whole = alone(a.Get(), a.Get());
    const u64 split = alone(a.Get(), b.Get());
    CHECK(whole > 0u);
    CHECK(split > whole); // slot by slot in the cascades

    CHECK(together(a.Get(), b.Get(), c.Get(), d.Get()) == split); // one kind: the same draws
    CHECK(together(a.Get(), a.Get(), c.Get(), c.Get()) == whole);
    // Whichever comes first, one is cast whole and the other by its slots; the forward shares its two.
    const u64 forward = 2u;
    CHECK(together(a.Get(), a.Get(), c.Get(), d.Get()) == whole + split - forward);
    CHECK(together(c.Get(), d.Get(), a.Get(), a.Get()) == whole + split - forward);
    // Other pipelines: nothing is shared.
    CHECK(together(a.Get(), b.Get(), twoSided.Get(), twoSided.Get()) == split + alone(twoSided.Get(), twoSided.Get()));
    CHECK(together(a.Get(), b.Get(), sways.Get(), sways.Get()) == split + alone(sways.Get(), sways.Get()));
}

TEST_CASE("RenderFrame: every submesh of a LOD chain under one material draws")
{
    // Each submesh of a level is a draw with records of its own in the forward, each set of them on
    // the storage alignment: the frame's records must hold them all, or the draws past the end are
    // dropped. One instance, as a larger batch fits in the room its alignment leaves.
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2);
    constexpr u32 kSubmeshes = 40;
    const auto chain = [](u32 submeshes)
    {
        RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
        mesh->subMeshes.Clear();
        for (u32 i = 0; i < submeshes; ++i)
        {
            geometry::SubMesh sub; // a range no other has, or their draws would join
            sub.startIndex = static_cast<i32>(3u * (i % 6u));
            sub.indexCount = static_cast<i32>(3u * (1u + i / 6u));
            mesh->subMeshes.PushBack(sub);
        }
        mesh->lodCount = 2;
        mesh->lodCoverage.PushBack(1.0f);
        mesh->lodCoverage.PushBack(0.0f); // never: level 0 draws
        for (const geometry::SubMesh& sub : mesh->subMeshes)
        {
            mesh->lodSubMeshes.PushBack(sub);
        }
        return mesh;
    };
    RefPtr<geometry::StaticMesh> one = chain(1);
    RefPtr<geometry::StaticMesh> many = chain(kSubmeshes);
    RefPtr<materials::Material> material = materials::CreatePBR(u8"lit", Float4{1, 1, 1, 1});
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 20}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    u32 frameIndex = 0;
    const auto drawsOf = [&](geometry::StaticMesh& mesh)
    {
        ExtractedScene scene{DefaultAllocator()};
        MeshRenderData* rd = scene.Add<MeshRenderData>();
        rd->world = Float4x4::Identity();
        rd->worldRadius = 1.0f;
        rd->mesh = &mesh;
        rd->material = material.Get();
        rd->sortBatchKey = BatchKey(rd->mesh, rd->material);
        rd->category = RenderCategories::Opaque;
        const u64 before = h.device.Counters().draws;
        frame.Begin(*h.encoder, frameIndex++ % 2);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return h.device.Counters().draws - before;
    };
    const u64 single = drawsOf(*one);
    // The prepass and the forward each draw every submesh.
    CHECK(drawsOf(*many) == single + 2u * (kSubmeshes - 1u));
}

TEST_CASE("RenderFrame gives a two-sided material's depth pass its own faces, not the back-culled default")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> solid = materials::MaterialBuilder(u8"solid").Shader(u8"forward").Build();
    RefPtr<materials::Material> card = materials::MaterialBuilder(u8"card").Shader(u8"forward").DoubleSided().Build();
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 20}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    const auto render = [&](bool withCard)
    {
        ExtractedScene scene{DefaultAllocator()};
        for (int n = 0; n < (withCard ? 2 : 1); ++n)
        {
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Translation(Float3{static_cast<f32>(n) * 2.0f, 0, 0});
            rd->worldCenter = Float3{static_cast<f32>(n) * 2.0f, 0, 0};
            rd->mesh = cube.Get();
            rd->material = n == 0 ? solid.Get() : card.Get();
            rd->sortBatchKey = BatchKey(rd->mesh, rd->material);
            rd->category = RenderCategories::Opaque;
        }
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
        frame.End();
        return psoCache.Size();
    };
    const usize solidOnly = render(false);
    const usize withCard = render(true);
    // The card's forward pipeline, and its prepass one: the prepass was the solid one's (culled
    // back) before, so the card added only one.
    CHECK(withCard >= solidOnly + 2u);
}

TEST_CASE("RenderFrame parallel emit: many distinct draws fan out across the job system")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    InitGlobalJobSystem(4);
    {
        shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
        WireEngineShaders(shaderSystem);
        materials::PipelineStateCache psoCache(shaderSystem, h.device);
        materials::MaterialSystem materialSystem;
        REQUIRE(materialSystem.Initialize(h.device).IsOk());
        MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                                  /*framesInFlight*/ 2);
        REQUIRE(meshRenderer.Initialize().IsOk());
        RendererRegistry registry;
        registry.Register(&meshRenderer);
        RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

        // 300 distinct materials (one shared mesh) make 300 singleton draws (no batching), over
        // the parallel-emit threshold, so emission fans out across the job system's worker pools.
        RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
        Array<RefPtr<materials::Material>> mats; // keep the materials alive for the frame
        ExtractedScene scene{DefaultAllocator()};
        for (int n = 0; n < 300; ++n)
        {
            RefPtr<materials::Material> m =
                materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
            mats.PushBack(m);
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Identity();
            rd->worldCenter = Float3{static_cast<f32>(n), 0, 0};
            rd->mesh = cube.Get();
            rd->material = m.Get();
            rd->category = RenderCategories::Opaque;
        }

        ViewCamera camera;
        camera.view = Float4x4::LookAtRH(Float3{0, 0, 20}, Float3{0, 0, 0}, Float3{0, 1, 0});
        camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
        ViewSettings settings;

        // Drive two frames to exercise the per-worker pool ring (reset between frame ring slots).
        for (u32 f = 0; f < 2; ++f)
        {
            frame.Begin(*h.encoder, f);
            frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                          256);
            frame.End(); // parallel emit: must not crash or deadlock
        }
        CHECK(psoCache.Size() >= 1);
    }
    ShutdownGlobalJobSystem();
}

TEST_CASE("RenderFrame with an empty view still clears (no crash, no PSOs)")
{
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    ExtractedScene scene{DefaultAllocator()}; // no renderables
    ViewCamera camera;
    ViewSettings settings;

    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 64, 64);
    frame.End();
    CHECK(psoCache.Size() == 0);
}

TEST_CASE("RenderFrame multi-scene shadows: each view sources its OWN scene (no bleed)")
{
    // The editor renders different scenes side by side in one Begin/End bracket (the Sandbox shows
    // one scene in several views instead). Each scene's casters shadow its own views: sourcing
    // shadows from one primary scene would let scene A's casters shadow scene B's views and leave
    // B's own casters unrendered.
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    ShadowSystem shadows(h.device, /*framesInFlight*/ 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2, nullptr, nullptr, &shadows);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    const auto addCube = [&](ExtractedScene& scene)
    {
        MeshRenderData* rd = scene.Add<MeshRenderData>();
        rd->world = Float4x4::Identity();
        rd->mesh = cube.Get();
        rd->material = material.Get();
        rd->category = RenderCategories::Opaque;
    };
    const auto addSpotCaster = [&](ExtractedScene& scene, Float3 pos)
    {
        LocalShadowCaster c;
        c.type = 2;
        c.positionWS = pos;
        c.directionWS = Float3{0, -1, 0};
        c.range = 10.0f;
        c.outerAngle = 0.8f;
        scene.AddLocalShadowCaster(c);
    };

    // Scene A: spot caster only. Scene B: directional caster and spot caster.
    ExtractedScene sceneA{DefaultAllocator()};
    addCube(sceneA);
    addSpotCaster(sceneA, Float3{0, 5, 0});
    ExtractedScene sceneB{DefaultAllocator()};
    addCube(sceneB);
    addSpotCaster(sceneB, Float3{7, 3, 2});
    {
        DirectionalShadow ds;
        ds.direction = Normalized(Float3{0.3f, -1.0f, 0.2f});
        ds.valid = true;
        sceneB.SetDirectionalShadow(ds);
    }

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;

    frame.Begin(*h.encoder, 0);
    frame.AddView(sceneA, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.AddView(sceneB, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();

    // Directional: only the scene-B view has one (keyed off scene A there would be none at all;
    // with A and B swapped, both views would sample A's).
    const Span<const RenderFrame::ViewShadowDebug> info = frame.ViewShadowInfo();
    REQUIRE(info.Size() == 2u);
    CHECK_FALSE(info[0].directional);
    CHECK(info[1].directional);
    // Both views must bind and declare the cascade map when it exists: the caster-less view's
    // set-0 group holds the real map (frame-global) and its shader samples it statically, so an
    // undeclared read would execute against layers still in attachment layout (a validation
    // error, as from a caster-less material-preview page beside a lit scene).
    CHECK(info[0].mapBound);
    CHECK(info[1].mapBound);

    // Local shadows: both scenes' spot casters get entries, the entry buffer is the concatenation,
    // and each view offsets by its scene's base.
    const Span<const GpuLocalShadow> entries = frame.LocalShadowEntries();
    REQUIRE(entries.Size() == 2u);
    CHECK(info[0].localEntryBase == 0u);
    CHECK(info[1].localEntryBase == 1u);
    // Distinct atlas tiles (global tile counters) and distinct light matrices (distinct lights).
    CHECK(entries[0].atlasScaleBias.z != entries[1].atlasScaleBias.z);
    CHECK(entries[0].atlasScaleBias.x > 0.0f); // neither entry is degenerate
    CHECK(entries[1].atlasScaleBias.x > 0.0f);

    // Same-scene multi-view (the Sandbox shape) still shares one context: one entry set, one base.
    frame.Begin(*h.encoder, 1);
    frame.AddView(sceneB, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.AddView(sceneB, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();
    const Span<const RenderFrame::ViewShadowDebug> info2 = frame.ViewShadowInfo();
    REQUIRE(info2.Size() == 2u);
    CHECK(info2[0].directional);
    CHECK(info2[1].directional);
    CHECK(info2[0].localEntryBase == 0u);
    CHECK(info2[1].localEntryBase == 0u);           // same scene -> same context/base
    CHECK(frame.LocalShadowEntries().Size() == 1u); // one spot caster, once
}

TEST_CASE("ReflectionProbeSystem accumulates per-scene ranges (multi-scene frames)")
{
    // Frames can render several scenes; each scene's probes Assign() into one record buffer as
    // a contiguous range, and views read their scene's range. Assign must not reset per call, or
    // only the last extracted scene's probes would be visible.
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    ReflectionProbeSystem probes(h.device, shaderSystem);
    REQUIRE(probes.Initialize().IsOk());

    ExtractedScene sceneA{DefaultAllocator()}, sceneB{DefaultAllocator()};
    ReflectionProbe pa{};
    pa.key = 1;
    pa.center = Float3{0, 1, 0};
    ReflectionProbe pb0{}, pb1{};
    pb0.key = 2;
    pb0.center = Float3{5, 1, 0};
    pb1.key = 3;
    pb1.center = Float3{9, 1, 0};
    pb1.halfExtents = Float3{2, 3, 4};
    pb1.blendDistance = 0.5f;
    pb1.intensity = 0.75f;
    pb1.priority = 7;
    pb1.parallax = false;

    probes.BeginFrame();
    ReflectionProbe listA[] = {pa};
    ReflectionProbe listB[] = {pb0, pb1};
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});
    probes.Assign(&sceneB, Span<const ReflectionProbe>{listB, 2});
    // Same-scene re-assign (same scene rendered through two views) is a no-op.
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});

    CHECK(probes.ActiveCount() == 3u);
    CHECK(probes.RangeFor(&sceneA).base == 0u);
    CHECK(probes.RangeFor(&sceneA).count == 1u);
    CHECK(probes.RangeFor(&sceneB).base == 1u);
    CHECK(probes.RangeFor(&sceneB).count == 2u);
    ExtractedScene sceneC{DefaultAllocator()};
    CHECK(probes.RangeFor(&sceneC).count == 0u); // unknown scene -> no probes

    // Each record holds its probe by name, as lighting.hlsli reads it (the box from the centre and
    // the half-extents; the cube slice is the probe's slot in the array).
    REQUIRE(probes.CpuProbes().Size() == 3u);
    const GpuProbe& record = probes.CpuProbes()[2];
    CHECK(record.center.x == doctest::Approx(9.0f));
    CHECK(record.intensity == doctest::Approx(0.75f));
    CHECK(record.boxMin.x == doctest::Approx(7.0f));
    CHECK(record.boxMin.z == doctest::Approx(-4.0f));
    CHECK(record.boxMax.y == doctest::Approx(4.0f));
    CHECK(record.blendDistance == doctest::Approx(0.5f));
    CHECK(record.priority == doctest::Approx(7.0f));
    CHECK(record.parallax == doctest::Approx(0.0f));
    CHECK(probes.CpuProbes()[1].parallax == doctest::Approx(1.0f)); // the default box-projects
    CHECK(record.mipCount > 0.0f);
    CHECK(record.slice != probes.CpuProbes()[1].slice); // each probe its own cube

    // Every capture task carries its probe's owning scene (captures must render that scene's
    // geometry, never another's).
    REQUIRE(probes.Captures().Size() == 3u);
    for (const ReflectionProbeSystem::CaptureTask& t : probes.Captures())
    {
        CHECK(t.scene == ((t.slot == 0u) ? &sceneA : &sceneB));
    }

    // A static probe is captured once: from the next frame on it produces no task (a capture
    // re-run each startup frame made every game's first seconds crawl on a phone).
    for (const ReflectionProbeSystem::CaptureTask& t : probes.Captures())
    {
        probes.MarkCaptured(t.slot);
    }
    probes.BeginFrame();
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});
    probes.Assign(&sceneB, Span<const ReflectionProbe>{listB, 2});
    CHECK(probes.Captures().Size() == 0u);
    CHECK(probes.RangeFor(&sceneB).base == 1u); // ranges rebuilt identically

    // A capture request (a Manual probe's capture()) recaptures that probe once, then it is
    // quiet again.
    pa.update = ProbeUpdateMode::Manual;
    ++pa.captureRequest;
    listA[0] = pa;
    probes.BeginFrame();
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});
    probes.Assign(&sceneB, Span<const ReflectionProbe>{listB, 2});
    REQUIRE(probes.Captures().Size() == 1u);
    CHECK(probes.Captures()[0].scene == &sceneA);
    probes.MarkCaptured(probes.Captures()[0].slot);
    probes.BeginFrame();
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});
    probes.Assign(&sceneB, Span<const ReflectionProbe>{listB, 2});
    CHECK(probes.Captures().Size() == 0u);

    // Another resolution (a quality level's environment tier): the next frame remakes both arrays at
    // it, destroying the old ones (the device keeps them while frames in flight sample them), and
    // every probe is captured again, once.
    REQUIRE(h.device.Describe(h.device.TextureOf(probes.PrefilterArrayView()))->width == 128u);
    const rhi::TextureViewHandle oldPrefilter = probes.PrefilterArrayView();
    const rhi::TextureViewHandle oldCaptured = probes.CapturedSampleView();
    probes.SetResolution(64);
    probes.BeginFrame();
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});
    probes.Assign(&sceneB, Span<const ReflectionProbe>{listB, 2});
    CHECK(h.device.Describe(h.device.TextureOf(probes.PrefilterArrayView()))->width == 64u);
    CHECK(h.device.Describe(h.device.TextureOf(probes.CapturedSampleView()))->width == 64u);
    CHECK_FALSE(h.device.IsLive(oldPrefilter)); // the old arrays and their views are gone
    CHECK_FALSE(h.device.IsLive(oldCaptured));
    CHECK(probes.Captures().Size() == 3u);
    for (const ReflectionProbeSystem::CaptureTask& t : probes.Captures())
    {
        probes.MarkCaptured(t.slot);
    }
    probes.BeginFrame();
    probes.Assign(&sceneA, Span<const ReflectionProbe>{listA, 1});
    probes.Assign(&sceneB, Span<const ReflectionProbe>{listB, 2});
    CHECK(probes.Captures().Size() == 0u);
}

TEST_CASE("ReflectionProbeSystem hands the slot of a probe gone to the next probe")
{
    // Slots were claimed for good: once kMaxProbes keys had been seen (probes deleted and added in
    // the editor, levels loaded one after another), every new probe was dropped.
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    ReflectionProbeSystem probes(h.device, shaderSystem);
    REQUIRE(probes.Initialize().IsOk());

    constexpr u32 kMax = ReflectionProbeSystem::kMaxProbes;
    ExtractedScene level{DefaultAllocator()};
    Array<ReflectionProbe> first;
    for (u32 i = 0; i < kMax; ++i)
    {
        ReflectionProbe p{};
        p.key = 100 + i;
        p.center = Float3{static_cast<f32>(i), 1, 0};
        first.PushBack(p);
    }
    probes.BeginFrame();
    probes.Assign(&level, Span<const ReflectionProbe>{first.Data(), first.Size()});
    REQUIRE(probes.ActiveCount() == kMax);
    for (const ReflectionProbeSystem::CaptureTask& t : probes.Captures())
    {
        probes.MarkCaptured(t.slot);
    }

    // While every slot holds a probe of this frame, one more has nowhere to go.
    ExtractedScene other{DefaultAllocator()};
    ReflectionProbe extra{};
    extra.key = 999;
    probes.BeginFrame();
    probes.Assign(&level, Span<const ReflectionProbe>{first.Data(), first.Size()});
    probes.Assign(&other, Span<const ReflectionProbe>{&extra, 1});
    CHECK(probes.RangeFor(&other).count == 0u);

    // The probe in slot 3 is deleted: the next frame's new probe takes its slot and captures into
    // it; the others keep theirs and are not captured again.
    const f32 freedSlice = probes.CpuProbes()[3].slice;
    first[3].key = 500;
    probes.BeginFrame();
    probes.Assign(&level, Span<const ReflectionProbe>{first.Data(), first.Size()});
    REQUIRE(probes.ActiveCount() == kMax);
    CHECK(probes.CpuProbes()[3].slice == doctest::Approx(freedSlice));
    REQUIRE(probes.Captures().Size() == 1u);
    CHECK(static_cast<f32>(probes.Captures()[0].slot) == doctest::Approx(freedSlice));
    probes.MarkCaptured(probes.Captures()[0].slot);

    // A scene that stops drawing gives its slots up in the order its probes were last seen.
    probes.BeginFrame();
    probes.Assign(&level, Span<const ReflectionProbe>{first.Data(), first.Size() - 1});
    probes.BeginFrame();
    probes.Assign(&other, Span<const ReflectionProbe>{&extra, 1});
    REQUIRE(probes.ActiveCount() == 1u);
    CHECK(probes.CpuProbes()[0].slice == doctest::Approx(static_cast<f32>(kMax - 1)));
    CHECK(probes.Captures().Size() == 1u);
}

TEST_CASE("IBLSystem: per-scene contexts; env rebuilds when a scene's sky-texture product changes")
{
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    IBLSystem ibl(h.device, shaderSystem);
    REQUIRE(ibl.Initialize().IsOk());

    // An external 2D view standing in for a cooked .hdr product.
    rhi::TextureHandle tex{};
    REQUIRE(h.device
                .CreateTexture(rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8Unorm, 8, 8),
                               tex)
                .IsOk());
    rhi::TextureViewDesc vd{};
    vd.format = rhi::TextureFormat::RGBA8Unorm;
    rhi::TextureViewHandle view{};
    REQUIRE(h.device.CreateTextureView(tex, vd, view).IsOk());

    ExtractedScene sceneA{DefaultAllocator()}, sceneB{DefaultAllocator()};
    const Float3 sun{0.0f, -1.0f, 0.0f};

    SkySnapshot procedural{};
    SkySnapshot hdr{};
    hdr.mode = SkyMode::HDREquirect;
    hdr.texture = view;
    hdr.textureUid = 101;
    hdr.textureIsCube = false;

    // The prefilter passes a frame's graph declares: 30 (5 mips by 6 faces) for each context that
    // bakes in it.
    const auto prefilterPasses = [](const foundation::rendergraph::RenderGraph& graph)
    {
        u32 n = 0;
        for (const foundation::rendergraph::RenderGraphPass* pass : graph.Passes())
        {
            if (pass != nullptr && pass->name == StringView(u8"ibl.prefilter"))
            {
                ++n;
            }
        }
        return n;
    };
    constexpr u32 kBake = IBLSystem::kPrefilterMips * 6;

    // Two scenes with different skies get their own contexts and products.
    IBLSystem::Context *ctxA = nullptr, *ctxB = nullptr;
    {
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        ctxA = ibl.Prepare(&sceneA, procedural, sun, graph);
        ctxB = ibl.Prepare(&sceneB, hdr, sun, graph);
        CHECK(prefilterPasses(graph) == 2 * kBake); // both bake on their first frame
    }
    REQUIRE(ctxA != nullptr);
    REQUIRE(ctxB != nullptr);
    CHECK(ctxA != ctxB);
    CHECK(ibl.ContextCount() == 2u);
    CHECK(ctxA->ShBuffer() != ctxB->ShBuffer()); // distinct products
    CHECK(ctxA->PrefilterView() != ctxB->PrefilterView());
    CHECK(ctxA->Generation() != ctxB->Generation()); // system-wide counter: never collides
    CHECK(ctxA->HasSunDisc());
    CHECK_FALSE(ctxB->HasSunDisc()); // textured env carries its own sun

    // Steady state: the same scenes re-Prepare into the same contexts with no rebuild, and bake
    // nothing: the products bake once (re-baking each startup frame made every game's first
    // seconds crawl on a phone).
    const u64 genA = ctxA->Generation(), genB = ctxB->Generation();
    {
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        CHECK(ibl.Prepare(&sceneA, procedural, sun, graph) == ctxA);
        CHECK(ibl.Prepare(&sceneB, hdr, sun, graph) == ctxB);
        CHECK(prefilterPasses(graph) == 0u);
    }
    CHECK(ctxA->Generation() == genA);

    // The sun moves. The HDR sky carries its own sun and never bakes for it; the procedural one
    // bakes once the sun has turned past the threshold, not for a sliver of a degree.
    {
        const Float3 nudged = Normalized(Float3{0.001f, -1.0f, 0.0f}); // about 0.06 degrees
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        (void)ibl.Prepare(&sceneA, procedural, nudged, graph);
        (void)ibl.Prepare(&sceneB, hdr, nudged, graph);
        CHECK(prefilterPasses(graph) == 0u);
        CHECK(ctxA->SunDir().x == nudged.x); // the live direction follows regardless
    }
    {
        const Float3 turned = Normalized(Float3{0.5f, -1.0f, 0.0f});
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        (void)ibl.Prepare(&sceneA, procedural, turned, graph);
        (void)ibl.Prepare(&sceneB, hdr, turned, graph);
        CHECK(prefilterPasses(graph) == kBake); // the procedural sky alone
    }
    {
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        (void)ibl.Prepare(&sceneA, procedural, sun, graph);
        (void)ibl.Prepare(&sceneB, hdr, sun, graph);
        CHECK(prefilterPasses(graph) == kBake); // back again: the procedural sky bakes once more
    }
    CHECK(ctxB->Generation() == genB);
    const u64 genAfterSun = ctxA->Generation();

    // Scene B's sky-texture product changes (pick or hot-reload; keyed by uid, never the pointer):
    // only B rebuilds.
    hdr.textureUid = 102;
    {
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        (void)ibl.Prepare(&sceneA, procedural, sun, graph);
        (void)ibl.Prepare(&sceneB, hdr, sun, graph);
        CHECK(prefilterPasses(graph) == kBake); // B alone bakes again
    }
    CHECK(ctxA->Generation() == genAfterSun);
    CHECK(ctxB->Generation() > genB);

    // Another environment resolution (a quality level's): each context remakes its prefiltered cube
    // at it, destroying the old one (the device keeps it while frames in flight sample it), and
    // bakes once more; then rests.
    REQUIRE(h.device.Describe(h.device.TextureOf(ctxA->PrefilterView()))->width == 256u);
    const rhi::TextureViewHandle oldA = ctxA->PrefilterView();
    const rhi::TextureViewHandle oldB = ctxB->PrefilterView();
    ibl.SetPrefilterResolution(128);
    {
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        CHECK(ibl.Prepare(&sceneA, procedural, sun, graph) == ctxA);
        CHECK(ibl.Prepare(&sceneB, hdr, sun, graph) == ctxB);
        CHECK(prefilterPasses(graph) == 2 * kBake);
    }
    CHECK(h.device.Describe(h.device.TextureOf(ctxA->PrefilterView()))->width == 128u);
    CHECK(h.device.Describe(h.device.TextureOf(ctxB->PrefilterView()))->width == 128u);
    CHECK_FALSE(h.device.IsLive(oldA)); // each context's old cube view is gone
    CHECK_FALSE(h.device.IsLive(oldB));
    {
        foundation::rendergraph::RenderGraph graph(DefaultAllocator(), &h.device);
        ibl.BeginFrame(graph);
        (void)ibl.Prepare(&sceneA, procedural, sun, graph);
        (void)ibl.Prepare(&sceneB, hdr, sun, graph);
        CHECK(prefilterPasses(graph) == 0u);
    }

    h.device.DestroyTextureView(view);
    h.device.DestroyTexture(tex);
}

TEST_CASE("RenderFrame draws an UNLIT material (unlit shader compiles + PSO builds)")
{
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> unlit = materials::CreateUnlit(u8"flat", Float4{1, 0, 0, 1});
    CHECK(unlit->shaderName == u8"unlit");
    CHECK(unlit->FindProperty(u8"BaseColor") != nullptr);
    CHECK(unlit->FindProperty(u8"AlbedoMap") != nullptr);
    CHECK(unlit->FindProperty(u8"Metallic") == nullptr); // the lit set stays out of the preset

    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = cube.Get();
    rd->material = unlit.Get();
    rd->category = RenderCategories::Opaque;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;

    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();
    CHECK(psoCache.Size() >= 1); // the unlit permutation compiled and built
}

namespace
{
    // Captures the RenderRecordContext fields per pass kind. The depth prepass must carry the same
    // camera view matrix as the color pass, or per-view LOD selection (terrain chunk coverage, mesh
    // LOD chains) picks different levels in the two passes and their depths z-fight (far-chunk row
    // banding).
    class CtxCaptureRenderer final : public Renderer
    {
    public:
        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override
        {
            static const RenderCategory kCats[] = {RenderCategories::Opaque};
            return Span<const RenderCategory>{kCats, 1};
        }
        void Resolve(const RenderRecordContext& ctx, Span<const DrawItem>,
                     Array<ResolvedDraw>&) override
        {
            colorViewMatrix = ctx.viewMatrix;
            colorSeen = true;
        }
        void ResolveDepthOnly(const RenderRecordContext& ctx, Span<const DrawItem>,
                              Array<ResolvedDraw>&) override
        {
            if (ctx.depthPrepass)
            {
                prepassViewMatrix = ctx.viewMatrix;
                prepassSeen = true;
            }
        }
        Float4x4 colorViewMatrix = Float4x4::Identity();
        Float4x4 prepassViewMatrix = Float4x4::Identity();
        bool colorSeen = false;
        bool prepassSeen = false;
    };

    [[nodiscard]] bool SameMatrix(const Float4x4& a, const Float4x4& b)
    {
        for (i32 r = 0; r < 4; ++r)
        {
            for (i32 c = 0; c < 4; ++c)
            {
                if (a.m[r][c] != b.m[r][c])
                {
                    return false;
                }
            }
        }
        return true;
    }
}

TEST_CASE("depth prepass context carries the camera view matrix (per-view LOD parity)")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        return;
    }
    CtxCaptureRenderer capture;
    RendererRegistry registry;
    registry.Register(&capture);
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->category = RenderCategories::Opaque;
    rd->rendererId = capture.RendererId();

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{10, 20, 30}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0f, 1.0f, 0.1f, 1000.0f);
    ViewSettings settings;

    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.End();

    REQUIRE(capture.colorSeen);
    REQUIRE(capture.prepassSeen);
    // Both passes saw the real camera view (not identity), and the same one: the invariant that
    // keeps per-view LOD selection identical between the prepass and the color pass.
    CHECK_FALSE(SameMatrix(capture.prepassViewMatrix, Float4x4::Identity()));
    CHECK(SameMatrix(capture.prepassViewMatrix, camera.view));
    CHECK(SameMatrix(capture.colorViewMatrix, camera.view));
}

TEST_CASE("debug view: a named graph texture appends the blit pass; the inventory lists it")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);

    DebugBlitPass debugBlit(h.device, shaderSystem, /*framesInFlight*/ 2);
    REQUIRE(debugBlit.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                      /*clusters*/ nullptr, /*tonemap*/ nullptr, /*shadows*/ nullptr,
                      /*ibl*/ nullptr, /*sky*/ nullptr, /*bloom*/ nullptr, /*taa*/ nullptr,
                      /*ao*/ nullptr, /*fxaa*/ nullptr, /*exposure*/ nullptr, &debugBlit);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = cube.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);

    const auto hasPass = [&](StringView name)
    {
        for (const foundation::rendergraph::RenderGraphPass* pass : frame.Graph().Passes())
        {
            if (pass != nullptr && pass->name == name)
            {
                return true;
            }
        }
        return false;
    };

    // A valid selection: the per-view depth is always declared, so the blit pass appears
    // (declared as a real reader; the lifetime extension is the graph's own dependency).
    {
        ViewSettings settings;
        settings.debug.resource = String(u8"forward.depth");
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                      256);
        frame.End();
        CHECK(hasPass(u8"debug.blit"));

        // The inventory lists the frame's textures, deduped, with the depth flag set.
        Array<DebugResourceInfo> rows;
        frame.CollectDebugResources(rows);
        bool foundDepth = false;
        for (const DebugResourceInfo& row : rows)
        {
            if (row.name == u8"forward.depth")
            {
                foundDepth = true;
                CHECK(row.isDepth);
                CHECK(row.width == 256);
                CHECK(row.height == 256);
            }
            // Transients only: the view's imported target must never list (selecting it would
            // read the blit's own write target and desync forward.color's layout), and
            // undimensioned persistents (ibl.prefilter and the like) cannot be sampled.
            CHECK(row.name != u8"forward.color");
            CHECK(row.width > 0);
            CHECK(row.height > 0);
        }
        CHECK(foundDepth);
    }

    // An unknown name: no blit pass and no crash; the viewport just shows the final image.
    {
        ViewSettings settings;
        settings.debug.resource = String(u8"no.such.texture");
        frame.Begin(*h.encoder, 1);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                      256);
        frame.End();
        CHECK_FALSE(hasPass(u8"debug.blit"));
    }

    // The imported view target by name: filtered out (never a self-referential blit).
    {
        ViewSettings settings;
        settings.debug.resource = String(u8"forward.color");
        frame.Begin(*h.encoder, 1);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                      256);
        frame.End();
        CHECK_FALSE(hasPass(u8"debug.blit"));
    }

    // Selection off (empty resource): no blit pass either.
    {
        ViewSettings settings;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                      256);
        frame.End();
        CHECK_FALSE(hasPass(u8"debug.blit"));
    }
}

TEST_CASE("debug view: semantic modes blit the raw scene HDR on the tonemap path only")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);

    TonemapPass tonemap(h.device, shaderSystem, /*framesInFlight*/ 2);
    REQUIRE(tonemap.Initialize().IsOk());
    DebugBlitPass debugBlit(h.device, shaderSystem, /*framesInFlight*/ 2);
    REQUIRE(debugBlit.Initialize().IsOk());

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = cube.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);

    const auto hasPass = [](const RenderFrame& frame, StringView name)
    {
        for (const foundation::rendergraph::RenderGraphPass* pass : frame.Graph().Passes())
        {
            if (pass != nullptr && pass->name == name)
            {
                return true;
            }
        }
        return false;
    };

    // Tonemap path: the semantic term rides the scene HDR, so the raw blit appears
    // (tonemap would grade the encoded values).
    {
        RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                          /*clusters*/ nullptr, &tonemap, /*shadows*/ nullptr,
                          /*ibl*/ nullptr, /*sky*/ nullptr, /*bloom*/ nullptr, /*taa*/ nullptr,
                          /*ao*/ nullptr, /*fxaa*/ nullptr, /*exposure*/ nullptr, &debugBlit);
        ViewSettings settings;
        settings.debug.semantic = ViewDebugSemantic::Albedo;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                      256);
        frame.End();
        CHECK(hasPass(frame, u8"debug.blit"));
    }

    // No-tonemap path: the forward writes the LDR target directly, so the semantic values
    // are already raw on screen, and no blit is (or should be) added.
    {
        RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                          /*clusters*/ nullptr, /*tonemap*/ nullptr, /*shadows*/ nullptr,
                          /*ibl*/ nullptr, /*sky*/ nullptr, /*bloom*/ nullptr, /*taa*/ nullptr,
                          /*ao*/ nullptr, /*fxaa*/ nullptr, /*exposure*/ nullptr, &debugBlit);
        ViewSettings settings;
        settings.debug.semantic = ViewDebugSemantic::Albedo;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256,
                      256);
        frame.End();
        CHECK_FALSE(hasPass(frame, u8"debug.blit"));
    }
}

TEST_CASE("auto-exposure: per-(view,frame) bind-group slots survive consecutive frames, and a new scene snaps")
{
    // The exposure state ping-pongs its previous-frame view, so a slot keyed per view alone would
    // mismatch every frame and free a descriptor set the previous frame's in-flight command buffer
    // still references (VUID-vkFreeDescriptorSets-00309 in the editor with auto exposure on). The
    // slot folds frameIndex in; this drives the wired path across alternating frames, and the
    // validation layers in the editor are the on-device check.
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);

    TonemapPass tonemap(h.device, shaderSystem, /*framesInFlight*/ 2);
    REQUIRE(tonemap.Initialize().IsOk());
    ExposurePass exposure(h.device, shaderSystem, /*framesInFlight*/ 2);

    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                      /*clusters*/ nullptr, &tonemap, /*shadows*/ nullptr, /*ibl*/ nullptr,
                      /*sky*/ nullptr, /*bloom*/ nullptr, /*taa*/ nullptr, /*ao*/ nullptr,
                      /*fxaa*/ nullptr, &exposure);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = cube.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    settings.post.autoExposure = true;

    const auto hasPass = [&](StringView name)
    {
        for (const foundation::rendergraph::RenderGraphPass* pass : frame.Graph().Passes())
        {
            if (pass != nullptr && pass->name == name)
            {
                return true;
            }
        }
        return false;
    };

    // Three frames: the ping-pong wraps and slot 0 is rewritten (frame 2 reuses frame 0's slot).
    // The first frame snaps to the measured value; the rest ease from the last frame.
    scene.SetSceneSerial(1);
    for (u32 f = 0; f < 3; ++f)
    {
        frame.SetDeltaSeconds(0.016f);
        frame.Begin(*h.encoder, f);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128,
                      128);
        frame.End();
        CHECK(hasPass(u8"exposure.measure"));
        CHECK(exposure.Snapped(0) == (f == 0));
    }

    // Another scene in the same view (a level loaded) snaps again instead of easing from the
    // last scene's exposure (the dim and brighten at every level start), then eases as before.
    scene.SetSceneSerial(2);
    for (u32 f = 3; f < 5; ++f)
    {
        frame.SetDeltaSeconds(0.016f);
        frame.Begin(*h.encoder, f);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128,
                      128);
        frame.End();
        CHECK(exposure.Snapped(0) == (f == 3));
    }
}

TEST_CASE("ssgi: enabling the per-view flag declares trace + resolve; the chain feeds SSR-less compose")
{
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }

    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);

    TonemapPass tonemap(h.device, shaderSystem, /*framesInFlight*/ 2);
    REQUIRE(tonemap.Initialize().IsOk());
    SsgiPass ssgi(h.device, shaderSystem);
    REQUIRE(ssgi.Initialize().IsOk());

    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                      /*clusters*/ nullptr, &tonemap);
    frame.SetSsgi(&ssgi);

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    ExtractedScene scene{DefaultAllocator()};
    MeshRenderData* rd = scene.Add<MeshRenderData>();
    rd->world = Float4x4::Identity();
    rd->mesh = cube.Get();
    rd->material = material.Get();
    rd->category = RenderCategories::Opaque;

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);

    const auto hasPass = [&](StringView name)
    {
        for (const foundation::rendergraph::RenderGraphPass* pass : frame.Graph().Passes())
        {
            if (pass != nullptr && pass->name == name)
            {
                return true;
            }
        }
        return false;
    };

    // Enabled: both SSGI passes declare, and the graph textures land in the debug-view
    // inventory automatically.
    {
        ViewSettings settings;
        settings.post.ssgiEnabled = true;
        settings.post.ssgiIntensity = 1.0f;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128,
                      128);
        frame.End();
        CHECK(hasPass(u8"ssgi.down"));
        CHECK(hasPass(u8"ssgi.trace"));
        CHECK(hasPass(u8"ssgi.blur"));
        CHECK(hasPass(u8"ssgi.resolve"));

        Array<DebugResourceInfo> rows;
        frame.CollectDebugResources(rows);
        bool sawQuarter = false, sawRaw = false, sawFiltered = false, sawScene = false;
        for (const DebugResourceInfo& row : rows)
        {
            sawQuarter = sawQuarter || row.name == u8"ssgi.scene.quarter";
            sawRaw = sawRaw || row.name == u8"ssgi.raw";
            sawFiltered = sawFiltered || row.name == u8"ssgi.filtered";
            sawScene = sawScene || row.name == u8"ssgi.scene";
        }
        CHECK(sawQuarter);
        CHECK(sawRaw);
        CHECK(sawFiltered);
        CHECK(sawScene);
    }

    // Second frame: the temporal history ping-pongs without recreating (same size),
    // and the passes declare again.
    {
        ViewSettings settings;
        settings.post.ssgiEnabled = true;
        frame.Begin(*h.encoder, 1);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128,
                      128);
        frame.End();
        CHECK(hasPass(u8"ssgi.trace"));
        CHECK(hasPass(u8"ssgi.resolve"));
    }

    // Disabled: no SSGI passes.
    {
        ViewSettings settings;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128,
                      128);
        frame.End();
        CHECK_FALSE(hasPass(u8"ssgi.trace"));
        CHECK_FALSE(hasPass(u8"ssgi.resolve"));
    }
}

TEST_CASE("mesh renderer: the per-frame rings hold the shadow casters, not only the camera's draws")
{
    // A town block seen down one street: the camera draws 150 meshes, the shadow cascades draw
    // all 330 casters (the camera does not cull them). Rings sized by the camera's draws alone
    // would fill with the shadows' and the camera's own prepass and forward would lose their meshes.
    const u32 cascades = 4;
    const u32 slots = MeshRenderer::InstanceSlotsPerFrame(150, 330, cascades, 0);
    CHECK(slots >= 150u * 2u + 330u * cascades);
    // Many draws and few casters (an interior): the camera passes still fit.
    CHECK(MeshRenderer::InstanceSlotsPerFrame(500, 20, cascades, 1) >= 500u * 3u + 20u * cascades);
    // Nothing to draw needs nothing.
    CHECK(MeshRenderer::InstanceSlotsPerFrame(0, 0, cascades, 0) == 0u);
}

// A blended material authored as data (blend mode set, depth left at ReadWrite) draws in the
// transparent pass, where WebGPU refuses a depth-writing pipeline; the pass reads depth only.
TEST_CASE("render: a pipeline for the transparent pass never writes depth")
{
    using foundation::materials::DepthMode;
    CHECK(MeshRenderer::TransparentPassDepth(DepthMode::ReadWrite) == DepthMode::ReadOnly);
    CHECK(MeshRenderer::TransparentPassDepth(DepthMode::WriteOnly) == DepthMode::ReadOnly);
    CHECK(MeshRenderer::TransparentPassDepth(DepthMode::ReadOnly) == DepthMode::ReadOnly);
    CHECK(MeshRenderer::TransparentPassDepth(DepthMode::Disabled) == DepthMode::Disabled);
}

// Every camera pass builds its context through CameraRecordContext, which carries the camera whole.
// A depth prepass that left the camera position at the origin would dissolve a faded set by its
// distance from there in depth but from the camera in colour: far vegetation as grey silhouettes.
TEST_CASE("render: a camera pass's context carries the camera's position, matrix and scene clock")
{
    ExtractedScene scene{DefaultAllocator()};
    ViewCamera camera;
    camera.position = Float3{1200.0f, 80.0f, -640.0f};
    camera.view = Float4x4::LookAtRH(camera.position, Float3{1200.0f, 0.0f, -400.0f}, Float3{0, 1, 0});
    RenderView view;
    view.Bind(scene, camera, ViewSettings{}, {}, foundation::rhi::TextureFormat::RGBA8Unorm, 64, 64);

    RenderRecordContext ctx = CameraRecordContext(view, 3.0f, 2.5f);
    CHECK(ctx.view == &view);
    CHECK(ctx.cameraPos.x == 1200.0f);
    CHECK(ctx.cameraPos.y == 80.0f);
    CHECK(ctx.cameraPos.z == -640.0f);
    CHECK(ctx.viewMatrix.m[3][0] == camera.view.m[3][0]);
    CHECK(ctx.viewMatrix.m[3][2] == camera.view.m[3][2]);
    CHECK(ctx.timeSeconds == 3.0f); // no scene clock: the frame's
    CHECK(ctx.prevTimeSeconds == 2.5f);

    scene.SetTime(10.0f, 9.5f); // a scene clock wins
    ctx = CameraRecordContext(view, 3.0f, 2.5f);
    CHECK(ctx.timeSeconds == 10.0f);
    CHECK(ctx.prevTimeSeconds == 9.5f);
}

// A view's between-frame state follows its history key, not its place in the frame's list: a
// render texture drawn on alternate frames before the main view (a minimap) moves the main view
// between places 0 and 1, and by place it would read the minimap's camera and TAA history.
TEST_CASE("render: a view keeps its history slot by its key, wherever it falls in the frame")
{
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    RendererRegistry registry;
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    bool fresh = false;
    frame.Begin(*h.encoder, 0);
    const u32 main = frame.HistorySlotFor(1001, 0, fresh); // the main view, alone
    CHECK(fresh);
    frame.End();

    frame.Begin(*h.encoder, 1);
    const u32 side = frame.HistorySlotFor(2002, 0, fresh); // a render texture, drawn first
    CHECK(fresh);
    CHECK(side != main);
    CHECK(frame.HistorySlotFor(1001, 1, fresh) == main); // the main view, now second: same slot
    CHECK_FALSE(fresh);
    frame.End();

    frame.Begin(*h.encoder, 0);
    CHECK(frame.HistorySlotFor(1001, 0, fresh) == main); // first again, still the same slot
    CHECK_FALSE(fresh);
    frame.End();

    // Every slot taken: a new key takes the one gone stale longest ago (the side view's), never
    // one in use, and is told it is fresh.
    for (u32 f = 0; f <= RenderFrame::kHistoryStaleFrames; ++f)
    {
        frame.Begin(*h.encoder, f % 2);
        (void)frame.HistorySlotFor(1001, 0, fresh);
        for (u64 k = 0; k < 6; ++k)
        {
            (void)frame.HistorySlotFor(5000 + k, static_cast<u32>(k + 1), fresh);
        }
        frame.End();
    }
    frame.Begin(*h.encoder, 0);
    (void)frame.HistorySlotFor(1001, 0, fresh);
    const u32 newcomer = frame.HistorySlotFor(9009, 1, fresh);
    CHECK(fresh);
    CHECK(newcomer == side);
    frame.End();

    // More views in one frame than ever before: each takes a slot of its own, none shared.
    constexpr u32 kMany = 20;
    frame.Begin(*h.encoder, 1);
    u32 slots[kMany] = {};
    for (u32 v = 0; v < kMany; ++v)
    {
        slots[v] = frame.HistorySlotFor(7000 + v, v, fresh);
        CHECK(fresh);
    }
    frame.End();
    for (u32 a = 0; a < kMany; ++a)
    {
        for (u32 b = a + 1; b < kMany; ++b)
        {
            CHECK(slots[a] != slots[b]);
        }
    }
    frame.Begin(*h.encoder, 0);
    for (u32 v = 0; v < kMany; ++v)
    {
        CHECK(frame.HistorySlotFor(7000 + v, v, fresh) == slots[v]);
        CHECK_FALSE(fresh);
    }
    frame.End();
}

// A cut: the same view drawn from another camera keeps its slot, but what the slot holds is the
// last shot, so the view starts fresh; the next frame from the new camera carries on.
TEST_CASE("render: a view drawn from another camera starts its history fresh")
{
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    RendererRegistry registry;
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);

    bool fresh = false;
    frame.Begin(*h.encoder, 0);
    const u32 slot = frame.HistorySlotFor(1001, 0, fresh, 11);
    CHECK(fresh);
    frame.End();

    frame.Begin(*h.encoder, 1);
    CHECK(frame.HistorySlotFor(1001, 0, fresh, 11) == slot); // the same camera: carries on
    CHECK_FALSE(fresh);
    frame.End();

    frame.Begin(*h.encoder, 0);
    CHECK(frame.HistorySlotFor(1001, 0, fresh, 22) == slot); // another camera: a cut
    CHECK(fresh);
    frame.End();

    frame.Begin(*h.encoder, 1);
    CHECK(frame.HistorySlotFor(1001, 0, fresh, 22) == slot); // the new camera carries on
    CHECK_FALSE(fresh);
    frame.End();

    frame.Begin(*h.encoder, 0);
    CHECK(frame.HistorySlotFor(1001, 0, fresh, 0) == slot); // the host's own camera: a cut too
    CHECK(fresh);
    frame.End();
}

TEST_CASE("bloom: the pyramid takes the view's level budget, at most the pass's own")
{
    // A 1024 view halves to seven levels; a view's budget (a quality level's bloom tier) caps them.
    RenderHarness h;
    if (!h.Init(1024, 1024))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    TonemapPass tonemap(h.device, shaderSystem, /*framesInFlight*/ 2);
    REQUIRE(tonemap.Initialize().IsOk());
    BloomPass bloom(h.device, shaderSystem);
    REQUIRE(bloom.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                      /*clusters*/ nullptr, &tonemap, nullptr, nullptr, nullptr, &bloom);

    ExtractedScene scene{DefaultAllocator()};
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    const auto downs = [&](u8 budget)
    {
        ViewSettings settings;
        settings.post.bloomEnabled = true;
        settings.post.bloomMaxLevels = budget;
        frame.Begin(*h.encoder, 0);
        frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 1024, 1024);
        frame.End();
        u32 n = 0;
        for (const foundation::rendergraph::RenderGraphPass* pass : frame.Graph().Passes())
        {
            n += (pass != nullptr && pass->name == StringView(u8"bloom.down")) ? 1u : 0u;
        }
        return n;
    };
    CHECK(downs(7) == 7u);  // High: the full pyramid
    CHECK(downs(4) == 4u);  // Low
    CHECK(downs(12) == 7u); // never past the pass's own
}

TEST_CASE("MeshRenderer: a mesh scene's records go to a buffer of its own, only what changed after the first frame")
{
    RenderHarness h;
    if (!h.Init(64, 64))
    {
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem,
                              /*framesInFlight*/ 2);
    REQUIRE(meshRenderer.Initialize().IsOk());

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    materials::Material* slots[1] = {material.Get()};
    MeshScene meshes{DefaultAllocator()};
    MeshObjectDescription description;
    description.mesh = cube.Get();
    description.materials = Span<materials::Material* const>{slots, 1};
    MeshObjectHandle objects[3];
    for (u32 i = 0; i < 3; ++i)
        objects[i] = meshes.Add(description, Float4x4::Translation(Float3{static_cast<f32>(i), 0, 0}), cube->bounds);

    CHECK_FALSE(meshRenderer.MeshSceneInstances(meshes).IsValid()); // nothing before its first upload
    meshRenderer.PrepareFrame(1, 0);
    meshRenderer.UploadMeshScene(meshes, *h.encoder);
    CHECK(meshRenderer.MeshSceneInstances(meshes).IsValid());
    CHECK(meshRenderer.MeshSceneUploadStats(meshes).grew); // made, and filled whole
    CHECK(meshRenderer.MeshSceneUploadStats(meshes).bytes == meshes.SlotSpan() * sizeof(GpuInstance));
    const rhi::BindGroupHandle first = meshRenderer.MeshSceneInstances(meshes);

    meshes.BeginFrame();
    meshRenderer.PrepareFrame(1, 1);
    meshRenderer.UploadMeshScene(meshes, *h.encoder);
    CHECK(meshRenderer.MeshSceneUploadStats(meshes).copies == 0u); // at rest: nothing copied
    CHECK(meshRenderer.MeshSceneInstances(meshes) == first); // the same buffer, the same group

    meshes.BeginFrame();
    meshes.SetTransform(objects[1], Float4x4::Translation(Float3{9, 0, 0}), cube->bounds);
    meshRenderer.PrepareFrame(1, 0);
    meshRenderer.UploadMeshScene(meshes, *h.encoder);
    CHECK(meshRenderer.MeshSceneUploadStats(meshes).copies == 1u); // the one moved record
    CHECK(meshRenderer.MeshSceneUploadStats(meshes).bytes == sizeof(GpuInstance));

    meshRenderer.ForgetMeshScene(meshes);
    CHECK_FALSE(meshRenderer.MeshSceneInstances(meshes).IsValid());
    meshRenderer.FinishFrame();
}

TEST_CASE("RenderFrame: a posed caster drawn from a mesh scene redraws the cached shadow tiles under it every frame")
{
    // A character animating in place keeps its sphere, so the mesh scene reports no change of it;
    // its pose still changes, so the cached (Static) tiles it touches are drawn again each frame, as
    // for every skinned caster among the items.
    RenderHarness h;
    if (!h.Init(128, 128))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    shaders::ShaderSystem shaderSystem(*h.compiler, h.device);
    WireEngineShaders(shaderSystem);
    materials::PipelineStateCache psoCache(shaderSystem, h.device);
    materials::MaterialSystem materialSystem;
    REQUIRE(materialSystem.Initialize(h.device).IsOk());
    MeshRenderer meshRenderer(DefaultAllocator(), h.device, shaderSystem, psoCache, materialSystem, 2);
    REQUIRE(meshRenderer.Initialize().IsOk());
    RendererRegistry registry;
    registry.Register(&meshRenderer);
    ShadowSystem shadows(h.device, 2);
    REQUIRE(shadows.Initialize().IsOk());
    RenderFrame frame(DefaultAllocator(), h.device, registry, 2, nullptr, nullptr, &shadows);

    RefPtr<geometry::SkinnedMesh> skinned = MakeRef<geometry::SkinnedMesh>(DefaultAllocator());
    for (u32 i = 0; i < 3; ++i)
    {
        skinned->vertices.PushBack(geometry::StaticMeshVertex{
            Float3{static_cast<f32>(i), 0, 0}, Float3{0, 1, 0}, Float2{0, 0}, 0xFFFFFFFFu, Float3{1, 0, 0}});
        geometry::VertexSkinning vs{};
        vs.joints[0] = static_cast<u16>(i);
        vs.weights = Float4{1, 0, 0, 0};
        skinned->skinning.PushBack(vs);
    }
    skinned->indices.Resize(3);
    skinned->indices.AddTriangle(0, 1, 2);
    skinned->bounds = AABB::FromCenterExtents(Float3{1, 0, 0}, Float3{1, 0.5f, 0.5f});
    RefPtr<materials::Material> material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
    materials::Material* slots[1] = {material.Get()};
    Array<Float4x4> palette;
    palette.Resize(8, Float4x4::Identity());

    MeshScene meshes{DefaultAllocator()};
    MeshObjectDescription description;
    description.mesh = skinned.Get();
    description.materials = Span<materials::Material* const>{slots, 1};
    description.skinned = true;
    const MeshObjectHandle walker = meshes.Add(description, Float4x4::Identity(), skinned->bounds);
    meshes.SetPose(walker, MeshPose{palette.Data(), palette.Data(), 8});

    ExtractedScene scene{DefaultAllocator()};
    LocalShadowCaster spot;
    spot.type = 2;
    spot.positionWS = Float3{1, 4, 0};
    spot.directionWS = Float3{0, -1, 0};
    spot.isStatic = true; // its tile is cached: only moving casters draw it again
    scene.AddLocalShadowCaster(spot);

    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    for (u32 f = 0; f < 3; ++f)
    {
        meshes.BeginFrame(); // last frame's changes are done with: the walker has not moved
        frame.Begin(*h.encoder, f % 2);
        RenderView* view = frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
        REQUIRE(view != nullptr);
        view->SetMeshScene(&meshes);
        frame.End();
    }
    CHECK(frame.MovingShadowCasterCount(&scene) == 1u);
}

// The distortion layer's place in a view's graph: declared only when the view draws something
// that distorts, between the blended work and the tone map, and its draws handed the offset
// image's format. What the passes draw is the backend probes' to answer.
namespace
{
    // Records the colour format its distortion draws were asked for, drawing nothing.
    class OffsetRecorder final : public Renderer
    {
    public:
        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override
        {
            static const RenderCategory kCats[] = {RenderCategories::Distortion};
            return Span<const RenderCategory>{kCats, 1};
        }
        void Resolve(const RenderRecordContext& ctx, Span<const DrawItem>, Array<ResolvedDraw>&) override
        {
            resolved = true;
            colorFormat = ctx.colorFormat;
        }
        bool resolved = false;
        rhi::TextureFormat colorFormat = rhi::TextureFormat::Undefined;
    };

    // A frame with a mesh renderer, the offset recorder, a tone map and, when asked, the
    // distortion pass; one cube, and a distortion item when asked. Answers each pass's index in
    // the frame's graph, or -1.
    struct DistortionFrame
    {
        RenderHarness h;
        Optional<shaders::ShaderSystem> shaderSystem;
        Optional<materials::PipelineStateCache> psoCache;
        materials::MaterialSystem materialSystem;
        Optional<MeshRenderer> meshRenderer;
        Optional<TonemapPass> tonemap;
        Optional<DistortionPass> distortion;
        Optional<RenderFrame> frame;
        OffsetRecorder offsets;
        RendererRegistry registry;
        RefPtr<geometry::StaticMesh> cube;
        RefPtr<materials::Material> material;

        bool Init(bool withDistortionPass)
        {
            if (!h.Init(128, 128))
            {
                return false;
            }
            shaderSystem.Emplace(*h.compiler, h.device);
            WireEngineShaders(*shaderSystem);
            psoCache.Emplace(*shaderSystem, h.device);
            REQUIRE(materialSystem.Initialize(h.device).IsOk());
            meshRenderer.Emplace(DefaultAllocator(), h.device, *shaderSystem, *psoCache,
                                 materialSystem, /*framesInFlight*/ 2);
            REQUIRE(meshRenderer->Initialize().IsOk());
            registry.Register(&*meshRenderer);
            registry.Register(&offsets);
            tonemap.Emplace(h.device, *shaderSystem, /*framesInFlight*/ 2);
            REQUIRE(tonemap->Initialize().IsOk());
            frame.Emplace(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2,
                          /*clusters*/ nullptr, &*tonemap);
            if (withDistortionPass)
            {
                distortion.Emplace(h.device, *shaderSystem, /*framesInFlight*/ 2);
                REQUIRE(distortion->Initialize().IsOk());
                frame->SetDistortion(&*distortion);
            }
            cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
            material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
            return true;
        }

        void Render(bool withDistortionItem)
        {
            ExtractedScene scene{DefaultAllocator()};
            MeshRenderData* rd = scene.Add<MeshRenderData>();
            rd->world = Float4x4::Identity();
            rd->mesh = cube.Get();
            rd->material = material.Get();
            rd->category = RenderCategories::Opaque;
            rd->worldRadius = 1.0f;
            if (withDistortionItem)
            {
                RenderData* item = scene.Add<RenderData>();
                item->category = RenderCategories::Distortion;
                item->rendererId = offsets.RendererId();
                item->worldRadius = 1.0f;
            }
            ViewCamera camera;
            camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
            camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
            frame->Begin(*h.encoder, 0);
            frame->AddView(scene, camera, ViewSettings{}, h.colorView,
                           rhi::TextureFormat::BGRA8Unorm, 128, 128);
            frame->End();
        }

        [[nodiscard]] i32 Index(StringView name) const
        {
            i32 index = 0;
            for (const foundation::rendergraph::RenderGraphPass* pass : frame->Graph().Passes())
            {
                if (pass != nullptr && pass->name == name)
                {
                    return index;
                }
                ++index;
            }
            return -1;
        }
    };
}

TEST_CASE("distortion: a view with nothing that distorts declares no distortion")
{
    DistortionFrame f;
    if (!f.Init(/*withDistortionPass*/ true))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    f.Render(/*withDistortionItem*/ false);
    CHECK(f.Index(u8"transparent") >= 0);
    CHECK(f.Index(u8"distortion") == -1);
    CHECK(f.Index(u8"distortion.apply") == -1);
    CHECK_FALSE(f.offsets.resolved);
}

TEST_CASE("distortion: a distortion draw is declared between the blended work and the tone map")
{
    DistortionFrame f;
    if (!f.Init(/*withDistortionPass*/ true))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    f.Render(/*withDistortionItem*/ true);
    const i32 transparent = f.Index(u8"transparent");
    const i32 distortion = f.Index(u8"distortion");
    const i32 apply = f.Index(u8"distortion.apply");
    const i32 tonemap = f.Index(u8"tonemap");
    CHECK(transparent >= 0);
    CHECK(distortion > transparent);
    CHECK(apply > distortion);
    CHECK(tonemap > apply);
    CHECK(f.offsets.resolved);
    CHECK(f.offsets.colorFormat == ForwardPass::kDistortionOffsetFormat);
}

TEST_CASE("distortion: without the apply pass a distortion draw is left out")
{
    DistortionFrame f;
    if (!f.Init(/*withDistortionPass*/ false))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    f.Render(/*withDistortionItem*/ true);
    CHECK(f.Index(u8"distortion") == -1);
    CHECK_FALSE(f.offsets.resolved);
}

namespace
{
    // A scene overlay that notes each view its prepare step had, and whether every view its pass
    // drew had been prepared first.
    struct RecordingSceneOverlay final : ISceneOverlay
    {
        void PrepareOverlay(rhi::CommandEncoder&, const SceneOverlayView& view) override
        {
            prepared.PushBack(view.viewportWidth);
        }
        void Render(rhi::RenderPassEncoder&, const SceneOverlayView& view) override
        {
            lastView = view;
            ++renders;
            bool found = false;
            for (const u32 width : prepared)
            {
                found = found || width == view.viewportWidth;
            }
            everyRenderPrepared = everyRenderPrepared && found;
        }
        Array<u32> prepared{DefaultAllocator()};
        SceneOverlayView lastView;
        int renders = 0;
        bool everyRenderPrepared = true;
    };
}

// A scene overlay's prepare step runs for each view, before that view's overlay pass: offscreen
// layers (the GUI's filters) are recorded there, since passes do not nest.
TEST_CASE("RenderFrame: each view's scene overlays are prepared before its overlay pass")
{
    RenderHarness h;
    if (!h.Init(256, 256))
    {
        MESSAGE("DXC/Null unavailable; skipping");
        return;
    }
    RendererRegistry registry;
    RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);
    RecordingSceneOverlay overlay;
    Array<ISceneOverlay*> overlays{DefaultAllocator()};
    overlays.PushBack(&overlay);
    frame.SetSceneOverlays(&overlays);

    ExtractedScene scene{DefaultAllocator()};
    ViewCamera camera;
    camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
    camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
    ViewSettings settings;
    settings.post.taaEnabled = false;

    frame.Begin(*h.encoder, 0);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 256, 256);
    frame.AddView(scene, camera, settings, h.colorView, rhi::TextureFormat::BGRA8Unorm, 128, 128);
    frame.End();
    CHECK(overlay.renders == 2);
    CHECK(overlay.prepared.Size() == 2u);
    CHECK(overlay.everyRenderPrepared);
}

namespace
{
    // Notes what the post tonemap pass told it about the target it draws into, drawing nothing.
    class PostTonemapRecorder final : public Renderer
    {
    public:
        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override
        {
            static const RenderCategory kCats[] = {RenderCategories::WorldUI};
            return Span<const RenderCategory>{kCats, 1};
        }
        void Resolve(const RenderRecordContext& ctx, Span<const DrawItem>, Array<ResolvedDraw>&) override
        {
            saw = true;
            colorFormat = ctx.colorFormat;
            encodedTarget = ctx.encodedTarget;
        }
        bool saw = false;
        rhi::TextureFormat colorFormat = rhi::TextureFormat::Undefined;
        bool encodedTarget = false;
    };

    struct EncodedCase
    {
        rhi::TextureFormat target;
        bool encodedBlending;
        bool giveTwin;
        rhi::TextureFormat expectedFormat;
        bool expectedEncodedOutput;
        bool expectedEncodedOverlay;
    };
}

// A camera that blends encoded has its post tonemap pass and its scene overlays drawn through the
// target's UNORM twin, the renderers told to write encoded colour. Without a twin, or without the
// request, both blend linear; a plain UNORM target stores encoded values already, so its post
// tonemap draws write encoded colour through its own view.
TEST_CASE("RenderFrame: a camera that blends encoded draws after the tone map through the twin view")
{
    const EncodedCase cases[] = {
        {rhi::TextureFormat::BGRA8UnormSrgb, true, true, rhi::TextureFormat::BGRA8Unorm, true, true},
        {rhi::TextureFormat::BGRA8UnormSrgb, true, false, rhi::TextureFormat::BGRA8UnormSrgb, false,
         false},
        {rhi::TextureFormat::BGRA8UnormSrgb, false, true, rhi::TextureFormat::BGRA8UnormSrgb, false,
         false},
        {rhi::TextureFormat::BGRA8Unorm, true, true, rhi::TextureFormat::BGRA8Unorm, true, false},
    };
    for (const EncodedCase& c : cases)
    {
        CAPTURE(static_cast<int>(c.target));
        CAPTURE(c.encodedBlending);
        CAPTURE(c.giveTwin);
        RenderHarness h;
        if (!h.Init(64, 64))
        {
            MESSAGE("DXC/Null unavailable; skipping");
            return;
        }
        rhi::TextureDesc desc = rhi::TextureDesc::RenderTarget(c.target, 64, 64);
        desc.alternateViewFormat = rhi::SrgbTwin(c.target);
        rhi::TextureHandle texture{};
        REQUIRE(h.device.CreateTexture(desc, texture).IsOk());
        rhi::TextureViewDesc ownDesc{};
        ownDesc.format = c.target;
        rhi::TextureViewHandle view{};
        REQUIRE(h.device.CreateTextureView(texture, ownDesc, view).IsOk());
        rhi::TextureViewDesc twinDesc{};
        twinDesc.format = rhi::SrgbTwin(c.target);
        rhi::TextureViewHandle twin{};
        REQUIRE(h.device.CreateTextureView(texture, twinDesc, twin).IsOk());

        PostTonemapRecorder recorder;
        RendererRegistry registry;
        registry.Register(&recorder);
        RecordingSceneOverlay overlay;
        {
            RenderFrame frame(DefaultAllocator(), h.device, registry, /*framesInFlight*/ 2);
            Array<ISceneOverlay*> overlays{DefaultAllocator()};
            overlays.PushBack(&overlay);
            frame.SetSceneOverlays(&overlays);

            ExtractedScene scene{DefaultAllocator()};
            JunkRenderData* panel = scene.Add<JunkRenderData>();
            panel->category = RenderCategories::WorldUI;
            panel->rendererId = recorder.RendererId();
            panel->worldCenter = Float3{0, 0, 0};
            panel->worldRadius = 1.0f;

            ViewCamera camera;
            camera.view = Float4x4::LookAtRH(Float3{0, 0, 5}, Float3{0, 0, 0}, Float3{0, 1, 0});
            camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
            ViewSettings settings;
            settings.post.taaEnabled = false;
            settings.encodedBlending = c.encodedBlending;
            settings.targetAlternateView = c.giveTwin ? twin : rhi::TextureViewHandle{};

            frame.Begin(*h.encoder, 0);
            frame.AddView(scene, camera, settings, view, c.target, 64, 64);
            frame.End();
        }

        CHECK(recorder.saw);
        CHECK(recorder.colorFormat == c.expectedFormat);
        CHECK(recorder.encodedTarget == c.expectedEncodedOutput);
        CHECK(overlay.renders == 1);
        CHECK(overlay.lastView.encodedTarget == c.expectedEncodedOverlay);
        CHECK(overlay.lastView.targetFormat ==
              (c.expectedEncodedOverlay ? rhi::SrgbTwin(c.target) : c.target));

        h.device.DestroyTextureView(twin);
        h.device.DestroyTextureView(view);
        h.device.DestroyTexture(texture);
    }
}
