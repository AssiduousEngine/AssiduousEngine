// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Engine.Composition.Tests - scene export support: the scene stream transcode and the scene
// reference scan every exporting host shares, both over the full manager set.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.scene;
import foundation.scene.resource;
import engine.composition;
import engine.render;
import engine.behavior;
import foundation.script.resource;
using namespace foundation::core;
namespace scene = foundation::scene;
namespace content = foundation::content;

namespace
{
    constexpr StringView kRoot = u8"scratch_scene_export_support";

    void RemoveTree() { (void)RemoveDirectoryRecursive(kRoot); }
}

TEST_CASE("engine.composition: a scene's references and its stream come from the full manager set")
{
    engine::RegisterAllSceneComponentReflection();
    engine::RegisterAllResourceTypes();
    RemoveTree();
    foundation::vfs::NativeFileSystem mount(kRoot, DefaultAllocator());
    content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");

    // A level whose one entity draws a mesh: the reference the scan must report.
    const Guid meshId(StringView(u8"5b1c0de4-2f3a-4c6e-9d10-7a8b9c0d1e2f"));
    content::Instance* level =
        db.RootGroup()->CreateInstance(u8"level", scene::SceneDocument::StaticType());
    REQUIRE(level != nullptr);
    {
        scene::Scene author(DefaultAllocator(), u8"level");
        engine::AddAllSceneManagers(author);
        const scene::EntityHandle entity = author.CreateEntity(u8"rock");
        author.GetSystem<engine::render::MeshComponentManager>()->Add(entity).mesh.SetId(meshId);
        REQUIRE(scene::SaveScene(author, *level).IsOk());
    }

    CHECK(engine::IsSceneLike(*level));

    Array<Guid> resources;
    Array<Guid> prefabs;
    REQUIRE(engine::ScanSceneReferences(DefaultAllocator(), *level, db, resources, prefabs));
    REQUIRE(resources.Size() == 1u);
    CHECK(resources[0] == meshId);
    CHECK(prefabs.IsEmpty());

    HashMap<Guid, Array<byte>> streams;
    engine::CollectSceneStreams(DefaultAllocator(), *db.RootGroup(), streams);
    CHECK(streams.Size() == 1u);
    const Array<byte>* binary = streams.Find(level->Id());
    REQUIRE(binary != nullptr);
    CHECK(!binary->IsEmpty());

    RemoveTree();
}

// A script property holding an asset is a reference a pruned export follows, though the scene never
// binds it: a behaviour's override and the Level's. An entity override's guid is the scene's, not
// an asset, and an asset nothing names stays out. The behaviour itself is code: it is reported by
// its key, with the entity it is on, and its class's id is no resource.
TEST_CASE("engine.composition: the scan reaches the assets a script's properties name")
{
    engine::RegisterAllSceneComponentReflection();
    engine::RegisterAllResourceTypes();
    RemoveTree();
    foundation::vfs::NativeFileSystem mount(kRoot, DefaultAllocator());
    content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
    const foundation::script::BehaviorClassKey dropper{String(u8"luau"), String(u8"Scripts/Dropper.luau")};
    const Guid pickup(StringView(u8"7a1c0de4-2f3a-4c6e-9d10-7a8b9c0d1e02"));
    const Guid theme(StringView(u8"7a1c0de4-2f3a-4c6e-9d10-7a8b9c0d1e03"));
    const Guid unused(StringView(u8"7a1c0de4-2f3a-4c6e-9d10-7a8b9c0d1e04"));
    content::Instance* level = db.RootGroup()->CreateInstance(u8"level", scene::SceneDocument::StaticType());
    REQUIRE(level != nullptr);
    {
        scene::Scene author(DefaultAllocator(), u8"level");
        engine::AddAllSceneManagers(author);
        const scene::EntityHandle spawner = author.CreateEntity(u8"Spawner");
        engine::behavior::BehaviorComponent& scripts = author.GetSystem<engine::behavior::BehaviorComponentManager>()->Add(spawner);
        engine::behavior::AttachedBehavior behavior;
        behavior.SetClass(dropper);
        foundation::script::BehaviorPropertyValue drop;
        drop.kind = foundation::script::BehaviorPropertyType::Asset;
        drop.guid = pickup;
        behavior.SetOverride(foundation::script::BehaviorPropertyNameHash(u8"drop"), drop);
        foundation::script::BehaviorPropertyValue target;
        target.kind = foundation::script::BehaviorPropertyType::Entity;
        target.guid = unused;
        behavior.SetOverride(foundation::script::BehaviorPropertyNameHash(u8"target"), target);
        scripts.behaviors.PushBack(Move(behavior));
        foundation::script::BehaviorPropertyValue music;
        music.kind = foundation::script::BehaviorPropertyType::Asset;
        music.guid = theme;
        author.GetSystem<engine::behavior::SceneBehaviorSystem>()->Settings().SetOverride(
            foundation::script::BehaviorPropertyNameHash(u8"music"), music);
        REQUIRE(scene::SaveScene(author, *level).IsOk());
    }

    Array<Guid> resources;
    Array<Guid> prefabs;
    Array<foundation::script::BehaviorUse> behaviors;
    REQUIRE(engine::ScanSceneReferences(DefaultAllocator(), *level, db, resources, prefabs, &behaviors));
    const auto has = [&resources](const Guid& id)
    {
        for (const Guid& r : resources)
        {
            if (r == id)
            {
                return true;
            }
        }
        return false;
    };
    CHECK_FALSE(has(dropper.Id())); // the class is code, named by its key: no asset
    REQUIRE(behaviors.Size() == 1u);
    CHECK(behaviors[0].key == dropper);
    CHECK(behaviors[0].entity == u8"Spawner");
    CHECK(has(pickup));  // the prefab a behaviour's override names
    CHECK(has(theme));   // the asset the Level's override names
    CHECK_FALSE(has(unused)); // an entity override names no asset
    RemoveTree();
}


