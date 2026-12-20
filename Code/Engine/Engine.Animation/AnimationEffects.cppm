// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Engine::Animation - the `:effects` partition.
///
/// AnimationEffectsComponent: the effects an animated entity's clip events play, as data. Event
/// "Hit" spawns the hit's prefab at the hand's bone, with no game code. It sits on the entity
/// whose animator plays the clips (the one that hears "animationEvent"). The clip names the
/// moment; the entity says what it looks like, so one clip serves creatures whose effects and
/// bones differ. Its manager spawns through the scene's runtime spawn system as the animation
/// subsystem hands it the frame's events.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module engine.animation:effects;

import foundation.core;
import foundation.resource;
import foundation.scene;
import foundation.scene.resource;
import :components;
import :attachment;

using namespace foundation::core;

export namespace engine::animation
{
    namespace scene = foundation::scene;

    /// One effect a clip event plays: the event by name, the prefab it spawns, and where.
    struct AnimationEffect
    {
        String event;                                          // the clip event that plays it
        foundation::resource::Ref<scene::PrefabResource> prefab; // what it spawns (give it a Transient)
        String bone;                                           // where it plays; empty: the entity
        Float3 offset = Float3::Zero;                          // from the bone, in the bone's space
        bool follow = false;                                   // moves with the bone, else stays
        bool warned = false;                                   // a missing bone warns once; not saved
    };

    inline void Serialize(ISerializer& ar, AnimationEffect& e)
    {
        foundation::core::Serialize(ar, "event", e.event);
        foundation::core::Serialize(ar, "prefab", e.prefab);
        foundation::core::Serialize(ar, "bone", e.bone);
        foundation::core::Serialize(ar, "offset", e.offset);
        foundation::core::Serialize(ar, "follow", e.follow);
    }

    struct AnimationEffectsComponent
    {
        Array<AnimationEffect> effects;
    };

    inline void Serialize(ISerializer& ar, AnimationEffectsComponent& c)
    {
        foundation::core::Serialize(ar, "effects", c.effects);
    }

    inline void ResolveResources(foundation::resource::ResourceManager& manager, AnimationEffectsComponent& c)
    {
        for (AnimationEffect& e : c.effects)
        {
            e.prefab.Bind(manager);
        }
    }

    /// Spawns the prefabs clip events play. An effect that follows a bone spawns under a pivot
    /// that follows it (a bone attachment), so its offset holds in the bone's space; the pivot goes
    /// once what it holds has gone. One that stays spawns at the scene's root where the bone stood.
    /// Simulation only: clips pass events only while the scene runs.
    class AnimationEffectsComponentManager final : public scene::SerializableComponentManager<AnimationEffectsComponent>
    {
    public:
        AnimationEffectsComponentManager()
            : scene::SerializableComponentManager<AnimationEffectsComponent>(u8"animation_effects")
        {
        }

        void OnSceneCreate(scene::Scene& scene) override { m_scene = &scene; }
        [[nodiscard]] bool IsSimulationOnly() const noexcept override { return true; }

        /// Plays the effects these clip events name, each on the entity whose clip passed it.
        void Play(Span<const ClipEventFired> events)
        {
            if (m_scene == nullptr)
            {
                return;
            }
            for (const ClipEventFired& fired : events)
            {
                // By index, finding the component again each time: a spawn may add to this pool.
                for (usize i = 0;; ++i)
                {
                    AnimationEffectsComponent* c = Find(fired.entity);
                    if (c == nullptr || i >= c->effects.Size())
                    {
                        break;
                    }
                    if (c->effects[i].event == fired.name)
                    {
                        Spawn(fired.entity, c->effects[i]);
                    }
                }
            }
        }

        /// The pivots of the effects that follow a bone, while they hold one.
        [[nodiscard]] usize PivotCount() const noexcept { return m_pivots.Size(); }

        void OnUpdate(scene::ScenePhase phase, f32) override
        {
            if (phase != scene::ScenePhase::PostUpdate || m_scene == nullptr)
            {
                return;
            }
            // A pivot whose effect has gone (removed by its transient, or never spawned) goes too.
            for (usize i = m_pivots.Size(); i-- > 0;)
            {
                const scene::EntityHandle pivot = m_pivots[i];
                if (m_scene->IsValid(pivot) && m_scene->IsValid(m_scene->GetFirstChild(pivot)))
                {
                    continue;
                }
                m_scene->DestroyEntity(pivot);
                m_pivots.RemoveAt(i);
            }
        }

    private:
        // `row` is the component's: it is read and its warning noted before anything spawns, as a
        // spawn may move the pool.
        void Spawn(scene::EntityHandle owner, AnimationEffect& row)
        {
            auto* spawner = m_scene->GetSystem<scene::PrefabSpawnSystem>();
            if (spawner == nullptr || row.prefab.id == Guid{})
            {
                return;
            }
            Float4x4 at = m_scene->ComposeWorldMatrix(owner);
            bool atBone = false;
            auto* bones = m_scene->GetSystem<BoneAttachmentComponentManager>();
            if (!row.bone.IsEmpty())
            {
                atBone = bones != nullptr && bones->TryGetBoneWorld(owner, row.bone.AsView(), at);
                if (!atBone)
                {
                    at = m_scene->ComposeWorldMatrix(owner);
                    if (!row.warned)
                    {
                        row.warned = true;
                        LOG_WARNING(u8"Animation", u8"effect for '{}' on '{}' plays at the entity: no bone '{}' posed",
                                    row.event, m_scene->GetEntityName(owner), row.bone);
                    }
                }
            }
            const AnimationEffect effect = row;
            if (!effect.follow)
            {
                const Transform placed = Transform::FromMatrix(Float4x4::Translation(effect.offset) * at);
                (void)spawner->Spawn(effect.prefab, placed.position, placed.rotation);
                return;
            }
            if (!atBone)
            {
                (void)spawner->Spawn(effect.prefab, effect.offset, Quaternion::Identity, owner);
                return;
            }
            // A pivot on the bone, standing there already: its attachment moves it from the next
            // update on.
            const scene::EntityHandle pivot = m_scene->CreateEntity(effect.bone.AsView());
            m_scene->SetParent(pivot, owner);
            m_scene->SetLocalTransform(pivot, Transform::FromMatrix(at * Inverse(m_scene->ComposeWorldMatrix(owner))));
            bones->Add(pivot).bone = effect.bone;
            m_pivots.PushBack(pivot);
            (void)spawner->Spawn(effect.prefab, effect.offset, Quaternion::Identity, pivot);
        }

        scene::Scene* m_scene = nullptr; // borrowed: the scene outlives its systems
        Array<scene::EntityHandle> m_pivots;
    };
}
