// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A mesh whose material has the Distortion blend, drawn with a distortion surface shader cooked by
// the shader pipeline, moves the picture behind it on a real device. The scene is a wall split red
// on the left and green on the right, seen straight on; a quad a world unit in front of it, facing
// the camera, writes an offset along its tangent (to the right) of the material's
// DistortionStrength in world units. A probe pixel on the red half reads green when the offset
// carries it past the split, and stays red when the strength is nought. Vulkan.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;
import foundation.rhi;
#ifdef OPTION_HAS_VULKAN
import foundation.rhi.vulkan;
#endif
import foundation.rhi.testsupport;
import foundation.geometry;
import foundation.materials;
import foundation.materials.pipelinecache;
import foundation.shaders;
import foundation.shaders.system;
import foundation.render;
import shaders.pipeline;

using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace testsupport = foundation::rhi::testsupport;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace shaders = foundation::shaders;

#ifdef OPTION_HAS_VULKAN
namespace
{
    constexpr StringView kShaderName = u8"probe_shimmer";
    constexpr const char8_t* kShimmer = u8"// surface: distortion\n"
                                        u8"properties\n"
                                        u8"{\n"
                                        u8"    float DistortionStrength = 1 [0, 4];\n"
                                        u8"}\n"
                                        u8"void Surface(SurfaceInput input, inout SurfaceOutput surface) {\n"
                                        u8"    surface.distortion = float2(1.0, 0.0);\n"
                                        u8"}\n";
    constexpr u32 kSize = 64;
    constexpr f32 kCameraZ = 5.0f;
    // A pixel left of the middle, on the red half.
    constexpr u32 kProbeX = 24;

    Array<pipeline::ShaderCheckProgram> Cook()
    {
        const String dataRoot = foundation::vfs::FindDataRoot();
        const String library = foundation::vfs::DataPath(dataRoot.AsView(), u8"Engine/Shaders");
        pipeline::ShaderCheckOptions options;
        options.shaderLibrary = library.AsView();
        pipeline::ShaderCheck check = pipeline::CheckShaderSource(kShimmer, u8"probe_shimmer.hlsl", options);
        for (const pipeline::ShaderDiagnostic& d : check.errors)
        {
            INFO(doctest::String(reinterpret_cast<const char*>(pipeline::FormatShaderDiagnostic(d).CStr())));
            CHECK(false);
        }
        REQUIRE(check.IsOk());
        return Move(check.programs);
    }

    // A 2 x 2 white texture. The caller destroys both.
    rhi::TextureHandle MakeWhiteTexture(rhi::Device& device, rhi::TextureViewHandle& view)
    {
        rhi::TextureDesc td{};
        td.format = rhi::TextureFormat::RGBA8UnormSrgb;
        td.width = 2;
        td.height = 2;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        td.label = u8"probe.white";
        rhi::TextureHandle texture{};
        REQUIRE(device.CreateTexture(td, texture).IsOk());
        u8 pixels[2 * 2 * 4];
        MemSet(pixels, 255, sizeof(pixels));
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
        vd.format = rhi::TextureFormat::RGBA8UnormSrgb;
        REQUIRE(device.CreateTextureView(texture, vd, view).IsOk());
        return texture;
    }