// A placed prefab instance's own override is the scene's reference: the scan spawns the instances
// with their overrides before it collects, so an asset one placement names (a script property set
// on it alone) is reached, the placed prefab's id is still reported, and its own content comes too.
TEST_CASE("engine.composition: the scan reaches the assets a placed prefab's overrides name")
{
    engine::RegisterAllSceneComponentReflection();
    engine::RegisterAllResourceTypes();
    RemoveTree();
    foundation::vfs::NativeFileSystem mount(kRoot, DefaultAllocator());
    content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
    const foundation::script::BehaviorClassKey dropper{String(u8"luau"), String(u8"Scripts/Dropper.luau")};
    const Guid inPrefab(StringView(u8"8b1c0de4-2f3a-4c6e-9d10-7a8b9c0d1e02"));
    const Guid onPlacement(StringView(u8"8b1c0de4-2f3a-4c6e-9d10-7a8b9c0d1e03"));
    const u64 drop = foundation::script::BehaviorPropertyNameHash(u8"drop");
    const auto asset = [](const Guid& id)
    {
        foundation::script::BehaviorPropertyValue v;
        v.kind = foundation::script::BehaviorPropertyType::Asset;
        v.guid = id;
        return v;
    };

    // The prefab: a body whose behaviour's own override names one asset.
    content::Instance* crate = db.RootGroup()->CreateInstance(u8"crate", scene::PrefabDocument::StaticType());
    REQUIRE(crate != nullptr);
    {
        scene::Scene author(DefaultAllocator(), u8"crate");
        engine::AddAllSceneManagers(author);
        const scene::EntityHandle body = author.CreateEntity(u8"Body");
        engine::behavior::AttachedBehavior behavior;
        behavior.SetClass(dropper);
        behavior.SetOverride(drop, asset(inPrefab));
        author.GetSystem<engine::behavior::BehaviorComponentManager>()->Add(body).behaviors.PushBack(Move(behavior));
        MemoryStream payload;
        REQUIRE(scene::CapturePrefab(author, body, payload).IsOk());
        REQUIRE(crate->WriteData(u8"scene", payload.Bytes()).IsOk());
    }
    // The scene: one placement of it, its override naming another asset.
    content::Instance* level = db.RootGroup()->CreateInstance(u8"level", scene::SceneDocument::StaticType());
    REQUIRE(level != nullptr);
    {
        scene::Scene authored(DefaultAllocator(), u8"level");
        engine::AddAllSceneManagers(authored);
        UniquePtr<IStream> payload = crate->ReadData(u8"scene");
        REQUIRE(payload);
        const scene::EntityHandle placed = scene::SpawnPrefab(authored, *payload, crate->Id());
        REQUIRE(placed.IsAssigned());
        REQUIRE(authored.PrefabInstanceCount() == 1u);
        engine::behavior::AttachedBehavior& behavior =
            authored.GetSystem<engine::behavior::BehaviorComponentManager>()->Edit(placed)->behaviors[0];
        const engine::behavior::BehaviorPropertyOverride* inherited = behavior.FindOverride(drop);
        REQUIRE(inherited != nullptr);
        CHECK(inherited->value.guid == inPrefab); // the placement starts as the prefab
        behavior.SetOverride(drop, asset(onPlacement));
        REQUIRE(scene::SaveScene(authored, *level).IsOk());
    }

    Array<Guid> resources;
    Array<Guid> prefabs;
    Array<foundation::script::BehaviorUse> behaviors;
    REQUIRE(engine::ScanSceneReferences(DefaultAllocator(), *level, db, resources, prefabs, &behaviors));
    REQUIRE(prefabs.Size() == 1u);
    CHECK(prefabs[0] == crate->Id()); // the placed prefab's id, as before
    const auto has = [&resources](const Guid& id)
    {
        for (const Guid& r : resources)
        {
            if (r == id)
            {
                return true;
            }
        }
        return false;
    };
    CHECK(has(onPlacement)); // the asset the placement's override names
    CHECK_FALSE(has(dropper.Id())); // code, named by its key
    REQUIRE(behaviors.Size() == 1u); // the placement's behaviour, by its key
    CHECK(behaviors[0].key == dropper);
    CHECK(behaviors[0].entity == u8"Body");
    RemoveTree();
}
