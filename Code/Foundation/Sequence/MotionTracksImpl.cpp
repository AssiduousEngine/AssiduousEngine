// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sequence - the kinds that move a part without keying a property: show and hide it,
// turn it toward another part, shake it on top of what else moves it.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h"

module foundation.sequence;

import foundation.core;
import foundation.scene;

using namespace foundation::core;

namespace foundation::sequence
{
    REFLECT_VALUE(ShowHideKey, "rtti::sequence")
    {
        builder.Property<&ShowHideKey::time>("time")
            .PropAttribute("displayName", String(u8"Time"))
            .Property<&ShowHideKey::shown>("shown")
            .PropAttribute("displayName", String(u8"Shown"));
    }
    REFLECT_MEMBERS(ShowHideSequenceTrack, "rtti::sequence")
    {
        builder.Attribute("displayName", String(u8"Show/Hide"))
            .Property<&ShowHideSequenceTrack::keys>("keys")
            .PropAttribute("displayName", String(u8"Keys"));
    }
    REFLECT_VALUE(LookAtSection, "rtti::sequence")
    {
        builder.Property<&LookAtSection::start>("start")
            .PropAttribute("displayName", String(u8"Start"))
            .Property<&LookAtSection::duration>("duration")
            .PropAttribute("displayName", String(u8"Duration"))
            .Property<&LookAtSection::target>("target")
            .PropAttribute("displayName", String(u8"Target"));
    }
    REFLECT_MEMBERS(LookAtSequenceTrack, "rtti::sequence")
    {
        builder.Attribute("displayName", String(u8"Look At"))
            .Property<&LookAtSequenceTrack::sections>("sections")
            .PropAttribute("displayName", String(u8"Sections"));
    }
    REFLECT_VALUE(ShakeSection, "rtti::sequence")
    {
        builder.Property<&ShakeSection::start>("start")
            .PropAttribute("displayName", String(u8"Start"))
            .Property<&ShakeSection::duration>("duration")
            .PropAttribute("displayName", String(u8"Duration"))
            .Property<&ShakeSection::amplitude>("amplitude")
            .PropAttribute("displayName", String(u8"Amplitude"))
            .Property<&ShakeSection::rotationDegrees>("rotationDegrees")
            .PropAttribute("displayName", String(u8"Rotation (degrees)"))
            .Property<&ShakeSection::frequency>("frequency")
            .PropAttribute("displayName", String(u8"Frequency"));
    }
    REFLECT_MEMBERS(ShakeSequenceTrack, "rtti::sequence")
    {
        builder.Attribute("displayName", String(u8"Shake"))
            .Property<&ShakeSequenceTrack::sections>("sections")
            .PropAttribute("displayName", String(u8"Sections"));
    }

    namespace
    {
        [[nodiscard]] bool SameRotation(const Quaternion& a, const Quaternion& b) noexcept
        {
            return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
        }

        // The index a new section starting at `time` takes among `sections`, kept by start.
        template <typename Section>
        [[nodiscard]] usize SectionSlot(const Array<Section>& sections, f32 time) noexcept
        {
            usize at = 0;
            while (at < sections.Size() && sections[at].start <= time)
                ++at;
            return at;
        }

        template <typename Section>
        [[nodiscard]] f32 SectionsEnd(const Array<Section>& sections) noexcept
        {
            f32 last = 0.0f;
            for (const Section& section : sections)
                last = Max(last, section.start + section.duration);
            return last;
        }

        class ShowHideRunner final : public SequenceTrackRunner
        {
        public:
            ShowHideRunner(const ShowHideSequenceTrack& track, scene::Scene& scene, scene::EntityHandle entity)
                : m_track(&track), m_scene(&scene), m_entity(entity), m_was(scene.IsActive(entity))
            {
            }

            void Evaluate(const SequenceStep& step) override
            {
                const i32 shown = m_track->ShownAt(step.time);
                if (shown < 0 && !m_wrote)
                    return;
                m_scene->SetActive(m_entity, shown < 0 ? m_was : shown == 1);
                m_wrote = true;
            }

            void Release(bool restore) override
            {
                if (restore && m_wrote && m_scene->IsValid(m_entity))
                    m_scene->SetActive(m_entity, m_was);
            }

        private:
            const ShowHideSequenceTrack* m_track;
            scene::Scene* m_scene;
            scene::EntityHandle m_entity;
            bool m_was;
            bool m_wrote = false;
        };

        class LookAtRunner final : public SequenceTrackRunner
        {
        public:
            LookAtRunner(IAllocator& allocator, const LookAtSequenceTrack& track, scene::Scene& scene, scene::EntityHandle entity,
                         const SequencePlay& play)
                : m_track(&track), m_scene(&scene), m_entity(entity), m_play(&play), m_was(scene.GetLocalTransform(entity).rotation),
                  m_warned(allocator)
            {
            }

