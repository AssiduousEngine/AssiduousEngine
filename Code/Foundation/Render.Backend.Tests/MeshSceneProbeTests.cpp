// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The mesh scene's batch path against the item path, on the GPU: a few cubes of two meshes and two
// materials, some off the view, drawn once from the view's items and once from a retained mesh
// scene holding the same meshes (the items it draws left out of the opaque pass and the depth
// prepass). The two images are the same, and an empty mesh scene draws nothing of those cubes, so
// the items really were left out.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.rhi;
import foundation.rhi.vulkan;
import foundation.rhi.webgpu;
import foundation.rhi.testsupport;
import foundation.geometry;
import foundation.materials;
import foundation.materials.pipelinecache;
import foundation.shaders;
import foundation.shaders.system;
import foundation.render;
import foundation.rendergraph;

using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace testsupport = foundation::rhi::testsupport;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace shaders = foundation::shaders;

namespace
{
    constexpr u32 kSize = 128;

    enum class Path
    {
        Items,       // every cube drawn from the view's items
        MeshScene,   // the same cubes drawn from a mesh scene's batches
        EmptyScene,  // a mesh scene with nothing in it: the cubes' items are still left out
    };

    struct Image
    {
        bool valid = false;
        Array<u8> rgba;
        u32 lit = 0;
    };

