// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Distorting particles on a real device. The scene is a ground split red to the west and green to
// the east, seen from straight above; a particle lies a world unit over it. A probe pixel on the red
// half reads green when the particle moves the picture east by more than the probe's distance from
// the split. Only east-west offsets are used, so the answer does not depend on which way a backend
// stores its rows. Vulkan.
//
// Also two plain billboards in the same frame, one drawn before tonemap and one after it, each
// probed over its own half: the one after keeps its authored colour, and fades into the ground when
// it is soft, so it reads the scene's depth.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
import foundation.core;
import foundation.rhi;
import foundation.rhi.vulkan;
import foundation.rhi.testsupport;
import foundation.geometry;
import foundation.materials;
import foundation.materials.pipelinecache;
import foundation.shaders;
import foundation.shaders.system;
import foundation.render;
import particles.foundation;
import particles.engine;
using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace testsupport = foundation::rhi::testsupport;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace shaders = foundation::shaders;

namespace
{
    constexpr u32 kSize = 64;
    constexpr f32 kCameraHeight = 5.0f;
    // A pixel west of the middle, on the red half.
    constexpr u32 kProbeX = 24;
    // The probe's point on the plane a world unit over the ground: four units from the camera the
    // view's half width is 4 tan 30 degrees, and the probe is 0.22 of it west of the middle.
    constexpr f32 kProbeWorldX = -0.508f;
    // More than the probe's distance from the split, measured a world unit over the ground.
    constexpr f32 kStrength = 1.15f;

    enum class Draw
    {
        None,
        // A horizontal billboard ring, its centre west of the probe and the probe on its ring.
        Ring,
        // A ribbon over the probe reading an eastward offset map along its length.
        Ribbon,
        // Two half-red billboards flat over the ground: one over the probe drawn before tonemap,
        // one over its mirror east of the split drawn after it.
        Colours,
    };

    // The probe's mirror east of the split, on the green half.
    constexpr u32 kEastProbeX = kSize - kProbeX;

    // A 2 x 2 texture of one colour, red and green as given, blue full with both full, else
    // nought, and alpha full. The caller destroys both.
    rhi::TextureHandle MakeTexture(rhi::Device& device, rhi::TextureFormat format, u8 red, u8 green,
                                   rhi::TextureViewHandle& view)
    {
        rhi::TextureDesc td{};
        td.format = format;
        td.width = 2;
        td.height = 2;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        td.label = u8"probe.texture";
        rhi::TextureHandle texture{};
        REQUIRE(device.CreateTexture(td, texture).IsOk());
        const u8 blue = (red == 255 && green == 255) ? 255 : 0;
        u8 pixels[2 * 2 * 4];
        for (u32 i = 0; i < 4; ++i)
        {
            pixels[i * 4 + 0] = red;
            pixels[i * 4 + 1] = green;
            pixels[i * 4 + 2] = blue;
            pixels[i * 4 + 3] = 255;
        }
        rhi::Queue* queue = device.GetQueue(rhi::QueueType::Graphics);
        rhi::TransferBatch* batch = nullptr;
        REQUIRE(queue->CreateTransferBatch(batch).IsOk());
        rhi::TextureDataLayout layout{};
        layout.bytesPerRow = 2 * 4;
        layout.rowsPerImage = 2;
        batch->WriteTexture(texture, Span<const u8>{pixels, sizeof(pixels)}, layout, rhi::Extent3D{2, 2, 1});
        REQUIRE(batch->Submit().IsOk());
        queue->DestroyTransferBatch(batch);
        rhi::TextureViewDesc vd{};
        vd.format = format;
        REQUIRE(device.CreateTextureView(texture, vd, view).IsOk());
        return texture;
    }

