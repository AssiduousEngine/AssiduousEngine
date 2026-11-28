// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The mesh scene's batch path against the item path, on the GPU: a few cubes of two meshes and two
// materials on a ground, some off the view, two half faded, two split by category (a blended half
// and an opaque one, an opaque half and a masked one), two with a colour of their own, two of one
// skinned mesh in poses of their own, under a sun that casts their shadows, drawn once from
// the view's items and once from a retained mesh scene holding the same meshes (the items it draws
// left out of the opaque pass, the depth prepass, the shadow casters and the pick pass). The two
// images are the same, shadows and all; the picks over a grid of pixels name the same entities;
// and an empty mesh scene draws nothing of those meshes, so the items really were left out. A second
// scene, the same cubes moved, draws in the same frames into a target of its own from a mesh scene of
// its own, and matches its items too.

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
        EmptyScene,  // a mesh scene with nothing in it: the cubes' items are still left out (blended
                     // halves, which stay items, are not added)
    };

    constexpr u32 kPickGrid = 8; // picks over an 8 x 8 grid of pixels

    struct Image
    {
        bool valid = false;
        Array<u8> rgba;
        Array<u8> otherRgba; // the second scene's view, drawn in the same frames
        u32 lit = 0;
        // Each grid pixel's pick: the nearest entity's index + 1 (0 for none) and generation.
        u32 pickIndex[kPickGrid * kPickGrid] = {};
        u32 pickGeneration[kPickGrid * kPickGrid] = {};
        u32 picksAnswered = 0;
    };

    // A box's world sphere radius, as extraction and the mesh scene measure it.
    f32 WorldBoundsRadiusOf(const AABB& local, const Float4x4& world)
    {
        const f32 sx = Length(Float3{world.m[0][0], world.m[0][1], world.m[0][2]});
        const f32 sy = Length(Float3{world.m[1][0], world.m[1][1], world.m[1][2]});
        const f32 sz = Length(Float3{world.m[2][0], world.m[2][1], world.m[2][2]});
        return Length(local.Extents()) * Max(sx, Max(sy, sz));
    }

    // A cube whose every vertex follows bone 0: its palette moves it.
    RefPtr<geometry::SkinnedMesh> SkinnedCube(f32 size)
    {
        RefPtr<geometry::SkinnedMesh> skinned = MakeRef<geometry::SkinnedMesh>(DefaultAllocator());
        RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), size);
        geometry::VertexSkinning one{};
        one.weights = Float4{1, 0, 0, 0};
        for (const geometry::StaticMeshVertex& v : cube->vertices)
        {
            skinned->vertices.PushBack(v);
            skinned->skinning.PushBack(one);
        }
        skinned->indices.Resize(cube->indices.Count());
        for (u32 k = 0; k < cube->indices.Count(); ++k)
        {
            skinned->indices.Add(cube->indices.Get(k));
        }
        skinned->bounds = cube->bounds;
        skinned->subMeshes.PushBack(geometry::SubMesh{0, static_cast<i32>(cube->indices.Count()), 0, geometry::PrimitiveType::Triangles});
        return skinned;
    }

    Image Render(rhi::Device& device, Path path, bool sunShadows)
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
            ShadowSystem shadows(device, 2u);
            REQUIRE(shadows.Initialize().IsOk());
            // Declared before the frame, so destroyed after it (readback buffers outlive the graph).
            PickSystem pick(DefaultAllocator(), device, /*framesInFlight*/ 2);
            RenderFrame frame(DefaultAllocator(), device, registry, 2, nullptr, nullptr, &shadows);
            frame.SetPick(&pick);

            RefPtr<geometry::StaticMesh> small = geometry::Primitives::Cube(DefaultAllocator(), 0.8f);
            RefPtr<geometry::StaticMesh> large = geometry::Primitives::Cube(DefaultAllocator(), 1.4f);
            RefPtr<materials::Material> warm = materials::CreatePBR(u8"scene.warm", Float4{0.9f, 0.5f, 0.2f, 1}, 0, 0.8f);
            RefPtr<materials::Material> cool = materials::CreatePBR(u8"scene.cool", Float4{0.2f, 0.5f, 0.9f, 1}, 0, 0.8f);
            RefPtr<geometry::StaticMesh> ground = geometry::Primitives::Plane(DefaultAllocator(), 30.0f, 30.0f);
            RefPtr<materials::Material> grey = materials::CreatePBR(u8"scene.ground", Float4{0.7f, 0.7f, 0.7f, 1}, 0, 0.9f);
            struct Cube
            {
                geometry::StaticMesh* mesh;
                materials::Material* material;
                Float3 at;
                f32 fade = 0.0f; // > 0: dissolved by the screen-door dither, drawn masked
                materials::Material* second = nullptr; // a second slot: the pane's other half
                const MaterialPropertyOverride* overrides = nullptr; // one property of its own
                const Float4x4* pose = nullptr; // a skinned cube's palette (one bone), and the frame before's
            };
            RefPtr<geometry::SkinnedMesh> skinnedCube = SkinnedCube(0.7f);
            const AABB posedBox = AABB::FromCenterExtents(Float3{0, 0, 0}, Float3{1.4f, 1.4f, 1.4f});
            // Two poses of one skinned mesh: one lifted and turned, one pushed aside.
            const Float4x4 poses[2] = {Float4x4::RotationY(0.6f) * Float4x4::Translation(Float3{0.0f, 0.5f, 0.0f}),
                                       Float4x4::Translation(Float3{0.4f, 0.0f, 0.0f})};
            MaterialPropertyOverride reddish;
            reddish.size = sizeof(Float4);
            reddish.name = String(u8"BaseColor");
            reddish.value = Float4{0.9f, 0.1f, 0.1f, 1.0f};
            MaterialPropertyOverride greenish = reddish;
            greenish.value = Float4{0.1f, 0.9f, 0.1f, 1.0f};
            // A cube of two submeshes, half each, for meshes whose slots draw in two categories.
            RefPtr<geometry::StaticMesh> pane = geometry::Primitives::Cube(DefaultAllocator(), 0.9f);
            pane->subMeshes.Clear();
            pane->subMeshes.PushBack(geometry::SubMesh{0, 18, 0, geometry::PrimitiveType::Triangles});
            pane->subMeshes.PushBack(geometry::SubMesh{18, 18, 1, geometry::PrimitiveType::Triangles});
            RefPtr<materials::Material> glass = materials::CreatePBR(u8"scene.glass", Float4{0.3f, 0.9f, 0.4f, 0.5f}, 0, 0.3f);
            glass->pipeline.blendMode = materials::BlendMode::AlphaBlend;
            glass->pipeline.depthMode = materials::DepthMode::ReadOnly;
            RefPtr<materials::Material> cutout = materials::CreatePBR(u8"scene.cutout", Float4{0.9f, 0.9f, 0.3f, 1}, 0, 0.6f);
            cutout->pipeline.blendMode = materials::BlendMode::Masked;
            const Cube cubes[] = {
                {small.Get(), warm.Get(), Float3{-2.0f, -1.0f, -6.0f}}, {small.Get(), warm.Get(), Float3{0.0f, -1.0f, -6.0f}},
                {small.Get(), cool.Get(), Float3{2.0f, -1.0f, -6.0f}},  {large.Get(), warm.Get(), Float3{-1.5f, 1.2f, -8.0f}},
                {large.Get(), cool.Get(), Float3{1.5f, 1.2f, -8.0f}},   {small.Get(), warm.Get(), Float3{0.0f, 0.0f, 20.0f}}, // behind
                {ground.Get(), grey.Get(), Float3{0.0f, -1.6f, -8.0f}},
                {small.Get(), cool.Get(), Float3{-0.6f, 0.6f, -5.0f}, 0.5f}, // half faded
                {small.Get(), cool.Get(), Float3{0.9f, 0.4f, -5.0f}, 0.25f}, // the same batch, its own fade
                {pane.Get(), glass.Get(), Float3{-2.4f, 0.8f, -6.0f}, 0.0f, warm.Get()},   // blended and opaque
                {pane.Get(), cool.Get(), Float3{2.4f, 0.8f, -6.0f}, 0.0f, cutout.Get()},   // opaque and masked
                {small.Get(), warm.Get(), Float3{-1.0f, -0.2f, -4.5f}, 0.0f, nullptr, &reddish},  // its own colour
                {small.Get(), warm.Get(), Float3{1.0f, -0.2f, -4.5f}, 0.0f, nullptr, &greenish}, // another
                {skinnedCube.Get(), cool.Get(), Float3{-3.0f, -0.6f, -7.0f}, 0.0f, nullptr, nullptr, &poses[0]}, // skinned
                {skinnedCube.Get(), cool.Get(), Float3{3.0f, -0.6f, -7.0f}, 0.0f, nullptr, nullptr, &poses[1]},  // its own pose
            };
            RefPtr<materials::Material> slotRefs[sizeof(cubes) / sizeof(cubes[0])][2];

            // A scene of those cubes, moved by `shift`, its entities numbered from `entity`; its mesh
            // scene holds the same meshes on the batch path.
            const auto fill = [&](ExtractedScene& scene, MeshScene& meshes, Float3 shift, u64 entity)
            {
                scene.SetAmbient(Float3{0.2f, 0.2f, 0.2f});
                GpuLight sun;
                sun.type = 0.0f;
                sun.directionWS = Normalized(Float3{0.6f, -1.0f, 0.3f});
                sun.intensity = 3.0f;
                sun.shadowIndex = sunShadows ? 0.0f : -1.0f;
                sun.shadowStrength = 1.0f;
                scene.AddLight(sun);
                if (sunShadows)
                {
                    DirectionalShadow ds;
                    ds.direction = sun.directionWS;
                    ds.valid = true;
                    scene.SetDirectionalShadow(ds);
                }
                for (usize c = 0; c < sizeof(cubes) / sizeof(cubes[0]); ++c)
                {
                    const Cube& cube = cubes[c];
                    const Float4x4 world = Float4x4::Translation(cube.at + shift);
                    const u64 entityId = EntityTag::Pack(static_cast<u32>(entity), 3u);
                    slotRefs[c][0] = RefPtr<materials::Material>(cube.material);
                    slotRefs[c][1] = RefPtr<materials::Material>(cube.second);
                    const u32 slotCount = cube.second != nullptr ? 2u : 1u;
                    // An item per category its slots draw in, as extraction splits a mesh.
                    const RenderCategory first = MeshSlotCategory(cube.material, cube.fade);
                    RenderCategory categories[2] = {first, first};
                    u32 categoryCount = 1;
                    if (cube.second != nullptr && MeshSlotCategory(cube.second, cube.fade) != first)
                    {
                        categories[categoryCount++] = MeshSlotCategory(cube.second, cube.fade);
                    }
                    for (u32 k = 0; k < categoryCount; ++k)
                    {
                        if (path == Path::EmptyScene && categories[k] == RenderCategories::Transparent)
                        {
                            continue; // a blended half stays an item: only what the batches take is checked gone
                        }
                        // On the batch path, as extraction does with a mesh scene, only the items it does
                        // not draw (a blended half) are made: nothing may lean on the others.
                        if (path == Path::MeshScene && categories[k] != RenderCategories::Transparent)
                        {
                            continue;
                        }
                        MeshRenderData* rd = scene.Add<MeshRenderData>();
                        REQUIRE(rd != nullptr);
                        rd->world = world;
                        rd->mesh = cube.mesh;
                        rd->material = cube.material;
                        if (slotCount > 1)
                        {
                            rd->submeshMaterials = slotRefs[c];
                            rd->submeshMaterialCount = slotCount;
                        }
                        rd->categorySlots = categoryCount > 1;
                        rd->rendererId = meshRenderer.RendererId();
                        rd->category = categories[k];
                        rd->fade = cube.fade;
                        rd->worldCenter = TransformPoint(cube.mesh->bounds.Center(), world);
                        rd->worldRadius = Length(cube.mesh->bounds.Extents());
                        rd->worldBounds = TransformAABB(cube.mesh->bounds, world);
                        rd->sortBatchKey = BatchKey(cube.mesh, cube.material, rd->submeshMaterials, rd->submeshMaterialCount);
                        rd->entityId = entityId;
                        if (cube.pose != nullptr)
                        {
                            rd->boneMatrices = cube.pose;
                            rd->prevBoneMatrices = cube.pose;
                            rd->boneCount = 1;
                            // Posed bounds, as extraction gives a skinned mesh: room for the pose.
                            rd->worldRadius = WorldBoundsRadiusOf(posedBox, world);
                            rd->worldBounds = TransformAABB(posedBox, world);
                        }
                        if (cube.overrides != nullptr)
                        {
                            rd->overrides = cube.overrides;
                            rd->overrideCount = 1;
                            rd->overrideVersion = 1;
                        }
                    }
                    if (path == Path::MeshScene)
                    {
                        materials::Material* slots[2] = {cube.material, cube.second};
                        MeshObjectDescription description;
                        description.mesh = cube.mesh;
                        description.materials = Span<materials::Material* const>{slots, slotCount};
                        description.entityId = entityId;
                        description.fade = cube.fade;
                        description.category = first;
                        if (cube.overrides != nullptr)
                        {
                            description.overrides = Span<const MaterialPropertyOverride>{cube.overrides, 1};
                            description.overrideVersion = 1;
                        }
                        description.skinned = cube.pose != nullptr;
                        const MeshObjectHandle object = meshes.Add(description, world, cube.mesh->bounds);
                        REQUIRE(object.IsAssigned());
                        if (cube.pose != nullptr)
                        {
                            meshes.SetPose(object, MeshPose{cube.pose, cube.pose, 1u});
                            // Posed bounds, as the feeder gives a skinned mesh: room for the pose.
                            meshes.SetTransform(object, world, posedBox);
                        }
                    }
                    ++entity;
                }
            };
            // Two scenes in one frame, each with its own mesh scene, drawn into targets of their own.
            ExtractedScene scene{DefaultAllocator()};
            MeshScene meshes{DefaultAllocator()};
            fill(scene, meshes, Float3{0, 0, 0}, 1);
            ExtractedScene otherScene{DefaultAllocator()};
            MeshScene otherMeshes{DefaultAllocator()};
            fill(otherScene, otherMeshes, Float3{0.7f, 0.3f, -1.0f}, 100);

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
            td.label = u8"meshscene.other";
            rhi::TextureHandle otherTarget{};
            REQUIRE(device.CreateTexture(td, otherTarget).IsOk());
            rhi::TextureViewHandle otherView{};
            REQUIRE(device.CreateTextureView(otherTarget, vd, otherView).IsOk());
            rhi::CommandPool* pool = nullptr;
            REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk());
            rhi::Fence* fence = nullptr;
            REQUIRE(device.CreateFence(0, fence).IsOk());
            rhi::Queue* queue = device.GetQueue(rhi::QueueType::Graphics);
            REQUIRE(queue != nullptr);

            int viewportKey = 0;
            ViewSettings settings;
            settings.viewportKey = &viewportKey;
            settings.clear = rhi::ClearColor::Black();
            settings.targetTexture = target;
            settings.targetFinalState = rhi::ResourceState::CopySrc;
            settings.post.taaEnabled = false;
            settings.post.bloomEnabled = false;
            int otherKey = 0;
            ViewSettings otherSettings = settings;
            otherSettings.viewportKey = &otherKey;
            otherSettings.targetTexture = otherTarget;
            PickRequestId picks[kPickGrid * kPickGrid] = {};
            bool answered[kPickGrid * kPickGrid] = {};
            for (u32 p = 0; p < kPickGrid * kPickGrid; ++p)
            {
                const i32 x = static_cast<i32>((p % kPickGrid) * (kSize / kPickGrid) + kSize / kPickGrid / 2);
                const i32 y = static_cast<i32>((p / kPickGrid) * (kSize / kPickGrid) + kSize / kPickGrid / 2);
                picks[p] = pick.Request(&viewportKey, PickRect{x, y, 1, 1});
                REQUIRE(picks[p] != kInvalidPickRequest);
            }
            // Frame 0 declares the pick passes, frame 2's Begin retires them; four frames in all.
            for (u32 i = 0; i < 4; ++i)
            {
                rhi::CommandEncoder* encoder = nullptr;
                REQUIRE(pool->CreateEncoder(encoder).IsOk());
                settings.targetCurrentState = (i == 0) ? rhi::ResourceState::Undefined : rhi::ResourceState::CopySrc;
                otherSettings.targetCurrentState = settings.targetCurrentState;
                frame.Begin(*encoder, i % 2);
                for (u32 p = 0; p < kPickGrid * kPickGrid; ++p)
                {
                    PickResult result;
                    if (!answered[p] && pick.TryTakeResult(picks[p], result))
                    {
                        answered[p] = true;
                        ++image.picksAnswered;
                        if (!result.hits.IsEmpty())
                        {
                            image.pickIndex[p] = result.hits[0].entityIndex + 1u;
                            image.pickGeneration[p] = result.hits[0].generation;
                        }
                    }
                }
                RenderView* view = frame.AddView(scene, camera, settings, targetView, rhi::TextureFormat::RGBA8Unorm, kSize, kSize);
                REQUIRE(view != nullptr);
                RenderView* other = frame.AddView(otherScene, camera, otherSettings, otherView, rhi::TextureFormat::RGBA8Unorm, kSize, kSize);
                REQUIRE(other != nullptr);
                if (path != Path::Items)
                {
                    view->SetMeshScene(&meshes);
                    other->SetMeshScene(&otherMeshes);
                }
                frame.End();
                meshes.BeginFrame();
                otherMeshes.BeginFrame();
                rhi::CommandBuffer* commandBuffer = encoder->Finish();
                REQUIRE(commandBuffer != nullptr);
                rhi::CommandBuffer* commandBuffers[] = {commandBuffer};
                queue->Submit(Span<rhi::CommandBuffer* const>(commandBuffers, 1), fence, i + 1);
                REQUIRE(fence->Wait(i + 1, ~0ull));
                pool->DestroyEncoder(encoder);
            }
            const testsupport::CapturedImage otherImg = testsupport::Readback(device, otherTarget, kSize, kSize);
            REQUIRE(otherImg.valid);
            image.otherRgba.Resize(static_cast<usize>(kSize) * kSize * 4u);
            for (u32 y = 0; y < kSize; ++y)
                for (u32 x = 0; x < kSize; ++x)
                    for (u32 c = 0; c < 4; ++c)
                        image.otherRgba[(static_cast<usize>(y) * kSize + x) * 4u + c] = otherImg.At(x, y)[c];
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
            meshRenderer.ForgetMeshScene(otherMeshes);
            device.WaitIdle();
            device.DestroyFence(fence);
            device.DestroyCommandPool(pool);
            device.DestroyTextureView(otherView);
            device.DestroyTexture(otherTarget);
            device.DestroyTextureView(targetView);
            device.DestroyTexture(target);
        }
        return image;
    }

    u32 Differing(const Array<u8>& a, const Array<u8>& b)
    {
        u32 differing = 0;
        for (usize i = 0; i < a.Size(); ++i)
        {
            const i32 d = static_cast<i32>(a[i]) - static_cast<i32>(b[i]);
            differing += (d > 2 || d < -2) ? 1u : 0u;
        }
        return differing;
    }
    u32 Differing(const Image& a, const Image& b) { return Differing(a.rgba, b.rgba); }

    void ProbeBackend(rhi::Device& device, const char* name)
    {
        CAPTURE(name);
        const Image items = Render(device, Path::Items, true);
        const Image batched = Render(device, Path::MeshScene, true);
        const Image empty = Render(device, Path::EmptyScene, true);
        const Image unshadowed = Render(device, Path::Items, false);
        REQUIRE(items.valid);
        REQUIRE(batched.valid);
        REQUIRE(empty.valid);
        REQUIRE(unshadowed.valid);
        CHECK(items.lit > kSize * kSize / 20u); // the cubes are on screen
        CHECK(Differing(items, unshadowed) > 100u); // the cubes' shadows show on the ground
        // Every pick answered, the same entity under each pixel either way, and some cubes hit.
        CHECK(items.picksAnswered == kPickGrid * kPickGrid);
        CHECK(batched.picksAnswered == kPickGrid * kPickGrid);
        u32 hits = 0;
        for (u32 p = 0; p < kPickGrid * kPickGrid; ++p)
        {
            CAPTURE(p);
            CHECK(batched.pickIndex[p] == items.pickIndex[p]);
            CHECK(batched.pickGeneration[p] == items.pickGeneration[p]);
            hits += items.pickIndex[p] != 0 ? 1u : 0u;
        }
        CHECK(hits > 10u);
        CHECK(empty.pickIndex[0] == 0u);
        // The same image, pixel for pixel within a step of rounding, shadows included.
        CHECK(Differing(items, batched) == 0u);
        // The second scene, drawn in the same frames from its own mesh scene: its own image, the same both ways.
        CHECK(Differing(items.otherRgba, batched.otherRgba) == 0u);
        CHECK(Differing(items.rgba, items.otherRgba) > 100u);
        CHECK(batched.lit == items.lit);
        CHECK(empty.lit == 0u); // the items the batch path draws were left out
        u32 emptyHits = 0;
        for (u32 p = 0; p < kPickGrid * kPickGrid; ++p)
            emptyHits += empty.pickIndex[p] != 0 ? 1u : 0u;
        CHECK(emptyHits == 0u); // and out of the pick pass
    }
}

TEST_CASE("mesh scene probe: a camera view drawn from a mesh scene's batches matches the view drawn from its items, shadows and picks too - Vulkan + WebGPU")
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