    Image Render(rhi::Device& device, Path path)
    {
        Image image;
        shaders::ShaderSystemHost host{DefaultAllocator()};
        if (!host.Initialize(device, testsupport::DataFileSystem()))
        {
            return image;
        }
        {
            shaders::ShaderSystem& shaderSystem = *host.System();
            materials::PipelineStateCache psoCache(shaderSystem, device);
            materials::MaterialSystem materialSystem;
            REQUIRE(materialSystem.Initialize(device).IsOk());
            MeshRenderer meshRenderer(DefaultAllocator(), device, shaderSystem, psoCache, materialSystem, 2);
            REQUIRE(meshRenderer.Initialize().IsOk());
            RendererRegistry registry;
            registry.Register(&meshRenderer);
            RenderFrame frame(DefaultAllocator(), device, registry, 2);

            RefPtr<geometry::StaticMesh> small = geometry::Primitives::Cube(DefaultAllocator(), 0.8f);
            RefPtr<geometry::StaticMesh> large = geometry::Primitives::Cube(DefaultAllocator(), 1.4f);
            RefPtr<materials::Material> warm = materials::CreatePBR(u8"scene.warm", Float4{0.9f, 0.5f, 0.2f, 1}, 0, 0.8f);
            RefPtr<materials::Material> cool = materials::CreatePBR(u8"scene.cool", Float4{0.2f, 0.5f, 0.9f, 1}, 0, 0.8f);
            struct Cube
            {
                geometry::StaticMesh* mesh;
                materials::Material* material;
                Float3 at;
            };
            const Cube cubes[] = {
                {small.Get(), warm.Get(), Float3{-2.0f, -1.0f, -6.0f}}, {small.Get(), warm.Get(), Float3{0.0f, -1.0f, -6.0f}},
                {small.Get(), cool.Get(), Float3{2.0f, -1.0f, -6.0f}},  {large.Get(), warm.Get(), Float3{-1.5f, 1.2f, -8.0f}},
                {large.Get(), cool.Get(), Float3{1.5f, 1.2f, -8.0f}},   {small.Get(), warm.Get(), Float3{0.0f, 0.0f, 20.0f}}, // behind
            };

            ExtractedScene scene{DefaultAllocator()};
            scene.SetAmbient(Float3{0.6f, 0.6f, 0.6f});
            MeshScene meshes{DefaultAllocator()};
            u64 entity = 1;
            for (const Cube& cube : cubes)
            {
                const Float4x4 world = Float4x4::Translation(cube.at);
                MeshRenderData* rd = scene.Add<MeshRenderData>();
                REQUIRE(rd != nullptr);
                rd->world = world;
                rd->mesh = cube.mesh;
                rd->material = cube.material;
                rd->rendererId = meshRenderer.RendererId();
                rd->category = RenderCategories::Opaque;
                rd->worldCenter = TransformPoint(cube.mesh->bounds.Center(), world);
                rd->worldRadius = Length(cube.mesh->bounds.Extents());
                rd->worldBounds = TransformAABB(cube.mesh->bounds, world);
                rd->sortBatchKey = BatchKey(cube.mesh, cube.material);
                rd->entityId = entity;
                if (path == Path::MeshScene)
                {
                    materials::Material* slots[1] = {cube.material};
                    MeshObjectDescription description;
                    description.mesh = cube.mesh;
                    description.materials = Span<materials::Material* const>{slots, 1};
                    description.entityId = entity;
                    REQUIRE(meshes.Add(description, world, cube.mesh->bounds).IsAssigned());
                }
                ++entity;
            }

            ViewCamera camera;
            camera.view = Float4x4::LookAtRH(Float3{0, 0, 0}, Float3{0, 0, -1}, Float3{0, 1, 0});
            camera.projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
            camera.farZ = 100.0f;
            camera.position = Float3{0, 0, 0};

            rhi::TextureDesc td{};
            td.format = rhi::TextureFormat::RGBA8Unorm;
            td.width = kSize;
            td.height = kSize;
            td.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySrc;
            td.label = u8"meshscene.target";
            rhi::TextureHandle target{};
            REQUIRE(device.CreateTexture(td, target).IsOk());
            rhi::TextureViewDesc vd{};
            vd.format = rhi::TextureFormat::RGBA8Unorm;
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
                RenderView* view = frame.AddView(scene, camera, settings, targetView, rhi::TextureFormat::RGBA8Unorm, kSize, kSize);
                REQUIRE(view != nullptr);
                if (path != Path::Items)
                {
                    view->SetMeshScene(&meshes);
                }
                frame.End();
                meshes.BeginFrame();
                rhi::CommandBuffer* commandBuffer = encoder->Finish();
                REQUIRE(commandBuffer != nullptr);
                rhi::CommandBuffer* commandBuffers[] = {commandBuffer};
                queue->Submit(Span<rhi::CommandBuffer* const>(commandBuffers, 1), fence, i + 1);
                REQUIRE(fence->Wait(i + 1, ~0ull));
                pool->DestroyEncoder(encoder);
            }
            const testsupport::CapturedImage img = testsupport::Readback(device, target, kSize, kSize);
            REQUIRE(img.valid);
            image.rgba.Resize(static_cast<usize>(kSize) * kSize * 4u);
            for (u32 y = 0; y < kSize; ++y)
            {
                for (u32 x = 0; x < kSize; ++x)
                {
                    const u8* p = img.At(x, y);
                    u8* q = &image.rgba[(static_cast<usize>(y) * kSize + x) * 4u];
                    for (u32 c = 0; c < 4; ++c)
                        q[c] = p[c];
                    image.lit += (static_cast<u32>(p[0]) + p[1] + p[2] > 30) ? 1u : 0u;
                }
            }
            image.valid = true;
            meshRenderer.ForgetMeshScene(meshes);
            device.WaitIdle();
            device.DestroyFence(fence);
            device.DestroyCommandPool(pool);
            device.DestroyTextureView(targetView);
            device.DestroyTexture(target);
        }
        return image;
    }

    void ProbeBackend(rhi::Device& device, const char* name)
    {
        CAPTURE(name);
        const Image items = Render(device, Path::Items);
        const Image batched = Render(device, Path::MeshScene);
        const Image empty = Render(device, Path::EmptyScene);
        REQUIRE(items.valid);
        REQUIRE(batched.valid);
        REQUIRE(empty.valid);
        CHECK(items.lit > kSize * kSize / 20u); // the cubes are on screen
        // The same image, pixel for pixel within a step of rounding.
        u32 differing = 0;
        for (usize i = 0; i < items.rgba.Size(); ++i)
        {
            const i32 d = static_cast<i32>(items.rgba[i]) - static_cast<i32>(batched.rgba[i]);
            differing += (d > 2 || d < -2) ? 1u : 0u;
        }
        CHECK(differing == 0u);
        CHECK(batched.lit == items.lit);
        CHECK(empty.lit == 0u); // the items the batch path draws were left out
    }
}

TEST_CASE("mesh scene probe: a camera view drawn from a mesh scene's batches matches the view drawn from its items - Vulkan + WebGPU")
{
    rhi::Backend* vulkan = nullptr;
    (void)rhi::vk::CreateBackend(rhi::vk::VkBackendDesc{}, vulkan);
    rhi::Backend* webgpu = nullptr;
    (void)rhi::webgpu::CreateBackend(rhi::webgpu::WebGpuBackendDesc{}, webgpu, DefaultAllocator());
    if (rhi::Device* device = vulkan != nullptr ? testsupport::MakeTestDevice(vulkan) : nullptr)
    {
        ProbeBackend(*device, "vulkan");
        device->Destroy();
    }
    else
    {
        MESSAGE("Vulkan unavailable - vulkan mesh scene probe skipped");
    }
    if (rhi::Device* device = webgpu != nullptr ? testsupport::MakeTestDevice(webgpu) : nullptr)
    {
        ProbeBackend(*device, "webgpu");
        device->Destroy();
    }
    else
    {
        MESSAGE("WebGPU unavailable - webgpu mesh scene probe skipped");
    }
    if (vulkan != nullptr)
    {
        vulkan->Destroy();
    }
    if (webgpu != nullptr)
    {
        webgpu->Destroy();
    }
}