    // Renders the scene twice into a fresh sRGB target and answers the probe pixel's bytes.
    FixedArray<u8, 4> Probe(rhi::Device& device, const Array<pipeline::ShaderCheckProgram>& programs,
                            f32 strength)
    {
        FixedArray<u8, 4> pixel{};
        shaders::ShaderSystemHost host{DefaultAllocator()};
        REQUIRE(host.Initialize(device, testsupport::DataFileSystem()));
        {
            shaders::ShaderSystem& shaderSystem = *host.System();
            for (const pipeline::ShaderCheckProgram& program : programs)
            {
                String name(kShaderName);
                name += program.suffix.AsView();
                shaderSystem.RegisterSource(name.AsView(), shaders::ShaderStage::Vertex, program.text.AsView(),
                                            program.vertexEntryPoint.AsView(), program.vertexMask);
                shaderSystem.RegisterSource(name.AsView(), shaders::ShaderStage::Fragment, program.text.AsView(),
                                            program.fragmentEntryPoint.AsView(), program.fragmentMask);
            }
            materials::PipelineStateCache psoCache(shaderSystem, device);
            materials::MaterialSystem materialSystem;
            REQUIRE(materialSystem.Initialize(device).IsOk());
            MeshRenderer meshRenderer(DefaultAllocator(), device, shaderSystem, psoCache, materialSystem, 2);
            REQUIRE(meshRenderer.Initialize().IsOk());
            RendererRegistry registry;
            registry.Register(&meshRenderer);
            TonemapPass tonemap(device, shaderSystem, 2);
            REQUIRE(tonemap.Initialize().IsOk());
            DistortionPass distortion(device, shaderSystem, 2);
            REQUIRE(distortion.Initialize().IsOk());
            RenderFrame frame(DefaultAllocator(), device, registry, 2, nullptr, &tonemap);
            frame.SetDistortion(&distortion);

            rhi::TextureViewHandle whiteView{};
            rhi::TextureHandle white = MakeWhiteTexture(device, whiteView);
            const auto unlit = [&](StringView name, Float4 colour)
            {
                RefPtr<materials::Material> material = materials::CreateUnlit(name, colour);
                material->SetDefaultTexture(u8"AlbedoMap", whiteView);
                return material;
            };
            RefPtr<materials::Material> red = unlit(u8"probe.red", Float4{1, 0, 0, 1});
            RefPtr<materials::Material> green = unlit(u8"probe.green", Float4{0, 1, 0, 1});
            RefPtr<materials::Material> shimmer = materials::MaterialBuilder(u8"shimmer")
                                                      .Shader(kShaderName)
                                                      .VertexLayout(materials::VertexLayoutType::Mesh)
                                                      .Blend(materials::BlendMode::Distortion)
                                                      .Float(u8"DistortionStrength", strength)
                                                      .Build();
            CHECK(CategoryForMaterial(shimmer.Get()) == RenderCategories::Distortion);
            RefPtr<geometry::StaticMesh> wallHalf = geometry::Primitives::Quad(DefaultAllocator(), 3.0f, 6.0f);
            RefPtr<geometry::StaticMesh> sheet = geometry::Primitives::Quad(DefaultAllocator(), 8.0f, 8.0f);

            ExtractedScene scene{DefaultAllocator()};
            const auto add = [&](geometry::StaticMesh* mesh, Float3 position, materials::Material* material)
            {
                MeshRenderData* rd = scene.Add<MeshRenderData>();
                rd->world = Float4x4::Translation(position);
                rd->worldCenter = position;
                rd->worldRadius = 6.0f;
                rd->mesh = mesh;
                rd->material = material;
                rd->rendererId = meshRenderer.RendererId();
                rd->category = CategoryForMaterial(material);
            };
            add(wallHalf.Get(), Float3{-1.5f, 0.0f, 0.0f}, red.Get());
            add(wallHalf.Get(), Float3{1.5f, 0.0f, 0.0f}, green.Get());
            add(sheet.Get(), Float3{0.0f, 0.0f, 1.0f}, shimmer.Get());

            ViewCamera camera;
            camera.view = Float4x4::LookAtRH(Float3{0, 0, kCameraZ}, Float3{0, 0, 0}, Float3{0, 1, 0});
            camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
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
            const u8* p = img.At(kProbeX, kSize / 2);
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
        }
        host.Shutdown();
        return pixel;
    }
}

TEST_CASE("distortion surface: a mesh moves the picture behind it by its material's strength")
{
    rhi::Backend* vulkan = nullptr;
    (void)rhi::vk::CreateBackend(rhi::vk::VkBackendDesc{}, vulkan);
    rhi::Device* device = vulkan != nullptr ? testsupport::MakeTestDevice(vulkan) : nullptr;
    if (device == nullptr)
    {
        MESSAGE("Vulkan unavailable - distortion surface probe skipped");
        if (vulkan != nullptr)
        {
            vulkan->Destroy();
        }
        return;
    }
    {
        const Array<pipeline::ShaderCheckProgram> programs = Cook();
        // 1.15 world units at four from the camera is more than the probe's distance from the split.
        const FixedArray<u8, 4> bent = Probe(*device, programs, 1.15f);
        INFO("moved right ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
        CHECK((bent[1] > 100 && bent[0] < 50)); // green

        const FixedArray<u8, 4> still = Probe(*device, programs, 0.0f);
        INFO("no strength ", static_cast<u32>(still[0]), ", ", static_cast<u32>(still[1]));
        CHECK((still[0] > 100 && still[1] < 50)); // red
    }
    device->Destroy();
    vulkan->Destroy();
}
#endif
