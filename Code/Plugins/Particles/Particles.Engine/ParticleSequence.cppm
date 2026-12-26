// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// particles.engine - the `:sequence` partition: the track kind a sequence plays a part's
/// particle effect with.
///
/// ParticleSequenceTrack: sections in which its part's effect plays, started fresh as a section
/// begins and stopped as it ends, so what is alive then finishes out. A part with no particle effect
/// is skipped and said.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module particles.engine:sequence;

import foundation.core;
import foundation.scene;
import foundation.sequence;

using namespace foundation::core;

export namespace particles
{
    namespace sequence = foundation::sequence;

    /// After the motion kinds (the effect starts where its part has been put), before the cuts.
    inline constexpr i32 kParticleTrackOrder = 400;

    /// A span in which a particle track's effect plays.
    struct ParticleSequenceSection
    {
        f32 start = 0.0f;
        f32 duration = 1.0f;
    };

    class ParticleSequenceTrack final : public sequence::SequenceTrack
    {
        RTTI_OBJECT(ParticleSequenceTrack, sequence::SequenceTrack)
    public:
        Array<ParticleSequenceSection> sections; // by start

        [[nodiscard]] f32 Duration() const noexcept override;
        [[nodiscard]] i32 Order() const noexcept override { return kParticleTrackOrder; }
        [[nodiscard]] UniquePtr<sequence::SequenceTrackRunner> Begin(const sequence::SequenceTrackContext& context) const override;
        void Serialize(ISerializer& ar) override;

        [[nodiscard]] usize SectionCount() const override { return sections.Size(); }
        void GetSection(usize index, f32& start, f32& length, String& label) const override;
        void SetSection(usize index, f32 start, f32 length) override;
        void RemoveSection(usize index) override;
        i32 AddSection(f32 time) override;

        /// The section running at `time`, its end excluded so back to back sections restart; -1
        /// between sections.
        [[nodiscard]] i32 SectionAt(f32 time) const noexcept;
    };

    /// Registers the particles' track kind. Idempotent.
    void RegisterParticleSequenceTracks();
}
