// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Particles - particles.subsystem implementation unit: the component reflection body.
//
// Kept out of the :components interface partition: REFLECT_* bodies in an interface unit make GCC
// emit an unreadable gcm cluster for consumers. ParticleComponents.cppm declares
// RegisterParticleComponentReflection(); this unit defines it.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module particles.engine;
import particles.foundation;

import foundation.core;
import foundation.script.facades; // ComponentMethods<T> (of, addTo, removeFrom), RegisterExtra*

using namespace foundation::core;
namespace core = foundation::core;

namespace particles
{
    REFLECT_VALUE(ParticleEffectComponent, "rtti::engine::particles")
    {
        builder.Attribute("displayName", String(u8"Particle Effect"))
            .Attribute("category", String(u8"Effects"))
            .Attribute("description",
                       String(u8"Plays a particle effect at the entity: billboards, trails, meshes "
                              u8"or lights."))
            .DataVersion(4)           // v2: autoPlay (no record was written at v1); v3: sizeScale; v4: postTonemap
            .ReadsDataVersionsFrom(0) // an older, unversioned record plays as it attaches
            // Script: ParticleEffectComponent.of(entity) reaches the live visible/meshScale/light*
            // data. play/stop/setEffect are instance operations, on scene.particles (keyed
            // by entity).
            .Apply(&foundation::script::ComponentMethods<ParticleEffectComponent>)
            .Property<&ParticleEffectComponent::effectAsset>("effect")
            .Property<&ParticleEffectComponent::mesh>("mesh")
            .Property<&ParticleEffectComponent::material>("material")
            .Property<&ParticleEffectComponent::meshScale>("meshScale")
            .Property<&ParticleEffectComponent::lightIntensity>("lightIntensity")
            .Property<&ParticleEffectComponent::lightRange>("lightRange")
            .Property<&ParticleEffectComponent::visible>("visible")
            .Property<&ParticleEffectComponent::autoPlay>("autoPlay")
            .PropAttribute("description",
                           String(u8"Emits as soon as the effect loads. Off, it waits for play."))
            .Property<&ParticleEffectComponent::sizeScale>("sizeScale")
            .PropAttribute("description",
                           String(u8"How large this placement draws its particles, against the "
                                  u8"effect's own sizes."))
            .Property<&ParticleEffectComponent::postTonemap>("postTonemap")
            .PropAttribute("displayName", String(u8"Post Tonemap"))
            .PropAttribute("description",
                           String(u8"Draws the billboards and trails after tone mapping, in their authored colours, "
                                  u8"sorted with the Post Tonemap sprites. Still hidden behind the scene."));
    }

    // The scene-bound particles handle: scene.particles.play/stop/restart/pause/isPlaying/
    // setEffect. `of` returns SceneParticles by value (concrete cross-backend return), like ScenePhysics.
    REFLECT_VALUE(SceneParticlesFacade, "rtti::engine::particles")
    {
        builder.Attribute("scriptName", "SceneParticles");
        builder.Method<&SceneParticlesFacade::play>("play", {"entity"});
        builder.Method<&SceneParticlesFacade::stop>("stop", {"entity"});
        builder.Method<&SceneParticlesFacade::restart>("restart", {"entity"});
        builder.Method<&SceneParticlesFacade::pause>("pause", {"entity", "paused"});
        builder.Method<&SceneParticlesFacade::isPlaying>("isPlaying", {"entity"});
        builder.Method<&SceneParticlesFacade::setEffect>("setEffect", {"entity", "resourceId"});
        builder.Method<static_cast<foundation::script::Entity (SceneParticlesFacade::*)(Guid, Float3) const>(
            &SceneParticlesFacade::playAt)>("playAt", {"effect", "position"});
        builder.Method<static_cast<foundation::script::Entity (SceneParticlesFacade::*)(Guid, Float3, Quaternion) const>(
            &SceneParticlesFacade::playAt)>("playAt", {"effect", "position", "rotation"});
        builder.Method<&SceneParticlesFacade::playAtPath>("playAtPath", {"path", "position"});
        builder.Constructor(); // some backends only materialize constructible foreign classes
    }

    void RegisterParticleComponentReflection()
    {
        static const bool once = []()
        {
            RttiRegisterValue_ParticleEffectComponent();
            RegisterParticleSequenceTracks(); // a sequence's effects
            return true;
        }();
        (void)once;
    }

    void RegisterParticleScriptFacade()
    {
        RegisterParticleComponentReflection(); // ensure component TypeData (including `of`) is built first
        // Surface the particle component (ParticleEffectComponent.of(entity)): register, seed root,
        // name.
        GlobalTypeRegistry().Register(core::TypeOf<ParticleEffectComponent>());
        foundation::script::RegisterExtraScriptRootType(&core::TypeOf<ParticleEffectComponent>());
        foundation::script::RegisterExtraFacadeName(u8"ParticleEffectComponent");

        // The scene-bound particles handle (scene.particles): reflect, register, seed,
        // name.
        RttiRegisterValue_SceneParticlesFacade();
        GlobalTypeRegistry().Register(core::TypeOf<SceneParticlesFacade>());
        foundation::script::RegisterExtraScriptRootType(&core::TypeOf<SceneParticlesFacade>());
        foundation::script::RegisterExtraFacadeName(u8"SceneParticles");
        foundation::script::ExtendScene<&SceneParticlesFacade::ForScene>("particles"); // scene.particles
    }

    void RemoveParticleScriptFacade()
    {
        foundation::script::RetractScene<&SceneParticlesFacade::ForScene>();
        foundation::script::RemoveExtraFacadeName(u8"SceneParticles");
        foundation::script::RemoveExtraScriptRootType(&core::TypeOf<SceneParticlesFacade>());
        foundation::script::RemoveExtraFacadeName(u8"ParticleEffectComponent");
        foundation::script::RemoveExtraScriptRootType(&core::TypeOf<ParticleEffectComponent>());
    }
}
