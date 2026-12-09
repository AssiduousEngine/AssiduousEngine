// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// What loading the physics plugins does to an editor, for the scene editor's tests: the Jolt
// backend registered (physics_jolt's Engine part), physics' types and its managers added to every
// scene through the scene contributions (physics' Engine part), and its gizmos and inspector extras
// (its Editor part). The tests build their own editor, with no plugin host.

#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import foundation.physics.jolt;
import foundation.physics.resource;
import engine.physics;
import editor.physics;

using namespace foundation::core;

namespace
{
    template <typename Manager>
    void AddManager(StringView id)
    {
        foundation::scene::SceneModuleContributions::Contribution contribution;
        contribution.id = id;
        contribution.install = [](foundation::scene::Scene& scene) { scene.AddSystem<Manager>(); };
        contribution.registerReflection = &engine::physics::RegisterPhysicsComponentReflection;
        contribution.systemType = TypeOf<Manager>().id;
        foundation::scene::SceneModuleContributions::Global().Add(contribution);
    }
}

void EnablePhysicsAsLoaded()
{
    static const bool once = []()
    {
        foundation::physics::RegisterJoltPhysicsBackend(DefaultAllocator());
        foundation::physics::RegisterPhysicsResource();
        engine::physics::RegisterPhysicsComponentReflection();
        AddManager<engine::physics::RigidBodyComponentManager>(u8"physics.bodies");
        AddManager<engine::physics::ColliderComponentManager>(u8"physics.colliders");
        AddManager<engine::physics::JointComponentManager>(u8"physics.joints");
        AddManager<engine::physics::CharacterComponentManager>(u8"physics.characters");
        AddManager<engine::physics::PhysicsSceneSystem>(u8"physics.scene");
        editor::RegisterPhysicsSceneEditor();
        return true;
    }();
    (void)once;
}
