// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A mesh or an instanced set that casts no shadow: the switch reaches its draw, is saved with the
// scene, and a record saved before the switch reads as casting.

#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;
import foundation.scene;
import foundation.scene.resource;
import foundation.resource;
import foundation.geometry;
import foundation.geometry.resource;
import foundation.materials;
import foundation.materials.resource;
import foundation.render;
import engine.render;

using namespace foundation::core;
using namespace engine::render;
using namespace foundation::render;
namespace scene = foundation::scene;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;

TEST_CASE("cast shadows: a mesh and an instanced set that cast none draw items that are no casters")
{
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    auto* sets = scene.AddSystem<InstancedMeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> lit = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();

    MeshComponent& casting = meshes->Add(scene.CreateEntity(u8"wall"));
    casting.mesh = cube;
    casting.SetMaterial(lit);
    MeshComponent& ghost = meshes->Add(scene.CreateEntity(u8"ghost"));
    ghost.mesh = cube;
    ghost.SetMaterial(lit);
    ghost.castShadows = false;
    InstancedMeshComponent& grass = sets->Add(scene.CreateEntity(u8"grass"));
    grass.mesh = cube;
    grass.SetMaterial(lit);
    grass.castShadows = false;
    scene.UpdateTransforms();

    ExtractedScene snapshot{DefaultAllocator()};
    ExtractSceneInto(scene, snapshot);
    ExtractInstancedMeshesInto(scene, snapshot);
    u32 casters = 0;
    u32 others = 0;
    for (RenderData* item : snapshot.Items())
    {
        REQUIRE(item != nullptr);
        (item->castShadows ? casters : others) += 1;
        if (item->castShadows)
        {
            CHECK(item->entityId == PackEntity(scene.FindEntityByName(u8"wall")));
        }
    }
    CHECK(casters == 1u);
    CHECK(others == 2u);
}

TEST_CASE("cast shadows: the switch is saved with the scene")
{
    RegisterRenderComponentReflection(); // the records carry the types' data versions
    MemoryStream blob;
    {
        scene::Scene scene{DefaultAllocator()};
        scene.AddSystem<MeshComponentManager>()->Add(scene.CreateEntity(u8"ghost")).castShadows = false;
        scene.AddSystem<InstancedMeshComponentManager>()->Add(scene.CreateEntity(u8"grass")).castShadows = false;
        BinarySerializer ar(blob, SerializeMode::Write);
        scene::SerializeScene(ar, scene);
        REQUIRE(ar.IsOk());
    }
    scene::Scene loaded{DefaultAllocator()};
    auto* meshes = loaded.AddSystem<MeshComponentManager>();
    auto* sets = loaded.AddSystem<InstancedMeshComponentManager>();
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer ar(blob, SerializeMode::Read);
    scene::SerializeScene(ar, loaded);
    REQUIRE(ar.IsOk());
    const MeshComponent* mesh = meshes->Get(loaded.FindEntityByName(u8"ghost"));
    const InstancedMeshComponent* set = sets->Get(loaded.FindEntityByName(u8"grass"));
    REQUIRE(mesh != nullptr);
    REQUIRE(set != nullptr);
    CHECK_FALSE(mesh->castShadows);
    CHECK_FALSE(set->castShadows);
}

TEST_CASE("cast shadows: a mesh record saved before the switch reads as casting")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<MeshComponent>();
    CHECK(type.dataVersion == 6u);
    CHECK(type.minReadDataVersion == 5u);
    // A v5 record's fields, then a value past them, which reading the record must not consume.
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        foundation::resource::Ref<geometry::StaticMesh> mesh;
        Array<foundation::resource::Ref<materials::Material>> slots;
        Color color{1.0f, 1.0f, 1.0f, 1.0f};
        bool visible = true;
        f32 fade = 0.25f;
        f32 lodBias = 0.0f;
        i32 forceLod = -1;
        u32 trailing = 77;
        foundation::core::Serialize(writer, "mesh", mesh);
        foundation::core::Serialize(writer, "materials", slots);
        foundation::core::Serialize(writer, "color", color);
        foundation::core::Serialize(writer, "visible", visible);
        foundation::core::Serialize(writer, "fade", fade);
        foundation::core::Serialize(writer, "lodBias", lodBias);
        foundation::core::Serialize(writer, "forceLod", forceLod);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(blob, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, 5}};
    reader.PushVersionScope(chain, 1);
    MeshComponent component;
    Serialize(reader, component);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(component.castShadows);
    CHECK(component.fade == doctest::Approx(0.25f));
    u32 after = 0;
    foundation::core::Serialize(reader, "trailing", after);
    CHECK(after == 77u);
}

TEST_CASE("cast shadows: an instanced set record saved before the switch reads as casting")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<InstancedMeshComponent>();
    CHECK(type.dataVersion == 2u);
    CHECK(type.minReadDataVersion == 1u);
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        foundation::resource::Ref<geometry::StaticMesh> mesh;
        Array<foundation::resource::Ref<materials::Material>> slots;
        Array<Float4x4> instances;
        instances.PushBack(Float4x4::Identity());
        instances.PushBack(Float4x4::Translation(Float3{2, 0, 0}));
        Color color{1.0f, 1.0f, 1.0f, 1.0f};
        Array<Color> tints;
        bool visible = true;
        u8 policy = static_cast<u8>(PoseAssignment::Unison);
        Array<u32> poseIndices;
        Array<u32> instanceClips;
        u32 trailing = 77;
        foundation::core::Serialize(writer, "mesh", mesh);
        foundation::core::Serialize(writer, "materials", slots);
        foundation::core::Serialize(writer, "instances", instances);
        foundation::core::Serialize(writer, "color", color);
        foundation::core::Serialize(writer, "tints", tints);
        foundation::core::Serialize(writer, "visible", visible);
        foundation::core::Serialize(writer, "poseAssignment", policy);
        foundation::core::Serialize(writer, "poseIndices", poseIndices);
        foundation::core::Serialize(writer, "instanceClips", instanceClips);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(blob, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, 1}};
    reader.PushVersionScope(chain, 1);
    InstancedMeshComponent component;
    Serialize(reader, component);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(component.castShadows);
    CHECK(component.Count() == 2u);
    CHECK(component.poseAssignment == PoseAssignment::Unison);
    u32 after = 0;
    foundation::core::Serialize(reader, "trailing", after);
    CHECK(after == 77u);
}
