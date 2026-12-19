// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::PropertyAnimation - the `:clip_preview` partition (implementation).

module;
#include "Core/Prelude.h"

module editor.propertyanimation;

import foundation.core;
import foundation.scene;
import foundation.propertyanimation;

using namespace foundation::core;
namespace core = foundation::core; // so core::Transform reads plainly beside the scene's types
namespace propanim = foundation::propertyanimation;
namespace scene = foundation::scene;

namespace editor
{
    namespace
    {
        // A component type is offered only when reflected: an unreflected type has no name, or has
        // the "<value>" fallback. The inspector uses the same rule.
        [[nodiscard]] bool IsReflectedType(const TypeInfo* type)
        {
            return type != nullptr && type->name != nullptr && type->name[0] != '<';
        }

        // A source's target: the properties it lists itself (a material slot's), or its reflected
        // type's animatable leaves.
        void CollectTargetProperties(StringView source, const propanim::PropertyTargetInfo& target,
                                     Array<propanim::AnimatablePropertyInfo>& out)
        {
            if (!target.properties.IsEmpty())
            {
                for (const propanim::PropertyTargetProperty& property : target.properties)
                    out.PushBack(propanim::AnimatablePropertyInfo{String(source), target.name, property.path, property.kind});
            }
            else if (IsReflectedType(target.type))
            {
                propanim::CollectAnimatableProperties(source, target.name.AsView(), *target.type, out);
            }
        }

        [[nodiscard]] String TrackKey(const propanim::PropertyTrack& track)
        {
            return Format(u8"{}|{}|{}", track.source, track.target, track.propertyPath);
        }
    }

    Array<propanim::AnimatablePropertyInfo> ClipPreview::TrackSeeds(const Guid& entity) const
    {
        Array<propanim::AnimatablePropertyInfo> seeds;
        const scene::EntityHandle handle = m_scene->FindEntity(entity);
        if (!handle.IsAssigned())
            return seeds;
        // Every entity has a transform (the scene's, not a reflected component), so its position,
        // rotation and scale come first.
        const String component(propanim::kComponentSource);
        seeds.PushBack(propanim::AnimatablePropertyInfo{component, String(propanim::kTransformTarget), String(u8"position"), propanim::TrackValueKind::Float3});
        seeds.PushBack(propanim::AnimatablePropertyInfo{component, String(propanim::kTransformTarget), String(u8"rotation"), propanim::TrackValueKind::Quat});
        seeds.PushBack(propanim::AnimatablePropertyInfo{component, String(propanim::kTransformTarget), String(u8"scale"), propanim::TrackValueKind::Float3});
        m_scene->ForEachManager(
            [&](scene::ComponentManagerBase& manager)
            {
                const TypeInfo* type = manager.ComponentType();
                if (manager.HasComponent(handle) && IsReflectedType(type))
                    propanim::CollectAnimatableProperties(propanim::kComponentSource, StringView(reinterpret_cast<const utf8char*>(type->name)), *type,
                                                seeds);
            });
        for (const propanim::PropertyTargetSource* source : propanim::PropertyTargetSources())
        {
            if (!source->NeedsEntity() || source->Id() == propanim::kComponentSource)
                continue; // the components are above, the transform first
            Array<propanim::PropertyTargetInfo> targets;
            source->Targets(*m_scene, handle, targets);
            for (const propanim::PropertyTargetInfo& target : targets)
                CollectTargetProperties(source->Id(), target, seeds);
        }
        return seeds;
    }

    Array<propanim::AnimatablePropertyInfo> ClipPreview::SceneSeeds() const
    {
        Array<propanim::AnimatablePropertyInfo> seeds;
        for (const propanim::PropertyTargetSource* source : propanim::PropertyTargetSources())
        {
            if (source->NeedsEntity())
                continue;
            Array<propanim::PropertyTargetInfo> targets;
            source->Targets(*m_scene, scene::EntityHandle{}, targets);
            for (const propanim::PropertyTargetInfo& target : targets)
                CollectTargetProperties(source->Id(), target, seeds);
        }
        return seeds;
    }

    Variant ClipPreview::Read(const Guid& entity, StringView source, StringView target, StringView propertyPath) const
    {
        const propanim::TrackTarget resolved = propanim::ResolveTrackTarget(*m_scene, source, target, propertyPath);
        if (!resolved.IsResolved())
            return Variant{};
        const scene::EntityHandle handle = entity.IsNil() ? scene::EntityHandle{} : m_scene->FindEntity(entity);
        if (resolved.source->NeedsEntity() && !handle.IsAssigned())
            return Variant{};
        return resolved.source->ReadShown(*m_scene, resolved, handle);
    }

    void ClipPreview::Pose(const Guid& entity, const propanim::PropertyAnimationClip& clip, f32 time)
    {
        const scene::EntityHandle handle = m_scene->FindEntity(entity);
        if (!handle.IsAssigned())
        {
            Stop();
            return;
        }
        // Save the values again when the entity or the tracks changed, since the saved ones may name
        // targets that are gone.
        Array<String> tracks;
        for (const propanim::PropertyTrack& track : clip.tracks)
            tracks.PushBack(TrackKey(track));
        bool same = m_posing && m_entity == entity && tracks.Size() == m_tracks.Size();
        for (usize i = 0; same && i < tracks.Size(); ++i)
            same = tracks[i].AsView() == m_tracks[i].AsView();
        if (!same)
        {
            Stop();
            for (const propanim::PropertyTrack& track : clip.tracks)
            {
                propanim::TrackTarget target = propanim::ResolveTrackTarget(*m_scene, track);
                Variant value = propanim::ReadTrackTarget(*m_scene, target, handle);
                if (value.IsEmpty())
                    continue;
                // After the value is kept: a scene's settings on a profile take its values as their own here.
                UniquePtr<propanim::PropertyTargetWrites> writes = target.source->BeginWrites(m_scene->Allocator(), *m_scene, target);
                m_kept.PushBack(Kept{Move(target), Move(value), Move(writes)});
            }
            m_tracks = Move(tracks);
            m_entity = entity;
            m_posing = true;
        }
        for (const propanim::PropertyTrack& track : clip.tracks)
        {
            // A channel with no keys keeps the entity's current value (an X-only track leaves Y and
            // Z alone).
            const propanim::TrackTarget target = propanim::ResolveTrackTarget(*m_scene, track);
            (void)propanim::ApplyTrack(*m_scene, target, handle, track, time);
        }
    }

    void ClipPreview::Stop()
    {
        if (!m_posing)
            return;
        const scene::EntityHandle handle = m_scene->FindEntity(m_entity);
        // Last first, so a target two tracks wrote ends as it was before both, and a profile given
        // back after every value of its system.
        for (usize i = m_kept.Size(); i-- > 0;)
        {
            Kept& kept = m_kept[i];
            if (handle.IsAssigned() || !kept.target.source->NeedsEntity())
                (void)propanim::WriteTrackTarget(*m_scene, kept.target, handle, kept.value);
            if (kept.writes)
                kept.writes->Restored();
        }
        m_kept.Clear();
        m_tracks.Clear();
        m_entity = Guid{};
        m_posing = false;
    }
}
