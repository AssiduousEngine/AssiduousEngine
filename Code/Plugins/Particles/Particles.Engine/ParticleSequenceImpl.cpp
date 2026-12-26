// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// particles.engine:sequence - the particle track's runner, serialization and registration.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h"

module particles.engine;

import foundation.core;
import foundation.scene;
import foundation.sequence;

using namespace foundation::core;

namespace particles
{
    REFLECT_VALUE(ParticleSequenceSection, "rtti::particles")
    {
        builder.Property<&ParticleSequenceSection::start>("start")
            .PropAttribute("displayName", String(u8"Start"))
            .Property<&ParticleSequenceSection::duration>("duration")
            .PropAttribute("displayName", String(u8"Duration"));
    }
    REFLECT_MEMBERS(ParticleSequenceTrack, "rtti::particles")
    {
        builder.Attribute("displayName", String(u8"Particles"))
            .Property<&ParticleSequenceTrack::sections>("sections")
            .PropAttribute("displayName", String(u8"Plays"));
    }

    namespace
    {
        class ParticleRunner final : public sequence::SequenceTrackRunner
        {
        public:
            ParticleRunner(const ParticleSequenceTrack& track, ParticleEffectComponentManager& effects, foundation::scene::EntityHandle entity)
                : m_track(&track), m_effects(&effects), m_entity(entity)
            {
            }

            void Evaluate(const sequence::SequenceStep& step) override
            {
                const i32 section = m_track->SectionAt(step.time);
                if (section == m_playing)
                    return;
                if (section >= 0)
                    m_effects->Restart(m_entity);
                else
                    m_effects->Stop(m_entity);
                m_playing = section;
            }

            // An effect the play started stops, whatever the finish: what is alive finishes out.
            void Release(bool restore) override
            {
                (void)restore;
                if (m_playing >= 0 && m_effects->Has(m_entity))
                    m_effects->Stop(m_entity);
                m_playing = -1;
            }

        private:
            const ParticleSequenceTrack* m_track;
            ParticleEffectComponentManager* m_effects;
            foundation::scene::EntityHandle m_entity;
            i32 m_playing = -1;
        };
    }

    f32 ParticleSequenceTrack::Duration() const noexcept
    {
        f32 last = 0.0f;
        for (const ParticleSequenceSection& section : sections)
            last = Max(last, section.start + section.duration);
        return last;
    }

    void ParticleSequenceTrack::GetSection(usize index, f32& start, f32& length, String& label) const
    {
        const bool valid = index < sections.Size();
        start = valid ? sections[index].start : 0.0f;
        length = valid ? sections[index].duration : 0.0f;
        label = name.IsEmpty() ? String(u8"Particles") : name;
    }

    void ParticleSequenceTrack::SetSection(usize index, f32 start, f32 length)
    {
        if (index >= sections.Size())
            return;
        sections[index].start = Max(0.0f, start);
        sections[index].duration = Max(0.0f, length);
    }

    void ParticleSequenceTrack::RemoveSection(usize index)
    {
        if (index < sections.Size())
            sections.RemoveAt(index);
    }

    i32 ParticleSequenceTrack::AddSection(f32 time)
    {
        usize at = 0;
        while (at < sections.Size() && sections[at].start <= time)
            ++at;
        sections.Insert(at, ParticleSequenceSection{Max(0.0f, time), 1.0f});
        return static_cast<i32>(at);
    }

    i32 ParticleSequenceTrack::SectionAt(f32 time) const noexcept
    {
        for (usize i = 0; i < sections.Size(); ++i)
            if (time >= sections[i].start && time < sections[i].start + sections[i].duration)
                return static_cast<i32>(i);
        return -1;
    }

    UniquePtr<sequence::SequenceTrackRunner> ParticleSequenceTrack::Begin(const sequence::SequenceTrackContext& context) const
    {
        ParticleEffectComponentManager* effects =
            context.scene != nullptr ? context.scene->GetSystem<ParticleEffectComponentManager>() : nullptr;
        if (effects == nullptr || !effects->Has(context.entity))
        {
            LOG_WARNING(u8"Sequence", u8"particle track '{}' is bound to an entity with no particle effect - skipped", name);
            return {};
        }
        return MakeUnique<ParticleRunner>(*context.allocator, *this, *effects, context.entity);
    }

    void ParticleSequenceTrack::Serialize(ISerializer& ar)
    {
        SequenceTrack::Serialize(ar);
        const bool reading = ar.Mode() == SerializeMode::Read;
        Array<f32> starts;
        Array<f32> durations;
        if (!reading)
            for (const ParticleSequenceSection& section : sections)
            {
                starts.PushBack(section.start);
                durations.PushBack(section.duration);
            }
        foundation::core::Serialize(ar, "sectionStart", starts);
        foundation::core::Serialize(ar, "sectionDuration", durations);
        if (reading)
        {
            sections.Clear();
            const usize count = Min(starts.Size(), durations.Size());
            for (usize i = 0; i < count; ++i)
                sections.PushBack(ParticleSequenceSection{starts[i], durations[i]});
        }
    }

    void RegisterParticleSequenceTracks()
    {
        static const bool once = []()
        {
            sequence::RegisterSequenceTypes();
            RttiRegisterValue_ParticleSequenceSection();
            RegisterArrayType<ParticleSequenceSection>();
            sequence::RegisterSequenceTrack<ParticleSequenceTrack>();
            return true;
        }();
        (void)once;
    }
}
