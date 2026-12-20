// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Clip events that play effects as data: the event a clip passes spawns its prefab at the bone,
// staying where it started or following the bone, through the animation subsystem.
#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;
import foundation.animation;
import foundation.vfs;
import foundation.content;
import foundation.resource;
import foundation.scene;
import foundation.scene.resource;
import engine.animation;
import engine.render;

using namespace foundation::core;
namespace scene = foundation::scene;
namespace animation = foundation::animation;
namespace content = foundation::content;

namespace
{
    // A knight at 10 along X: an animator on its root playing a clip that slides the root bone 2
    // along X and passes "Hit" at a tenth of a second; a hand bone 1 above it; the skinned body
    // under the root. A content database holds the Spark prefab, transient for a tenth of a
    // second, which the scene's spawn system loads.
    struct Stage
    {
        StringView dir;
        UniquePtr<foundation::vfs::NativeFileSystem> mount;
        UniquePtr<content::ContentDatabase> db;
        UniquePtr<foundation::resource::ResourceManager> resources;
        UniquePtr<scene::PrefabFactory> factory;
        Guid spark;
        RefPtr<animation::Skeleton> skeleton = MakeRef<animation::Skeleton>(DefaultAllocator(), 2);
        RefPtr<animation::AnimationClip> clip = MakeRef<animation::AnimationClip>(DefaultAllocator(), u8"Attack", 1.0f, true);
        UniquePtr<scene::Scene> level;
        engine::animation::AnimationSubsystem subsystem;
        scene::EntityHandle root;

        explicit Stage(StringView folder) : dir(folder)
        {
            (void)RemoveDirectoryRecursive(dir);
            (void)CreateDirectories(dir);
            mount = MakeUnique<foundation::vfs::NativeFileSystem>(DefaultAllocator(), dir, DefaultAllocator());
            db = MakeUnique<content::ContentDatabase>(DefaultAllocator(), DefaultAllocator(), *mount,
                                                      BinarySerializerFactory(), u8".rasset");
            spark = StoreSpark();
            resources = MakeUnique<foundation::resource::ResourceManager>(DefaultAllocator(), DefaultAllocator(), *db);
            factory = MakeUnique<scene::PrefabFactory>(DefaultAllocator(), DefaultAllocator());
            resources->AddFactory(factory.Get());

            skeleton->Bones()[0].index = 0;
            skeleton->Bones()[0].parentIndex = -1;
            skeleton->Bones()[0].name = String(u8"Root");
            skeleton->Bones()[1].index = 1;
            skeleton->Bones()[1].parentIndex = 0;
            skeleton->Bones()[1].name = String(u8"Hand");
            skeleton->Bones()[1].localBindPose.position = Float3{0, 1, 0};
            skeleton->BuildNameMap();
            skeleton->FindRootBones();
            skeleton->BuildChildIndices();
            skeleton->ComputeInverseBindPoses();
            clip->GetOrCreatePositionTrack(0)->AddKeyframe(0.0f, Float3{2, 0, 0});
            clip->GetOrCreatePositionTrack(0)->AddKeyframe(1.0f, Float3{2, 0, 0});
            clip->AddEvent(0.1f, u8"Hit");

            level = MakeUnique<scene::Scene>(DefaultAllocator(), DefaultAllocator(), u8"effects");
            level->AddSystem<engine::render::MeshComponentManager>();
            engine::animation::AddAnimationSceneManagers(*level);
            scene::AddPrefabSpawnSceneManagers(*level);
            level->GetSystem<scene::PrefabSpawnSystem>()->SetSource(resources.Get());
            root = level->CreateEntity(u8"Knight");
            Transform at;
            at.position = Float3{10, 0, 0};
            level->SetLocalTransform(root, at);
            const scene::EntityHandle body = level->CreateEntity(u8"Body");
            level->SetParent(body, root);
            auto& animator = level->GetSystem<engine::animation::SkeletalAnimationComponentManager>()->Add(root);
            animator.skeleton.SetDirect(skeleton);
            animator.clip.SetDirect(clip);
            animator.meshEntities.PushBack(level->GetEntityId(body));
            (void)Effects().Add(root);
            level->UpdateTransforms();
            subsystem.OnSystemsReady(*level);
        }
        ~Stage()
        {
            subsystem.OnDestroying(*level);
            level.Reset(); // the scene first: its animator borrows the skeleton and the clip
            resources.Reset();
            db.Reset();
            mount.Reset();
            (void)RemoveDirectoryRecursive(dir);
        }

        engine::animation::AnimationEffectsComponentManager& Effects()
        {
            return *level->GetSystem<engine::animation::AnimationEffectsComponentManager>();
        }