            void Evaluate(const SequenceStep& step) override
            {
                const LookAtSection* section = m_track->SectionAt(step.time);
                if (section == nullptr)
                    return;
                const scene::EntityHandle target = m_play->BoundEntity(section->target.AsView());
                if (!target.IsAssigned() || !m_scene->IsValid(target))
                {
                    if (m_warned.Insert(section->target))
                    {
                        LOG_WARNING(u8"Sequence", u8"look-at track '{}' has no entity for '{}', so it turns nothing", m_track->name,
                                    section->target);
                    }
                    return;
                }
                const Quaternion world =
                    LookAtSequenceTrack::Facing(m_scene->GetWorldPosition(target) - m_scene->GetWorldPosition(m_entity));
                const scene::EntityHandle parent = m_scene->GetParent(m_entity);
                Transform local = m_scene->GetLocalTransform(m_entity);
                local.rotation = parent.IsAssigned() ? Inverse(m_scene->GetWorldRotation(parent)) * world : world;
                m_scene->SetLocalTransform(m_entity, local);
                m_wrote = true;
            }

            void Release(bool restore) override
            {
                if (!restore || !m_wrote || !m_scene->IsValid(m_entity))
                    return;
                Transform local = m_scene->GetLocalTransform(m_entity);
                local.rotation = m_was;
                m_scene->SetLocalTransform(m_entity, local);
            }

        private:
            const LookAtSequenceTrack* m_track;
            scene::Scene* m_scene;
            scene::EntityHandle m_entity;
            const SequencePlay* m_play;
            Quaternion m_was;
            HashSet<String> m_warned; // the targets already said to be missing
            bool m_wrote = false;
        };

        class ShakeRunner final : public SequenceTrackRunner
        {
        public:
            ShakeRunner(const ShakeSequenceTrack& track, scene::Scene& scene, scene::EntityHandle entity)
                : m_track(&track), m_scene(&scene), m_entity(entity)
            {
            }

            void Evaluate(const SequenceStep& step) override
            {
                const Transform under = TakeOff();
                Float3 move;
                Quaternion turn;
                m_track->ShakeAt(step.time, move, turn);
                if (move == Float3::Zero && SameRotation(turn, Quaternion::Identity))
                    return;
                Transform shaken = under;
                shaken.position = under.position + move;
                shaken.rotation = turn * under.rotation;
                m_scene->SetLocalTransform(m_entity, shaken);
                m_shaking = true;
                m_left = shaken;
                m_move = move;
                m_turn = turn;
            }

            // A shake leaves nothing behind, whatever the finish.
            void Release(bool restore) override
            {
                (void)restore;
                if (m_scene->IsValid(m_entity))
                    (void)TakeOff();
            }

        private:
            // The part without this runner's shake: its place and its turn each put back when still
            // as the shake left them, and as they are when something else has set them since, which
            // wrote over the shake. Apart, so a behavior that sets only the place leaves the shake's
            // turn to take off.
            Transform TakeOff()
            {
                const Transform now = m_scene->GetLocalTransform(m_entity);
                if (!m_shaking)
                    return now;
                m_shaking = false;
                Transform under = now;
                if (now.position == m_left.position)
                    under.position = now.position - m_move;
                if (SameRotation(now.rotation, m_left.rotation))
                    under.rotation = Inverse(m_turn) * now.rotation;
                m_scene->SetLocalTransform(m_entity, under);
                return under;
            }

            const ShakeSequenceTrack* m_track;
            scene::Scene* m_scene;
            scene::EntityHandle m_entity;
            bool m_shaking = false;
            Transform m_left;
            Float3 m_move;
            Quaternion m_turn;
        };

        // Two sines a little apart, so the tremble never settles into a pattern.
        [[nodiscard]] f32 Wave(f32 phase, f32 offset) noexcept
        {
            return (Sin(phase + offset) + 0.5f * Sin(2.3f * phase + offset * 2.0f)) / 1.5f;
        }
    }

    // === Show/Hide ===

    String ShowHideSequenceTrack::KeyChannelName(usize channel) const
    {
        (void)channel;
        return String(u8"shown");
    }

    void ShowHideSequenceTrack::GetKeyTimes(usize channel, Array<f32>& out) const
    {
        (void)channel;
        out.Clear();
        for (const ShowHideKey& key : keys)
            out.PushBack(key.time);
    }

    void ShowHideSequenceTrack::MoveKeys(usize channel, Span<const usize> indices, f32 delta, Array<usize>& moved)
    {
        (void)channel;
        MoveKeysInTime(keys, &ShowHideKey::time, indices, delta, moved);
    }

    void ShowHideSequenceTrack::DeleteKeys(usize channel, Span<const usize> indices)
    {
        (void)channel;
        DeleteKeysAt(keys, indices);
    }