    // Renders the scene twice into a fresh sRGB target and answers the probe pixel's bytes.
    // `probeX` picks the pixel; `softDistance` softens the billboard drawn after tonemap.
    FixedArray<u8, 4> Render(rhi::Device& device, Draw draw, u32 probeX = kProbeX, f32 softDistance = 0.0f)
    {
        FixedArray<u8, 4> pixel{};
        shaders::ShaderSystemHost host{DefaultAllocator()};
        if (!host.Initialize(device, testsupport::DataFileSystem()))
        {
            MESSAGE("shader system unavailable - skipped");
            return pixel;
        }
        {
            shaders::ShaderSystem& shaderSystem = *host.System();
            materials::PipelineStateCache psoCache(shaderSystem, device);
            materials::MaterialSystem materialSystem;
            REQUIRE(materialSystem.Initialize(device).IsOk());
            MeshRenderer meshRenderer(DefaultAllocator(), device, shaderSystem, psoCache, materialSystem, 2);
            REQUIRE(meshRenderer.Initialize().IsOk());
            particles::ParticleRenderer particleRenderer(device, shaderSystem, 2);
            REQUIRE(particleRenderer.Initialize().IsOk());
            RendererRegistry registry;
            registry.Register(&meshRenderer);
            registry.Register(&particleRenderer);
            TonemapPass tonemap(device, shaderSystem, 2);
            REQUIRE(tonemap.Initialize().IsOk());
            DistortionPass distortion(device, shaderSystem, 2);
            REQUIRE(distortion.Initialize().IsOk());
            RenderFrame frame(DefaultAllocator(), device, registry, 2, nullptr, &tonemap);
            frame.SetDistortion(&distortion);

            // Straight down, with north (-Z) up the screen, so east (+X) is to the right.
            const Float4x4 view =
                Float4x4::LookAtRH(Float3{0, kCameraHeight, 0}, Float3{0, 0, 0}, Float3{0, 0, -1});
            const Float4x4 projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);

            rhi::TextureViewHandle whiteView{};
            rhi::TextureHandle white = MakeTexture(device, rhi::TextureFormat::RGBA8UnormSrgb, 255, 255, whiteView);
            // An offset map pointing east: red full, green at the half that means nothing.
            rhi::TextureViewHandle eastwardView{};
            rhi::TextureHandle eastward = MakeTexture(device, rhi::TextureFormat::RGBA8Unorm, 255, 128, eastwardView);
            const auto unlit = [&](StringView name, Float4 colour)
            {
                RefPtr<materials::Material> material = materials::CreateUnlit(name, colour);
                material->SetDefaultTexture(u8"AlbedoMap", whiteView);
                return material;
            };
            RefPtr<materials::Material> red = unlit(u8"probe.red", Float4{1, 0, 0, 1});
            RefPtr<materials::Material> green = unlit(u8"probe.green", Float4{0, 1, 0, 1});
            RefPtr<geometry::StaticMesh> half = geometry::Primitives::Quad(DefaultAllocator(), 3.0f, 6.0f);

            ExtractedScene scene{DefaultAllocator()};
            // The quad faces +Z; a quarter turn about X lays it face up.
            const auto ground = [&](Float3 at, materials::Material* material)
            {
                MeshRenderData* rd = scene.Add<MeshRenderData>();
                rd->world = Float4x4::RotationX(-3.14159265f * 0.5f) * Float4x4::Translation(at);
                rd->worldCenter = at;
                rd->worldRadius = 4.0f;
                rd->mesh = half.Get();
                rd->material = material;
                rd->rendererId = meshRenderer.RendererId();
                rd->category = RenderCategories::Opaque;
            };
            ground(Float3{-1.5f, 0.0f, 0.0f}, red.Get());
            ground(Float3{1.5f, 0.0f, 0.0f}, green.Get());

            // What the render data borrows, held for the frame.
            particles::ParticleBillboardInstance instance{};
            particles::ParticleBillboardInstance colours[2]{};
            particles::TrailVertex vertices[6]{};
            if (draw == Draw::Colours)
            {
                for (u32 i = 0; i < 2; ++i)
                {
                    particles::ParticleBillboardInstance& one = colours[i];
                    one.position = Float3{i == 0 ? kProbeWorldX : -kProbeWorldX, 1.0f, 0.0f};
                    one.width = 0.6f;
                    one.height = 0.6f;
                    one.mode = 2.0f; // flat on the ground
                    one.softDistance = i == 0 ? 0.0f : softDistance;
                    one.color = Float4{0.5f, 0.0f, 0.0f, 1.0f}; // linear
                    one.uvRect = Float4{0.0f, 0.0f, 1.0f, 1.0f};
                    particles::ParticleBillboardRenderData* rd = scene.Add<particles::ParticleBillboardRenderData>();
                    rd->category = i == 0 ? RenderCategories::Transparent : RenderCategories::WorldUI;
                    rd->rendererId = particleRenderer.RendererId();
                    rd->worldCenter = one.position;
                    rd->worldRadius = 1.0f;
                    rd->instances = &one;
                    rd->count = 1;
                    rd->texture = whiteView;
                    rd->blend = particles::ParticleBlendMode::Alpha;
                }
            }
            if (draw == Draw::Ring)
            {
                // Four units across, so the probe, one unit from the centre, sits halfway out.
                instance.position = Float3{kProbeWorldX - 1.0f, 1.0f, 0.0f};
                instance.width = 4.0f;
                instance.height = 4.0f;
                instance.mode = 2.0f; // flat on the ground
                // Opaque, since a particle's alpha scales its strength, over the whole texture.
                instance.color = Float4{1.0f, 1.0f, 1.0f, 1.0f};
                instance.uvRect = Float4{0.0f, 0.0f, 1.0f, 1.0f};
                particles::ParticleBillboardRenderData* ring = scene.Add<particles::ParticleBillboardRenderData>();
                ring->category = RenderCategories::Distortion;
                ring->rendererId = particleRenderer.RendererId();
                ring->worldCenter = instance.position;
                ring->worldRadius = 3.0f;
                ring->instances = &instance;
                ring->count = 1;
                ring->texture = whiteView;
                ring->blend = particles::ParticleBlendMode::Distortion;
                ring->distortion.shape = materials::DistortionShape::Ring;
                ring->distortion.strength = kStrength;
                ring->distortion.radius = 0.5f;
                ring->distortion.width = 0.25f;
            }
            if (draw == Draw::Ribbon)
            {
                // Along +X, its u running east and its v across it, north to south.
                const auto corner = [](f32 x, f32 z, f32 u, f32 v)
                {
                    particles::TrailVertex vertex{};
                    vertex.position = Float3{x, 1.0f, z};
                    vertex.texCoord = Float2{u, v};
                    return vertex;
                };
                const particles::TrailVertex west0 = corner(-2.0f, -1.0f, 0.0f, 0.0f);
                const particles::TrailVertex west1 = corner(-2.0f, 1.0f, 0.0f, 1.0f);
                const particles::TrailVertex east0 = corner(1.0f, -1.0f, 1.0f, 0.0f);
                const particles::TrailVertex east1 = corner(1.0f, 1.0f, 1.0f, 1.0f);
                vertices[0] = west0;
                vertices[1] = west1;
                vertices[2] = east0;
                vertices[3] = east0;
                vertices[4] = west1;
                vertices[5] = east1;
                particles::ParticleTrailRenderData* ribbon = scene.Add<particles::ParticleTrailRenderData>();
                ribbon->category = RenderCategories::Distortion;
                ribbon->rendererId = particleRenderer.RendererId();
                ribbon->worldCenter = Float3{-0.5f, 1.0f, 0.0f};
                ribbon->worldRadius = 3.0f;
                ribbon->vertices = vertices;
                ribbon->vertexCount = 6;
                ribbon->texture = eastwardView;
                ribbon->blend = particles::ParticleBlendMode::Distortion;
                ribbon->distortion.shape = materials::DistortionShape::Texture;
                ribbon->distortion.strength = kStrength;
            }

            ViewCamera camera;
            camera.view = view;
            camera.projection = projection;
            camera.farZ = 100.0f;

            rhi::TextureDesc td{};
            td.format = rhi::TextureFormat::RGBA8UnormSrgb;
            td.width = kSize;
            td.height = kSize;
            td.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySrc;
            td.label = u8"probe.target";
            rhi::TextureHandle target{};
            REQUIRE(device.CreateTexture(td, target).IsOk());
            rhi::TextureViewDesc vd{};
            vd.format = rhi::TextureFormat::RGBA8UnormSrgb;
            rhi::TextureViewHandle targetView{};
            REQUIRE(device.CreateTextureView(target, vd, targetView).IsOk());
            rhi::CommandPool* pool = nullptr;
            REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk());
            rhi::Fence* fence = nullptr;
            REQUIRE(device.CreateFence(0, fence).IsOk());
            rhi::Queue* queue = device.GetQueue(rhi::QueueType::Graphics);
            REQUIRE(queue != nullptr);

