// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// engine.render - the sprite animator's play controls and its tick (see RenderComponents.cppm).

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

module engine.render;

import foundation.core;
import foundation.scene;
import foundation.sprites;
import foundation.sprites.resource;

using namespace foundation::core;

namespace engine::render
{
    void SpriteAnimatorComponentManager::Play(scene::EntityHandle entity, StringView clip)
    {
        SpriteAnimatorComponent* animator = Edit(entity);
        if (animator == nullptr)
            return;
        animator->playing = clip.IsEmpty() ? animator->clip : String(clip);
        animator->time = 0.0f;
        animator->state = SpriteAnimatorState::Playing;
        animator->started = true;
    }

    void SpriteAnimatorComponentManager::Stop(scene::EntityHandle entity)
    {
        if (SpriteAnimatorComponent* animator = Edit(entity))
        {
            animator->state = SpriteAnimatorState::Idle;
            animator->started = true;
        }
    }

    StringView SpriteAnimatorComponentManager::PlayingClip(scene::EntityHandle entity) const
    {
        const SpriteAnimatorComponent* animator = Get(entity);
        return animator != nullptr ? animator->playing.AsView() : StringView{};
    }

    SpriteAnimatorState SpriteAnimatorComponentManager::StateOf(scene::EntityHandle entity) const
    {
        const SpriteAnimatorComponent* animator = Get(entity);
        return animator != nullptr ? animator->state : SpriteAnimatorState::Idle;
    }

    void SpriteAnimatorComponentManager::OnUpdate(scene::ScenePhase phase, f32 deltaTime)
    {
        if (phase != scene::ScenePhase::PostUpdate || m_scene == nullptr || !m_scene->SimulationEnabled())
            return;
        SpriteComponentManager* sprites = m_scene->GetSystem<SpriteComponentManager>();
        if (sprites == nullptr)
            return;
        ForEachEdit([&](SpriteAnimatorComponent& animator, scene::EntityHandle owner)
                    { Tick(*sprites, animator, owner, deltaTime); });
    }

    void SpriteAnimatorComponentManager::Tick(SpriteComponentManager& sprites, SpriteAnimatorComponent& animator,
                                              scene::EntityHandle owner, f32 deltaTime)
    {
        if (!animator.started)
        {
            animator.started = true;
            if (animator.playOnStart && !animator.clip.IsEmpty())
            {
                animator.playing = animator.clip;
                animator.time = 0.0f;
                animator.state = SpriteAnimatorState::Playing;
            }
        }
        if (animator.state != SpriteAnimatorState::Playing || !m_scene->IsEffectivelyActive(owner))
            return;
        SpriteComponent* sprite = sprites.Edit(owner);
        if (sprite == nullptr)
            return;

        // Its atlas still loading: the clip waits rather than running unseen.
        const foundation::sprites::SpriteAtlas* atlas = sprite->atlas.Get();
        if (atlas == nullptr)
            return;
        const foundation::sprites::SpriteClip* clip = atlas->FindClip(animator.playing.AsView());
        if (clip == nullptr)
        {
            if (m_warned.Insert(animator.playing))
                LOG_WARNING(u8"Render", u8"sprite animator on '{}': its atlas has no clip '{}'", m_scene->GetEntityName(owner),
                            animator.playing);
            animator.state = SpriteAnimatorState::Idle;
            return;
        }

        const f32 from = animator.time;
        const f32 to = from + deltaTime * Max(animator.speed, 0.0f);
        bool ended = false;
        const i32 frame = foundation::sprites::SpriteClipClock::FrameAt(*clip, from, ended);
        m_passed.Clear();
        foundation::sprites::SpriteClipClock::EventsBetween(*clip, from, to, m_passed);

        // The frame on screen for this tick is the one the tick began on, so the first tick shows
        // the first frame and a frame's events come with it.
        if (frame >= 0)
            sprite->frame = clip->frames[static_cast<usize>(frame)];
        animator.time = to;
        (void)foundation::sprites::SpriteClipClock::FrameAt(*clip, to, ended);
        if (ended)
        {
            animator.state = SpriteAnimatorState::Ended;
            if (!clip->frames.IsEmpty())
                sprite->frame = clip->frames[clip->frames.Size() - 1];
        }

        if (!m_scene->WantsEntityEvents())
            return;
        const Variant clipName = Variant::From<String>(clip->name);
        for (const foundation::sprites::SpriteClipEvent* passed : m_passed)
        {
            const Variant args[] = {Variant::From<String>(passed->name), clipName};
            m_scene->PostEntityEvent(scene::EntityEvent{owner, kSpriteClipEvent, Span<const Variant>(args, 2)});
        }
        if (ended)
            m_scene->PostEntityEvent(scene::EntityEvent{owner, kSpriteFinishedEvent, Span<const Variant>(&clipName, 1)});
    }
}