    i32 ShowHideSequenceTrack::InsertKey(usize channel, f32 time)
    {
        (void)channel;
        time = Max(0.0f, time);
        usize at = 0;
        while (at < keys.Size() && keys[at].time <= time)
            ++at;
        const bool shown = at != 0 && !keys[at - 1].shown;
        keys.Insert(at, ShowHideKey{time, shown});
        return static_cast<i32>(at);
    }

    Instance ShowHideSequenceTrack::KeyFields(usize channel, usize key)
    {
        if (channel != 0 || key >= keys.Size())
            return Instance{};
        return Instance(&keys[key], &TypeOf<ShowHideKey>());
    }

    i32 ShowHideSequenceTrack::ShownAt(f32 time) const noexcept
    {
        i32 shown = -1;
        for (const ShowHideKey& key : keys)
        {
            if (key.time > time)
                break;
            shown = key.shown ? 1 : 0;
        }
        return shown;
    }

    UniquePtr<SequenceTrackRunner> ShowHideSequenceTrack::Begin(const SequenceTrackContext& context) const
    {
        if (context.scene == nullptr)
            return {};
        return MakeUnique<ShowHideRunner>(*context.allocator, *this, *context.scene, context.entity);
    }

    void ShowHideSequenceTrack::Serialize(ISerializer& ar)
    {
        SequenceTrack::Serialize(ar);
        const bool reading = ar.Mode() == SerializeMode::Read;
        Array<f32> times;
        Array<bool> shown;
        if (!reading)
            for (const ShowHideKey& key : keys)
            {
                times.PushBack(key.time);
                shown.PushBack(key.shown);
            }
        foundation::core::Serialize(ar, "keyTime", times);
        foundation::core::Serialize(ar, "keyShown", shown);
        if (reading)
        {
            keys.Clear();
            const usize count = Min(times.Size(), shown.Size());
            for (usize i = 0; i < count; ++i)
                keys.PushBack(ShowHideKey{times[i], shown[i]});
        }
    }

    // === Look At ===

    f32 LookAtSequenceTrack::Duration() const noexcept { return SectionsEnd(sections); }

    void LookAtSequenceTrack::GetSection(usize index, f32& start, f32& length, String& label) const
    {
        const bool valid = index < sections.Size();
        start = valid ? sections[index].start : 0.0f;
        length = valid ? sections[index].duration : 0.0f;
        label = valid && !sections[index].target.IsEmpty() ? Format(u8"Look at {}", sections[index].target) : String(u8"Look at");
    }

    void LookAtSequenceTrack::SetSection(usize index, f32 start, f32 length)
    {
        if (index >= sections.Size())
            return;
        sections[index].start = Max(0.0f, start);
        sections[index].duration = Max(0.0f, length);
    }

    void LookAtSequenceTrack::RemoveSection(usize index)
    {
        if (index < sections.Size())
            sections.RemoveAt(index);
    }

    i32 LookAtSequenceTrack::AddSection(f32 time)
    {
        const usize at = SectionSlot(sections, time);
        sections.Insert(at, LookAtSection{Max(0.0f, time), 1.0f, String{}});
        return static_cast<i32>(at);
    }

    const LookAtSection* LookAtSequenceTrack::SectionAt(f32 time) const noexcept
    {
        for (const LookAtSection& section : sections)
            if (time >= section.start && time <= section.start + section.duration)
                return &section;
        return nullptr;
    }

    Quaternion LookAtSequenceTrack::Facing(Float3 direction) noexcept
    {
        const f32 length = Length(direction);
        if (length < 1e-6f)
            return Quaternion::Identity;
        const Float3 d = direction / length;
        const f32 yaw = Atan2(-d.x, -d.z);
        const f32 pitch = Asin(Clamp(d.y, -1.0f, 1.0f));
        return FromYawPitchRoll(yaw, pitch, 0.0f);
    }

    UniquePtr<SequenceTrackRunner> LookAtSequenceTrack::Begin(const SequenceTrackContext& context) const
    {
        if (context.scene == nullptr || context.play == nullptr)
            return {};
        return MakeUnique<LookAtRunner>(*context.allocator, *context.allocator, *this, *context.scene, context.entity, *context.play);
    }

    void LookAtSequenceTrack::Serialize(ISerializer& ar)
    {
        SequenceTrack::Serialize(ar);
        const bool reading = ar.Mode() == SerializeMode::Read;
        Array<f32> starts;
        Array<f32> durations;
        Array<String> targets;
        if (!reading)
            for (const LookAtSection& section : sections)
            {
                starts.PushBack(section.start);
                durations.PushBack(section.duration);
                targets.PushBack(section.target);
            }
        foundation::core::Serialize(ar, "sectionStart", starts);
        foundation::core::Serialize(ar, "sectionDuration", durations);
        foundation::core::Serialize(ar, "sectionTarget", targets);
        if (reading)
        {
            sections.Clear();
            const usize count = Min(starts.Size(), Min(durations.Size(), targets.Size()));
            for (usize i = 0; i < count; ++i)
                sections.PushBack(LookAtSection{starts[i], durations[i], Move(targets[i])});
        }
    }