        // Adds a row playing the Spark on the knight.
        engine::animation::AnimationEffect& Effect(StringView name, StringView bone, bool follow)
        {
            engine::animation::AnimationEffect effect;
            effect.event = String(name);
            effect.bone = String(bone);
            effect.follow = follow;
            effect.prefab.SetId(spark);
            effect.prefab.Bind(*resources);
            auto* c = Effects().Edit(root);
            c->effects.PushBack(Move(effect));
            return c->effects.Back();
        }

        // Steps the scene and the subsystem until the clip's Hit spawned the Spark (or six frames
        // passed); the Spark, or invalid.
        scene::EntityHandle RunToTheHit()
        {
            scene::EntityHandle found = scene::EntityHandle::Invalid();
            for (i32 i = 0; i < 6 && !found.IsAssigned(); ++i)
            {
                level->Update(1.0f / 30.0f);
                subsystem.Update(0.0f);
                found = level->FindEntityByName(u8"Spark");
            }
            return found;
        }

        Guid StoreSpark()
        {
            scene::Scene author(DefaultAllocator(), u8"author");
            auto* transients = author.AddSystem<scene::TransientComponentManager>();
            const scene::EntityHandle e = author.CreateEntity(u8"Spark");
            transients->Add(e).seconds = 0.1f;
            MemoryStream payload;
            REQUIRE(scene::CapturePrefab(author, e, payload).IsOk());
            content::Instance* prefab = db->RootGroup()->CreateInstance(u8"Spark", scene::PrefabDocument::StaticType());
            REQUIRE(prefab != nullptr);
            REQUIRE(prefab->WriteData(u8"scene", payload.Bytes()).IsOk());
            return prefab->Id();
        }
    };
}

TEST_CASE("animation effects: a clip event spawns its prefab at the bone, where it stays")
{
    Stage stage(u8"scratch_animation_effects_stay");
    stage.Effect(u8"Hit", u8"Hand", false).offset = Float3{0, 0, 1};

    const scene::EntityHandle spark = stage.RunToTheHit();
    REQUIRE(stage.level->IsValid(spark));
    CHECK_FALSE(stage.level->GetParent(spark).IsAssigned());
    // The knight at 10, its root bone slid 2 along X, the hand 1 above: 12,1, and 1 along Z.
    const Float3 at = stage.level->GetLocalTransform(spark).position;
    CHECK(at.x == doctest::Approx(12.0f));
    CHECK(at.y == doctest::Approx(1.0f));
    CHECK(at.z == doctest::Approx(1.0f));
}

TEST_CASE("animation effects: a following effect rides the bone, and its pivot goes after it")
{
    Stage stage(u8"scratch_animation_effects_follow");
    (void)stage.Effect(u8"Hit", u8"Hand", true);

    const scene::EntityHandle spark = stage.RunToTheHit();
    REQUIRE(stage.level->IsValid(spark));
    const scene::EntityHandle pivot = stage.level->GetParent(spark);
    REQUIRE(stage.level->IsValid(pivot));
    CHECK(stage.level->GetParent(pivot) == stage.root);
    CHECK(stage.level->GetSystem<engine::animation::BoneAttachmentComponentManager>()->Get(pivot)->bone == String(u8"Hand"));
    CHECK(stage.Effects().PivotCount() == 1u);

    // The knight moves: the spark comes along.
    Transform moved;
    moved.position = Float3{20, 0, 0};
    stage.level->SetLocalTransform(stage.root, moved);
    stage.level->Update(1.0f / 30.0f);
    CHECK(stage.level->GetWorldMatrix(spark).m[3][0] == doctest::Approx(22.0f));

    for (i32 i = 0; i < 30 && stage.Effects().PivotCount() > 0; ++i)
    {
        stage.level->Update(1.0f / 30.0f);
    }
    CHECK_FALSE(stage.level->IsValid(spark));
    CHECK_FALSE(stage.level->IsValid(pivot));
    CHECK(stage.Effects().PivotCount() == 0u);
}

TEST_CASE("animation effects: only its event spawns it, and a missing bone plays it at the entity")
{
    {
        Stage other(u8"scratch_animation_effects_other");
        (void)other.Effect(u8"Swing", u8"Hand", false);
        CHECK_FALSE(other.RunToTheHit().IsAssigned());
    }
    Stage missing(u8"scratch_animation_effects_missing");
    (void)missing.Effect(u8"Hit", u8"Tail", false);
    const scene::EntityHandle spark = missing.RunToTheHit();
    REQUIRE(missing.level->IsValid(spark));
    CHECK(missing.level->GetLocalTransform(spark).position.x == doctest::Approx(10.0f));
}