            ViewSettings settings;
            settings.clear = rhi::ClearColor::Black();
            settings.targetTexture = target;
            settings.targetFinalState = rhi::ResourceState::CopySrc;
            settings.post.taaEnabled = false;
            settings.post.bloomEnabled = false;
            for (u32 i = 0; i < 2; ++i)
            {
                rhi::CommandEncoder* encoder = nullptr;
                REQUIRE(pool->CreateEncoder(encoder).IsOk());
                settings.targetCurrentState = (i == 0) ? rhi::ResourceState::Undefined : rhi::ResourceState::CopySrc;
                frame.Begin(*encoder, i % 2);
                frame.AddView(scene, camera, settings, targetView, rhi::TextureFormat::RGBA8UnormSrgb, kSize, kSize);
                frame.End();
                rhi::CommandBuffer* commandBuffer = encoder->Finish();
                REQUIRE(commandBuffer != nullptr);
                rhi::CommandBuffer* commandBuffers[] = {commandBuffer};
                queue->Submit(Span<rhi::CommandBuffer* const>(commandBuffers, 1), fence, i + 1);
                REQUIRE(fence->Wait(i + 1, ~0ull));
                pool->DestroyEncoder(encoder);
            }
            const testsupport::CapturedImage img = testsupport::Readback(device, target, kSize, kSize);
            REQUIRE(img.valid);
            const u8* p = img.At(probeX, kSize / 2);
            for (usize c = 0; c < 4; ++c)
            {
                pixel[c] = p[c];
            }