    // === Shake ===

    f32 ShakeSequenceTrack::Duration() const noexcept { return SectionsEnd(sections); }

    void ShakeSequenceTrack::GetSection(usize index, f32& start, f32& length, String& label) const
    {
        const bool valid = index < sections.Size();
        start = valid ? sections[index].start : 0.0f;
        length = valid ? sections[index].duration : 0.0f;
        label = name.IsEmpty() ? String(u8"Shake") : name;
    }

    void ShakeSequenceTrack::SetSection(usize index, f32 start, f32 length)
    {
        if (index >= sections.Size())
            return;
        sections[index].start = Max(0.0f, start);
        sections[index].duration = Max(0.0f, length);
    }

    void ShakeSequenceTrack::RemoveSection(usize index)
    {
        if (index < sections.Size())
            sections.RemoveAt(index);
    }

    i32 ShakeSequenceTrack::AddSection(f32 time)
    {
        const usize at = SectionSlot(sections, time);
        ShakeSection section;
        section.start = Max(0.0f, time);
        sections.Insert(at, section);
        return static_cast<i32>(at);
    }

    // Three waves a little apart per axis, faded from full at the section's start to none at its end.
    void ShakeSequenceTrack::ShakeAt(f32 time, Float3& move, Quaternion& turn) const noexcept
    {
        move = Float3::Zero;
        turn = Quaternion::Identity;
        for (const ShakeSection& section : sections)
        {
            const f32 into = time - section.start;
            if (into < 0.0f || into > section.duration || section.duration <= 0.0f)
                continue;
            const f32 fade = 1.0f - into / section.duration;
            const f32 phase = kTwoPi * section.frequency * into;
            const Float3 wave{Wave(phase, 0.0f), Wave(phase * 1.13f, 1.7f), Wave(phase * 0.91f, 3.1f)};
            move += section.amplitude * wave * fade;
            turn = FromYawPitchRoll(DegreesToRadians(section.rotationDegrees.y * wave.z * fade),
                                    DegreesToRadians(section.rotationDegrees.x * wave.x * fade),
                                    DegreesToRadians(section.rotationDegrees.z * wave.y * fade)) *
                   turn;
        }
    }

    UniquePtr<SequenceTrackRunner> ShakeSequenceTrack::Begin(const SequenceTrackContext& context) const
    {
        if (context.scene == nullptr)
            return {};
        return MakeUnique<ShakeRunner>(*context.allocator, *this, *context.scene, context.entity);
    }

    void ShakeSequenceTrack::Serialize(ISerializer& ar)
    {
        SequenceTrack::Serialize(ar);
        const bool reading = ar.Mode() == SerializeMode::Read;
        Array<f32> starts;
        Array<f32> durations;
        Array<Float3> amplitudes;
        Array<Float3> rotations;
        Array<f32> frequencies;
        if (!reading)
            for (const ShakeSection& section : sections)
            {
                starts.PushBack(section.start);
                durations.PushBack(section.duration);
                amplitudes.PushBack(section.amplitude);
                rotations.PushBack(section.rotationDegrees);
                frequencies.PushBack(section.frequency);
            }
        foundation::core::Serialize(ar, "sectionStart", starts);
        foundation::core::Serialize(ar, "sectionDuration", durations);
        foundation::core::Serialize(ar, "sectionAmplitude", amplitudes);
        foundation::core::Serialize(ar, "sectionRotation", rotations);
        foundation::core::Serialize(ar, "sectionFrequency", frequencies);
        if (reading)
        {
            sections.Clear();
            const usize count =
                Min(Min(starts.Size(), durations.Size()), Min(amplitudes.Size(), Min(rotations.Size(), frequencies.Size())));
            for (usize i = 0; i < count; ++i)
                sections.PushBack(ShakeSection{starts[i], durations[i], amplitudes[i], rotations[i], frequencies[i]});
        }
    }

    // === Registration ===

    void RegisterMotionSequenceTracks()
    {
        RttiRegisterValue_ShowHideKey();
        RegisterArrayType<ShowHideKey>();
        RttiRegisterValue_LookAtSection();
        RegisterArrayType<LookAtSection>();
        RttiRegisterValue_ShakeSection();
        RegisterArrayType<ShakeSection>();
        RegisterSequenceTrack<ShowHideSequenceTrack>();
        RegisterSequenceTrack<LookAtSequenceTrack>();
        RegisterSequenceTrack<ShakeSequenceTrack>();
    }
}
