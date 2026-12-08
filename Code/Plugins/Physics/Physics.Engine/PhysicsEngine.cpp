// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Physics.Engine's entry. Load registers the cooked collision shape's and material's types in every
// host (a cook reads them as a player does) and, where the engine offers its service, adds the
// physics managers and scene system to every scene, live ones included, and the physics domain: the
// components' reflection, the `scene.physics` facade and the resources' factories. Every host gets
// the PhysicsSubsystem (interpolation and debug draw). A scene's world comes from the active backend,
// a backend plugin's, which loads first (physics depends on the physics.backend slot). What it adds
// is recorded and taken out when the plugin unloads; Unload takes back the subsystem and the script
// names, which the recording does not hold.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import foundation.resource;
import foundation.scene;
import foundation.physics.resource;
import engine.domain;      // DomainModule
import engine.composition; // EnginePluginServices
import engine.physics;

namespace
{
    const foundation::resource::ResourceModule* const kResources[] = {&foundation::physics::kPhysicsResourceModule};
    const engine::DomainModule kPhysicsDomain{
        .id = u8"physics",
        .registerReflection = &engine::physics::RegisterPhysicsComponentReflection,
        .registerScriptFacade = &engine::physics::RegisterPhysicsScriptFacade,
        .resources = foundation::core::Span<const foundation::resource::ResourceModule* const>{kResources, 1}};

    template <typename Manager>
    void AddManager(engine::EnginePluginServices& services, foundation::core::StringView id)
    {
        foundation::scene::SceneModuleContributions::Contribution contribution;
        contribution.id = id;
        contribution.install = [](foundation::scene::Scene& scene) { scene.AddSystem<Manager>(); };
        contribution.registerReflection = &engine::physics::RegisterPhysicsComponentReflection;
        contribution.systemType = foundation::core::TypeOf<Manager>().id;
        services.AddSceneManager(contribution);
    }

    void Load(foundation::runtime::PluginContext& context)
    {
        foundation::physics::RegisterPhysicsResource();
        if (engine::EnginePluginServices* services = context.Find<engine::EnginePluginServices>())
        {
            // The managers AddPhysicsSceneManagers installs, in its order.
            AddManager<engine::physics::RigidBodyComponentManager>(*services, u8"physics.bodies");
            AddManager<engine::physics::ColliderComponentManager>(*services, u8"physics.colliders");
            AddManager<engine::physics::JointComponentManager>(*services, u8"physics.joints");
            AddManager<engine::physics::CharacterComponentManager>(*services, u8"physics.characters");
            AddManager<engine::physics::PhysicsSceneSystem>(*services, u8"physics.scene");
            (void)services->AddDomain(kPhysicsDomain);
        }
        context.Subsystems().AddSubsystem<engine::physics::PhysicsSubsystem>();
    }

    void Unload(foundation::runtime::PluginContext& context)
    {
        context.Subsystems().RemoveSubsystem<engine::physics::PhysicsSubsystem>();
        engine::physics::RemovePhysicsScriptFacade();
    }
}

PLUGIN_PART(&Load, &Unload)