            device.WaitIdle();
            device.DestroyFence(fence);
            device.DestroyCommandPool(pool);
            device.DestroyTextureView(targetView);
            device.DestroyTexture(target);
            device.DestroyTextureView(whiteView);
            device.DestroyTexture(white);
            device.DestroyTextureView(eastwardView);
            device.DestroyTexture(eastward);
        }
        host.Shutdown();
        return pixel;
    }

    // Runs `body` with a Vulkan device, or says why it cannot.
    template <typename Body>
    void OnVulkan(Body body)
    {
        rhi::Backend* vulkan = nullptr;
        (void)rhi::vk::CreateBackend(rhi::vk::VkBackendDesc{}, vulkan);
        if (rhi::Device* device = vulkan != nullptr ? testsupport::MakeTestDevice(vulkan) : nullptr)
        {
            body(*device);
            device->Destroy();
        }
        else
        {
            MESSAGE("Vulkan unavailable - particle distortion probe skipped");
        }
        if (vulkan != nullptr)
        {
            vulkan->Destroy();
        }
    }
}

TEST_CASE("particle distortion probe: a horizontal billboard ring pushes the ground away from its centre")
{
    OnVulkan(
        [](rhi::Device& device)
        {
            const FixedArray<u8, 4> still = Render(device, Draw::None);
            INFO("undistorted ", static_cast<u32>(still[0]), ", ", static_cast<u32>(still[1]));
            CHECK((still[0] > 100 && still[1] < 50)); // red

            const FixedArray<u8, 4> bent = Render(device, Draw::Ring);
            INFO("pushed east ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}

TEST_CASE("particle distortion probe: a ribbon moves the ground along its offset map")
{
    // The ribbon has no instance of its own: its frame on the screen comes from how its texture
    // coordinate changes from pixel to pixel, which this checks the direction and size of.
    OnVulkan(
        [](rhi::Device& device)
        {
            const FixedArray<u8, 4> bent = Render(device, Draw::Ribbon);
            INFO("moved east ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}

TEST_CASE("particle colour probe: a billboard drawn after tonemap keeps its colour, and is still soft")
{
    // Both billboards in the one frame, so the alpha blend draws into the HDR colour and into the
    // target in turn, each with a pipeline of its own.
    OnVulkan(
        [](rhi::Device& device)
        {
            const FixedArray<u8, 4> before = Render(device, Draw::Colours, kProbeX);
            const FixedArray<u8, 4> after = Render(device, Draw::Colours, kEastProbeX);
            INFO("before tonemap ", static_cast<u32>(before[0]), ", ", static_cast<u32>(before[1]), "; after ",
                 static_cast<u32>(after[0]), ", ", static_cast<u32>(after[1]));
            // Linear 0.5 is 188 in sRGB, exactly, after tonemap; the tone map moves it before.
            CHECK(after[0] >= 185);
            CHECK(after[0] <= 191);
            CHECK(after[1] < 5);
            CHECK(before[0] > 50);
            CHECK((before[0] < 180 || before[0] > 196));

            // A unit over the ground with a fade band of four, it lets most of the green through.
            const FixedArray<u8, 4> soft = Render(device, Draw::Colours, kEastProbeX, 4.0f);
            INFO("soft ", static_cast<u32>(soft[0]), ", ", static_cast<u32>(soft[1]));
            CHECK(soft[0] < after[0] - 40);
            CHECK(soft[0] > 50); // faded part way, by the ground's depth: with none it fades out
            CHECK(soft[1] > 60);
        });
}
