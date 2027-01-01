// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.audio core tests on the headless engine (no device; Update() pumps the mixer,
// so the whole voice state machine runs deterministically): handle validity across slot
// generations, the steal policy (a free slot, then a lower priority, then the farthest of
// the same priority), fade-then-reap on stop, pause and resume, recent-play dedupe, buses,
// per-scene groups, streamed voices through IAudioStreamSource, and the codec helpers.

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include <cmath>

import foundation.core;
import foundation.audio;
import foundation.audio.miniaudio; // the backend registered for this suite

using namespace foundation::core;
using namespace foundation::audio;

// The backend this suite's audio engines play through, registered as its plugin's part would be.
namespace
{
    [[maybe_unused]] const bool kMiniaudioBackend = (foundation::audio::RegisterMiniaudioAudioBackend(foundation::core::DefaultAllocator()), true);
}

namespace
{
    [[nodiscard]] Array<i16> MakeTone(f32 seconds, u32 sampleRate, u32 channels,
                                      f32 frequency = 440.0f, f32 amplitude = 0.5f)
    {
        Array<i16> samples;
        const usize frameCount = static_cast<usize>(seconds * static_cast<f32>(sampleRate));
        for (usize frame = 0; frame < frameCount; ++frame)
        {
            const f32 t = static_cast<f32>(frame) / static_cast<f32>(sampleRate);
            const f32 value = amplitude * std::sin(2.0f * 3.14159265f * frequency * t);
            const i16 sample = static_cast<i16>(value * 32000.0f);
            for (u32 channel = 0; channel < channels; ++channel)
            {
                samples.PushBack(sample);
            }
        }
        return samples;
    }

    [[nodiscard]] RefPtr<AudioClip> MakeToneClip(f32 seconds, u32 sampleRate = 8000,
                                                 u32 channels = 1)
    {
        const Array<i16> samples = MakeTone(seconds, sampleRate, channels);
        Array<byte> wav;
        REQUIRE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), channels,
                                   sampleRate, wav));
        RefPtr<AudioClip> clip = MakeRef<AudioClip>(DefaultAllocator());
        AudioClipMetadata metadata;
        REQUIRE(ProbeAudioClipMetadata(Span<const byte>(wav.Data(), wav.Size()), metadata));
        clip->channels = metadata.channels;
        clip->sampleRate = metadata.sampleRate;
        clip->frameCount = metadata.frameCount;
        clip->durationSeconds = metadata.durationSeconds;
        clip->encodedData = wav;
        return clip;
    }

    [[nodiscard]] AudioEngineSettings HeadlessSettings(u32 voiceCount = 8, u32 streamVoiceCount = 2,
                                                       f32 dedupeWindowSeconds = 0.0f)
    {
        AudioEngineSettings settings;
        settings.headless = true;
        settings.voiceCount = voiceCount;
        settings.streamVoiceCount = streamVoiceCount;
        settings.dedupeWindowSeconds = dedupeWindowSeconds;
        return settings;
    }

    // Re-openable in-memory stream source (what the cooked-content adapter does over paks).
    class MemoryStreamSource final : public IAudioStreamSource
    {
    public:
        explicit MemoryStreamSource(Array<byte> bytes) : m_bytes(Move(bytes)) {}
        [[nodiscard]] UniquePtr<IStream> OpenStream() override
        {
            UniquePtr<MemoryStream> stream = MakeUnique<MemoryStream>(DefaultAllocator());
            if (stream->Write(m_bytes.Data(), m_bytes.Size()) != m_bytes.Size())
            {
                return {};
            }
            (void)stream->Seek(0, SeekOrigin::Begin);
            return UniquePtr<IStream>(stream.Release(), DefaultAllocator());
        }

    private:
        Array<byte> m_bytes;
    };

    // A source whose streams refuse a seek to their end or past it, as some containers' decoders
    // refuse a seek to a clip's very end: what a seek the decoder cannot take looks like.
    class EndRefusingStreamSource final : public IAudioStreamSource
    {
    public:
        explicit EndRefusingStreamSource(UniquePtr<IAudioStreamSource> inner) : m_inner(Move(inner)) {}
        [[nodiscard]] UniquePtr<IStream> OpenStream() override
        {
            UniquePtr<IStream> inner = m_inner->OpenStream();
            if (!inner)
            {
                return {};
            }
            return UniquePtr<IStream>(DefaultAllocator().New<EndRefusingStream>(Move(inner)), DefaultAllocator());
        }

    private:
        class EndRefusingStream final : public IStream
        {
        public:
            explicit EndRefusingStream(UniquePtr<IStream> inner) : m_inner(Move(inner)) {}
            [[nodiscard]] u64 Read(void* destination, u64 bytes) override { return m_inner->Read(destination, bytes); }
            [[nodiscard]] u64 Write(const void* source, u64 bytes) override { return m_inner->Write(source, bytes); }
            [[nodiscard]] i64 Seek(i64 offset, SeekOrigin origin) override
            {
                i64 target = offset;
                if (origin == SeekOrigin::Current)
                {
                    target += m_inner->Tell();
                }
                else if (origin == SeekOrigin::End)
                {
                    target += m_inner->Size();
                }
                return target >= m_inner->Size() ? -1 : m_inner->Seek(target, SeekOrigin::Begin);
            }
            [[nodiscard]] i64 Tell() const override { return m_inner->Tell(); }
            [[nodiscard]] i64 Size() const override { return m_inner->Size(); }
            [[nodiscard]] bool IsValid() const override { return m_inner->IsValid(); }

        private:
            UniquePtr<IStream> m_inner;
        };

        UniquePtr<IAudioStreamSource> m_inner;
    };
}

TEST_CASE("audio.engine: headless construction, empty/invalid plays are safely rejected")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    CHECK(engine.IsHeadless());
    CHECK(engine.ActiveVoiceCount() == 0u);

    CHECK_FALSE(engine.Play(RefPtr<AudioClip>{}).IsValid());
    RefPtr<AudioClip> empty = MakeRef<AudioClip>(DefaultAllocator());
    CHECK_FALSE(engine.Play(empty).IsValid());

    RefPtr<AudioClip> garbage = MakeRef<AudioClip>(DefaultAllocator());
    for (int i = 0; i < 64; ++i)
    {
        garbage->encodedData.PushBack(static_cast<byte>(i));
    }
    garbage->channels = 1;
    CHECK_FALSE(engine.Play(garbage).IsValid());

    // Stale/foreign handles are inert everywhere.
    VoiceHandle bogus{3, 7};
    CHECK_FALSE(engine.IsValidHandle(bogus));
    CHECK_FALSE(engine.IsPlaying(bogus));
    engine.Stop(bogus);
    engine.SetPaused(bogus, true);
    engine.SetVoiceVolume(bogus, 0.5f);
    engine.SetVoicePosition(bogus, Float3{1, 2, 3}, Float3{0, 0, 0});
    engine.Update(0.1f);
}

TEST_CASE("audio.engine: a one-shot plays, reaches its end, and reaps - the slot's "
          "generation invalidates the old handle on reuse")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(0.1f);

    const VoiceHandle first = engine.Play(clip);
    REQUIRE(first.IsValid());
    CHECK(engine.IsPlaying(first));
    CHECK(engine.ActiveVoiceCount() == 1u);

    for (int i = 0; i < 6 && engine.IsValidHandle(first); ++i)
    {
        engine.Update(0.05f);
    }
    CHECK_FALSE(engine.IsValidHandle(first));
    CHECK(engine.ActiveVoiceCount() == 0u);

    // The freed slot comes back under a new handle: the old one stays dead.
    const VoiceHandle second = engine.Play(clip);
    REQUIRE(second.IsValid());
    CHECK(second.index == first.index);
    CHECK_FALSE(second == first);
    CHECK_FALSE(engine.IsValidHandle(first));
    CHECK(engine.IsPlaying(second));
}

TEST_CASE("audio.engine: stop always fades (~10 ms) then reaps - the fade-then-reap "
          "state machine is observable")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(0.5f);
    AudioPlayParams params;
    params.loop = true;

    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    engine.Update(0.05f);
    CHECK(engine.IsPlaying(voice));

    engine.Stop(voice);
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.stopping); // fading out, not yet reaped
    CHECK_FALSE(engine.IsPlaying(voice));
    CHECK(engine.IsValidHandle(voice));

    engine.Update(0.1f); // 100 ms >> the 10 ms fade
    CHECK_FALSE(engine.IsValidHandle(voice));
    CHECK(engine.ActiveVoiceCount() == 0u);
}

TEST_CASE("audio.engine: suspended for the background, the voices stay where they are")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(0.3f);
    AudioPlayParams params;
    params.loop = true;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    CHECK_FALSE(engine.IsSuspended());

    engine.Suspend();
    CHECK(engine.IsSuspended());
    engine.Suspend(); // once is enough; a second changes nothing
    CHECK(engine.IsSuspended());
    CHECK(engine.IsValidHandle(voice)); // the output stops, not the voices
    CHECK(engine.IsPlaying(voice));

    engine.Resume();
    CHECK_FALSE(engine.IsSuspended());
    CHECK(engine.IsPlaying(voice));
    engine.Stop(voice);
    engine.Update(0.1f);
}

TEST_CASE("audio.engine: pause fades out but keeps the voice; resume fades back in")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(0.3f);
    AudioPlayParams params;
    params.loop = true;

    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    engine.SetPaused(voice, true);
    CHECK_FALSE(engine.IsPlaying(voice));
    CHECK(engine.IsValidHandle(voice));

    // A paused voice never reaps, no matter how long the engine runs.
    for (int i = 0; i < 10; ++i)
    {
        engine.Update(0.1f);
    }
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.paused);

    engine.SetPaused(voice, false);
    CHECK(engine.IsPlaying(voice));

    engine.Stop(voice);
    engine.Update(0.1f);
    CHECK_FALSE(engine.IsValidHandle(voice));
}

TEST_CASE("audio.engine: steal policy - free slot, then lowest lower priority, then "
          "farthest same priority; all-higher pools reject the play")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings(/*voiceCount=*/2, /*streamVoiceCount=*/0));
    RefPtr<AudioClip> clipA = MakeToneClip(2.0f);
    RefPtr<AudioClip> clipB = MakeToneClip(2.0f, 8000, 1);
    RefPtr<AudioClip> clipC = MakeToneClip(2.0f, 4000, 1);
    RefPtr<AudioClip> clipD = MakeToneClip(2.0f, 16000, 1);

    AudioPlayParams low;
    low.priority = 10;
    low.loop = true;
    const VoiceHandle voiceA = engine.Play(clipA, low);
    low.priority = 20;
    const VoiceHandle voiceB = engine.Play(clipB, low);
    REQUIRE(voiceA.IsValid());
    REQUIRE(voiceB.IsValid());
    CHECK(engine.ActiveVoiceCount() == 2u);

    // Pool full: a higher-priority play steals the lowest priority below it (A at 10).
    // The steal fades: A's handle dies at once, but its ma_sound is not uninitialized yet;
    // it fades on the dying side list while C already plays (no click, a brief overlap).
    AudioPlayParams high;
    high.priority = 30;
    high.loop = true;
    const VoiceHandle voiceC = engine.Play(clipC, high);
    REQUIRE(voiceC.IsValid());
    CHECK_FALSE(engine.IsValidHandle(voiceA));
    CHECK(engine.IsValidHandle(voiceB));
    CHECK(engine.ActiveVoiceCount() == 2u); // addressable voices only
    CHECK(engine.DyingVoiceCount() == 1u);  // A's tail is still mixing

    // The steal fade (~30 ms) lands and the tail reaps.
    for (int i = 0; i < 10; ++i)
    {
        engine.Update(0.05f);
    }
    CHECK(engine.DyingVoiceCount() == 0u);

    // Pool full of strictly higher priorities: the new play is rejected.
    AudioPlayParams lowest;
    lowest.priority = 5;
    CHECK_FALSE(engine.Play(clipD, lowest).IsValid());
    CHECK(engine.IsValidHandle(voiceB));
    CHECK(engine.IsValidHandle(voiceC));
}

TEST_CASE("audio.engine: same-priority contention steals the voice FARTHEST from the listener")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings(/*voiceCount=*/2, /*streamVoiceCount=*/0));
    engine.SetListenerTransform(Float3{0, 0, 0}, Float3{0, 0, -1}, Float3{0, 1, 0},
                                Float3{0, 0, 0});
    RefPtr<AudioClip> clipNear = MakeToneClip(2.0f);
    RefPtr<AudioClip> clipFar = MakeToneClip(2.0f, 8000, 1);
    RefPtr<AudioClip> clipNew = MakeToneClip(2.0f, 4000, 1);

    AudioPlayParams spatial;
    spatial.loop = true;
    spatial.spatial = true;
    spatial.priority = 50;
    spatial.position = Float3{1.0f, 0.0f, 0.0f};
    const VoiceHandle nearVoice = engine.Play(clipNear, spatial);
    spatial.position = Float3{60.0f, 0.0f, 0.0f};
    const VoiceHandle farVoice = engine.Play(clipFar, spatial);
    REQUIRE(nearVoice.IsValid());
    REQUIRE(farVoice.IsValid());

    spatial.position = Float3{2.0f, 0.0f, 0.0f};
    const VoiceHandle newVoice = engine.Play(clipNew, spatial);
    REQUIRE(newVoice.IsValid());
    CHECK(engine.IsValidHandle(nearVoice));      // near survived
    CHECK_FALSE(engine.IsValidHandle(farVoice)); // far was stolen
    CHECK(engine.DyingVoiceCount() == 1u);       // but its tail fades, with no hard cut
}

TEST_CASE("audio.engine: faded steal - the dying list is capacity-bounded (oldest "
          "hard-cuts) and paused victims skip it")
{
    AudioEngineSettings settings = HeadlessSettings(/*voiceCount=*/1, /*streamVoiceCount=*/0);
    settings.dyingVoiceCapacity = 2;
    AudioEngine engine(DefaultAllocator(), settings);
    RefPtr<AudioClip> clips[4] = {MakeToneClip(1.0f), MakeToneClip(1.0f, 4000, 1),
                                  MakeToneClip(1.0f, 16000, 1), MakeToneClip(1.0f, 12000, 1)};

    // Four same-frame plays through a 1-slot pool: each steals the incumbent. The
    // dying list holds at most 2 tails; the overflow hard-cut the oldest.
    AudioPlayParams params;
    params.loop = true;
    params.allowDedupe = false;
    VoiceHandle last;
    for (int i = 0; i < 4; ++i)
    {
        last = engine.Play(clips[i], params);
        REQUIRE(last.IsValid());
    }
    CHECK(engine.ActiveVoiceCount() == 1u);
    CHECK(engine.DyingVoiceCount() == 2u);

    // All tails reap once their fades land; the survivor keeps playing.
    for (int i = 0; i < 10; ++i)
    {
        engine.Update(0.05f);
    }
    CHECK(engine.DyingVoiceCount() == 0u);
    CHECK(engine.IsPlaying(last));

    // A paused victim is already silent: stealing it never busies the dying list.
    engine.SetPaused(last, true);
    const VoiceHandle successor = engine.Play(clips[0], params);
    REQUIRE(successor.IsValid());
    CHECK_FALSE(engine.IsValidHandle(last));
    CHECK(engine.DyingVoiceCount() == 0u);

    // Capacity 0 cuts at once.
    AudioEngineSettings immediate = HeadlessSettings(/*voiceCount=*/1, /*streamVoiceCount=*/0);
    immediate.dyingVoiceCapacity = 0;
    AudioEngine hardEngine(DefaultAllocator(), immediate);
    REQUIRE(hardEngine.Play(clips[0], params).IsValid());
    REQUIRE(hardEngine.Play(clips[1], params).IsValid());
    CHECK(hardEngine.DyingVoiceCount() == 0u);
    CHECK(hardEngine.ActiveVoiceCount() == 1u);
}

TEST_CASE("audio.engine: recent-play dedupe merges same-clip plays inside the window")
{
    AudioEngineSettings settings = HeadlessSettings();
    settings.dedupeWindowSeconds = 1.0f / 30.0f;
    AudioEngine engine(DefaultAllocator(), settings);
    RefPtr<AudioClip> clip = MakeToneClip(1.0f);
    AudioPlayParams params;
    params.loop = true;

    const VoiceHandle first = engine.Play(clip, params);
    const VoiceHandle merged = engine.Play(clip, params); // same frame: merges
    REQUIRE(first.IsValid());
    CHECK(merged == first);
    CHECK(engine.ActiveVoiceCount() == 1u);

    engine.Update(0.1f); // window expired
    const VoiceHandle second = engine.Play(clip, params);
    REQUIRE(second.IsValid());
    CHECK_FALSE(second == first);
    CHECK(engine.ActiveVoiceCount() == 2u);
}

TEST_CASE("audio.engine: dedupe opt-out - persistent sources sharing a clip stay distinct")
{
    // The component path plays with allowDedupe=false: four authored emitters sharing
    // one clip autoplay in the same instant and must each get their own voice (the
    // one-shot window would merge all but one of them).
    AudioEngineSettings settings = HeadlessSettings();
    settings.dedupeWindowSeconds = 1.0f / 30.0f;
    AudioEngine engine(DefaultAllocator(), settings);
    RefPtr<AudioClip> clip = MakeToneClip(1.0f);
    AudioPlayParams params;
    params.loop = true;
    params.spatial = true;
    params.allowDedupe = false;

    VoiceHandle voices[4];
    for (int i = 0; i < 4; ++i)
    {
        params.position = Float3{static_cast<f32>(i) * 10.0f, 0.0f, 0.0f};
        voices[i] = engine.Play(clip, params);
        REQUIRE(voices[i].IsValid());
    }
    CHECK(engine.ActiveVoiceCount() == 4u);
    for (int i = 1; i < 4; ++i)
    {
        CHECK_FALSE(voices[i] == voices[0]);
    }

    // Opt-out plays must not arm the window either: a later defaulted (dedupe-eligible)
    // play still creates a fresh voice instead of merging into a persistent source.
    AudioPlayParams oneShot;
    const VoiceHandle shot = engine.Play(clip, oneShot);
    REQUIRE(shot.IsValid());
    for (int i = 0; i < 4; ++i)
    {
        CHECK_FALSE(shot == voices[i]);
    }
    CHECK(engine.ActiveVoiceCount() == 5u);
}

TEST_CASE("audio.engine: voice parameter setters land (volume/pitch/pan/position/looping)")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(0.5f);
    AudioPlayParams params;
    params.spatial = true;
    params.loop = true;
    params.pitch = 1.5f; // resamples
    params.volume = 0.75f;

    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(1.5f));
    CHECK(status.volume == doctest::Approx(0.75f));
    CHECK(status.spatial);

    engine.SetVoicePitch(voice, 0.5f);
    engine.SetVoiceVolume(voice, 0.25f);
    engine.SetVoicePosition(voice, Float3{3, 4, 5}, Float3{1, 0, 0});
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(0.5f));
    CHECK(status.volume == doctest::Approx(0.25f));
    CHECK(status.position.x == doctest::Approx(3.0f));
    CHECK(status.position.z == doctest::Approx(5.0f));

    engine.SetVoiceLooping(voice, false);
    for (int i = 0; i < 20 && engine.IsValidHandle(voice); ++i)
    {
        engine.Update(0.1f);
    }
    CHECK_FALSE(engine.IsValidHandle(voice)); // un-looped voice runs out and reaps
}

TEST_CASE("audio.engine: pitch and volume ease over a duration, hold while paused, and a timed "
          "stop fades out over its time")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(0.5f);
    AudioPlayParams params;
    params.loop = true;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());

    // Eased: unchanged at once, part of the way at half time, there at the end.
    engine.SetVoicePitch(voice, 2.0f, 1.0f);
    engine.SetVoiceVolume(voice, 0.2f, 1.0f);
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(1.0f));
    engine.Update(0.25f); // (Update takes at most 0.25 s a step: its hitch clamp)
    engine.Update(0.25f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(1.5f)); // the ease is symmetric: half way at half time
    CHECK(status.volume == doctest::Approx(0.6f));

    // Paused, the ease holds its place; resumed, it finishes.
    engine.SetPaused(voice, true);
    engine.Update(0.25f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(1.5f));
    engine.SetPaused(voice, false);
    engine.Update(0.25f);
    engine.Update(0.25f);
    engine.Update(0.1f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(2.0f));
    CHECK(status.volume == doctest::Approx(0.2f));

    // A plain set lands at once and ends any ease; a rate of 0 is held off (it would stall).
    engine.SetVoicePitch(voice, 0.5f, 1.0f);
    engine.SetVoicePitch(voice, 0.0f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(0.01f));
    engine.Update(0.25f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.pitch == doctest::Approx(0.01f));

    // A timed stop: fading (no longer playing) for its time, then reaped.
    engine.Stop(voice, 0.5f);
    CHECK_FALSE(engine.IsPlaying(voice));
    engine.Update(0.2f);
    CHECK(engine.IsValidHandle(voice));
    for (int i = 0; i < 6; ++i)
    {
        engine.Update(0.1f);
    }
    CHECK_FALSE(engine.IsValidHandle(voice));
}

TEST_CASE("audio.engine: spatializing a stereo clip downmixes with a one-time warning "
          "(runtime mono-guard) and still plays")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> stereo = MakeToneClip(0.2f, 8000, 2);
    AudioPlayParams params;
    params.spatial = true;
    const VoiceHandle voice = engine.Play(stereo, params);
    REQUIRE(voice.IsValid());
    CHECK(engine.IsPlaying(voice));
    engine.Update(0.05f);
    engine.Stop(voice);
    engine.Update(0.1f);
    CHECK_FALSE(engine.IsValidHandle(voice));
}

TEST_CASE("audio.engine: bus volumes and mutes are independent and re-appliable")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    CHECK(engine.BusVolume(AudioBus::Master) == doctest::Approx(1.0f));
    engine.SetBusVolume(AudioBus::Music, 0.3f);
    CHECK(engine.BusVolume(AudioBus::Music) == doctest::Approx(0.3f));
    CHECK(engine.BusVolume(AudioBus::Effects) == doctest::Approx(1.0f));

    engine.SetBusMuted(AudioBus::Music, true);
    CHECK(engine.BusMuted(AudioBus::Music));
    CHECK(engine.BusVolume(AudioBus::Music) == doctest::Approx(0.3f)); // remembered
    engine.SetBusMuted(AudioBus::Music, false);
    CHECK_FALSE(engine.BusMuted(AudioBus::Music));
}

TEST_CASE("audio.engine: master volume defaults to 1, clamps at zero, allows boost")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    CHECK(engine.MasterVolume() == doctest::Approx(1.0f)); // fresh engine

    engine.SetMasterVolume(0.25f);
    CHECK(engine.MasterVolume() == doctest::Approx(0.25f));

    engine.SetMasterVolume(-3.0f); // negative clamps to silence, never inverts phase
    CHECK(engine.MasterVolume() == doctest::Approx(0.0f));

    engine.SetMasterVolume(2.0f); // > 1 is a legitimate boost, not clamped
    CHECK(engine.MasterVolume() == doctest::Approx(2.0f));
}

TEST_CASE("audio.engine: per-scene groups - pause halts the scene's voices in place, "
          "stop fades them out, destroy frees them immediately")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(1.0f);
    const u64 sceneGroup = engine.CreateSceneGroup();
    REQUIRE(sceneGroup != 0u);

    AudioPlayParams params;
    params.loop = true;
    params.sceneGroup = sceneGroup;
    const VoiceHandle voice = engine.Play(clip, params);
    AudioPlayParams globalParams;
    globalParams.loop = true;
    RefPtr<AudioClip> globalClip = MakeToneClip(1.0f, 4000, 1);
    const VoiceHandle globalVoice = engine.Play(globalClip, globalParams);
    REQUIRE(voice.IsValid());
    REQUIRE(globalVoice.IsValid());

    engine.SetSceneGroupPaused(sceneGroup, true);
    CHECK(engine.IsSceneGroupPaused(sceneGroup));
    for (int i = 0; i < 5; ++i)
    {
        engine.Update(0.1f);
    }
    CHECK(engine.IsValidHandle(voice));       // held, not reaped
    CHECK(engine.IsValidHandle(globalVoice)); // untouched by the scene pause

    engine.SetSceneGroupPaused(sceneGroup, false);
    CHECK_FALSE(engine.IsSceneGroupPaused(sceneGroup));

    engine.StopSceneGroup(sceneGroup);
    engine.Update(0.2f);
    CHECK_FALSE(engine.IsValidHandle(voice));
    CHECK(engine.IsValidHandle(globalVoice));

    const VoiceHandle again = engine.Play(clip, params);
    REQUIRE(again.IsValid());
    engine.DestroySceneGroup(sceneGroup);
    CHECK_FALSE(engine.IsValidHandle(again)); // immediate teardown
    CHECK(engine.IsValidHandle(globalVoice));
}

TEST_CASE("audio.engine: a run's stop ends its music, one-shots and scenes' voices, nothing else")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings(/*voiceCount=*/8, /*streamVoiceCount=*/2));
    RefPtr<AudioClip> music = MakeToneClip(2.0f);
    RefPtr<AudioClip> shot = MakeToneClip(2.0f, 4000, 1);
    RefPtr<AudioClip> source = MakeToneClip(2.0f, 16000, 1);
    const u64 run = engine.CreateRunGroup();
    const u64 other = engine.CreateRunGroup();
    REQUIRE(run != 0u);
    REQUIRE(other != run);
    const u64 scene = engine.CreateSceneGroup(run);

    const VoiceHandle runMusic = engine.PlayMusic(music, 0.0f, 1.0f, run);
    AudioPlayParams shotParams;
    shotParams.loop = true;
    shotParams.runGroup = run;
    const VoiceHandle runShot = engine.Play(shot, shotParams);
    AudioPlayParams sceneParams;
    sceneParams.loop = true;
    sceneParams.sceneGroup = scene; // a scene of the run: the run is the scene's
    const VoiceHandle sceneVoice = engine.Play(source, sceneParams);
    const VoiceHandle otherMusic = engine.PlayMusic(music, 0.0f, 1.0f, other);
    AudioPlayParams globalParams;
    globalParams.loop = true;
    const VoiceHandle editorVoice = engine.Play(MakeToneClip(2.0f, 12000, 1), globalParams);
    REQUIRE(runMusic.IsValid());
    REQUIRE(runShot.IsValid());
    REQUIRE(sceneVoice.IsValid());
    REQUIRE(otherMusic.IsValid());
    REQUIRE(editorVoice.IsValid());
    // Two runs' music slots are their own: the second run's music left the first's playing.
    CHECK(engine.IsPlaying(runMusic));
    CHECK(engine.MusicVoice(run) == runMusic);
    CHECK(engine.MusicVoice(other) == otherMusic);

    engine.StopRunGroup(run, 0.05f);
    engine.Update(0.2f);
    CHECK_FALSE(engine.IsValidHandle(runMusic));
    CHECK_FALSE(engine.IsValidHandle(runShot));
    CHECK_FALSE(engine.IsValidHandle(sceneVoice));
    CHECK_FALSE(engine.MusicVoice(run).IsValid());
    CHECK(engine.IsPlaying(otherMusic)); // another run plays on
    CHECK(engine.IsPlaying(editorVoice)); // and the editor's own sounds

    // Destroy frees at once (no fade), its scenes' voices included.
    const VoiceHandle again = engine.Play(source, sceneParams);
    REQUIRE(again.IsValid());
    engine.DestroyRunGroup(run);
    CHECK_FALSE(engine.IsValidHandle(again));
    CHECK(engine.IsPlaying(otherMusic));
}

TEST_CASE("audio.engine: a paused run freezes its voices; a muted run keeps them advancing")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(4.0f);
    const u64 run = engine.CreateRunGroup();
    AudioPlayParams params;
    params.loop = true;
    params.runGroup = run;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    engine.Update(0.2f);

    const auto cursor = [&]
    {
        VoiceStatus status;
        REQUIRE(engine.GetVoiceStatus(voice, status));
        return status.cursorSeconds;
    };
    engine.SetRunGroupPaused(run, true);
    engine.Update(0.05f); // the declick fade lands
    const f32 pausedAt = cursor();
    for (int i = 0; i < 5; ++i)
    {
        engine.Update(0.1f);
    }
    CHECK(engine.IsRunGroupPaused(run));
    CHECK(cursor() == doctest::Approx(pausedAt).epsilon(0.01)); // frozen in place
    engine.SetRunGroupPaused(run, false);

    engine.SetRunGroupMuted(run, true);
    CHECK(engine.IsRunGroupMuted(run));
    const f32 mutedAt = cursor();
    for (int i = 0; i < 5; ++i)
    {
        engine.Update(0.1f);
    }
    CHECK(cursor() > mutedAt + 0.4f); // silent, but its timeline stays true
    CHECK(engine.IsValidHandle(voice));
}

TEST_CASE("audio.engine: a run's bus gains are its own")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    const u64 run = engine.CreateRunGroup();
    const u64 other = engine.CreateRunGroup();
    engine.SetRunBusVolume(run, AudioBus::Music, 0.25f);
    engine.SetRunBusMuted(run, AudioBus::Effects, true);
    CHECK(engine.RunBusVolume(run, AudioBus::Music) == doctest::Approx(0.25f));
    CHECK(engine.RunBusMuted(run, AudioBus::Effects));
    // Neither the engine's buses (the editor's) nor another run's moved.
    CHECK(engine.BusVolume(AudioBus::Music) == doctest::Approx(1.0f));
    CHECK_FALSE(engine.BusMuted(AudioBus::Effects));
    CHECK(engine.RunBusVolume(other, AudioBus::Music) == doctest::Approx(1.0f));
    CHECK_FALSE(engine.RunBusMuted(other, AudioBus::Effects));
    // A run that does not exist reads the neutral gain.
    CHECK(engine.RunBusVolume(9999u, AudioBus::Music) == doctest::Approx(1.0f));
}

TEST_CASE("audio.engine: streamed clips play from an IAudioStreamSource through the "
          "stream voice pool (the pak-facing seam)")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings(/*voiceCount=*/2, /*streamVoiceCount=*/1));
    const Array<i16> samples = MakeTone(0.5f, 8000, 1);
    Array<byte> wav;
    REQUIRE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), 1, 8000, wav));

    RefPtr<AudioClip> clip = MakeRef<AudioClip>(DefaultAllocator());
    AudioClipMetadata metadata;
    REQUIRE(ProbeAudioClipMetadata(Span<const byte>(wav.Data(), wav.Size()), metadata));
    clip->channels = metadata.channels;
    clip->sampleRate = metadata.sampleRate;
    clip->frameCount = metadata.frameCount;
    clip->durationSeconds = metadata.durationSeconds;
    clip->stream = true;
    clip->streamSource = UniquePtr<IAudioStreamSource>(
        DefaultAllocator().New<MemoryStreamSource>(wav), DefaultAllocator());

    AudioPlayParams params;
    params.bus = AudioBus::Music;
    params.loop = true;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    // The stream pool is its own: both main voices still play beside the stream.
    AudioPlayParams tone;
    tone.loop = true;
    const VoiceHandle mainA = engine.Play(MakeToneClip(1.0f), tone);
    const VoiceHandle mainB = engine.Play(MakeToneClip(1.0f, 4000, 1), tone);
    CHECK(mainA.IsValid());
    CHECK(mainB.IsValid());
    CHECK(engine.IsPlaying(voice));
    engine.Stop(mainA);
    engine.Stop(mainB);
    CHECK(engine.IsPlaying(voice));
    engine.Update(0.1f);
    CHECK(engine.IsPlaying(voice));

    // The stream pool is its own contention domain: a second stream play cannot steal
    // a same-priority non-spatial voice, but is rejected when the pool is full of higher
    // priority.
    AudioPlayParams lower;
    lower.bus = AudioBus::Music;
    lower.priority = 1;
    RefPtr<AudioClip> other = MakeRef<AudioClip>(DefaultAllocator());
    other->channels = metadata.channels;
    other->sampleRate = metadata.sampleRate;
    other->frameCount = metadata.frameCount;
    other->durationSeconds = metadata.durationSeconds;
    other->stream = true;
    other->streamSource = UniquePtr<IAudioStreamSource>(
        DefaultAllocator().New<MemoryStreamSource>(wav), DefaultAllocator());
    CHECK_FALSE(engine.Play(other, lower).IsValid());

    engine.Stop(voice);
    engine.Update(0.2f);
    CHECK_FALSE(engine.IsValidHandle(voice));
}

TEST_CASE("audio.engine: StopAll fades every voice out")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clipA = MakeToneClip(1.0f);
    RefPtr<AudioClip> clipB = MakeToneClip(1.0f, 4000, 1);
    AudioPlayParams params;
    params.loop = true;
    const VoiceHandle voiceA = engine.Play(clipA, params);
    const VoiceHandle voiceB = engine.Play(clipB, params);
    REQUIRE(voiceA.IsValid());
    REQUIRE(voiceB.IsValid());

    engine.StopAll();
    engine.Update(0.2f);
    CHECK(engine.ActiveVoiceCount() == 0u);
    CHECK_FALSE(engine.IsValidHandle(voiceA));
    CHECK_FALSE(engine.IsValidHandle(voiceB));
}

TEST_CASE("audio.engine: distance low-pass glides open -> floor across [min, max] distance")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    engine.SetListenerTransform(Float3{0, 0, 0}, Float3{0, 0, -1}, Float3{0, 1, 0},
                                Float3{0, 0, 0});
    RefPtr<AudioClip> clip = MakeToneClip(2.0f);

    AudioPlayParams params;
    params.loop = true;
    params.spatial = true;
    params.minDistance = 2.0f;
    params.maxDistance = 20.0f;
    params.distanceLowpassHz = 4000.0f;
    params.position = Float3{0.0f, 0.0f, -2.0f}; // at minDistance: fully open
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    engine.Update(1.0f / 60.0f);

    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    const f32 openCutoff = status.lowpassCutoffHz;
    CHECK(openCutoff > 15000.0f); // inside minDistance = no audible muffling

    // Far: the cutoff lands on the floor.
    engine.SetVoicePosition(voice, Float3{0.0f, 0.0f, -20.0f}, Float3{});
    engine.Update(1.0f / 60.0f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.lowpassCutoffHz == doctest::Approx(4000.0f).epsilon(0.02));

    // Midway: strictly between the endpoints (the glide is monotonic).
    engine.SetVoicePosition(voice, Float3{0.0f, 0.0f, -11.0f}, Float3{});
    engine.Update(1.0f / 60.0f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.lowpassCutoffHz > 4100.0f);
    CHECK(status.lowpassCutoffHz < openCutoff - 100.0f);

    // 0 Hz disables the filter entirely: no node, no cutoff reported.
    AudioPlayParams unfiltered = params;
    unfiltered.distanceLowpassHz = 0.0f;
    const VoiceHandle plain = engine.Play(clip, unfiltered);
    REQUIRE(plain.IsValid());
    engine.Update(1.0f / 60.0f);
    REQUIRE(engine.GetVoiceStatus(plain, status));
    CHECK(status.lowpassCutoffHz == 0.0f);
}

TEST_CASE("audio.engine: PlayMusic cross-fades - old voice fades out while the new plays")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> trackA = MakeToneClip(3.0f);
    RefPtr<AudioClip> trackB = MakeToneClip(3.0f);

    const VoiceHandle first = engine.PlayMusic(trackA, 0.2f);
    REQUIRE(first.IsValid());
    CHECK(engine.MusicVoice() == first);
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(first, status));
    CHECK(status.bus == AudioBus::Music);
    CHECK(status.playing);

    // Cross-fade to B: A enters its fade-out, B is the tracked music voice, both alive
    // through the overlap window.
    const VoiceHandle second = engine.PlayMusic(trackB, 0.2f);
    REQUIRE(second.IsValid());
    CHECK_FALSE(second == first);
    CHECK(engine.MusicVoice() == second);
    REQUIRE(engine.GetVoiceStatus(first, status));
    CHECK(status.stopping);
    REQUIRE(engine.GetVoiceStatus(second, status));
    CHECK(status.playing);
    CHECK(engine.ActiveVoiceCount() == 2u);

    // The fade lands: A reaps; B keeps playing.
    for (int i = 0; i < 40; ++i)
    {
        engine.Update(1.0f / 60.0f);
    } // ~0.66 s
    CHECK_FALSE(engine.GetVoiceStatus(first, status));
    REQUIRE(engine.GetVoiceStatus(second, status));
    CHECK(status.playing);

    // StopMusic fades the tracked voice and forgets it.
    engine.StopMusic(0.1f);
    CHECK_FALSE(engine.MusicVoice().IsValid());
    for (int i = 0; i < 30; ++i)
    {
        engine.Update(1.0f / 60.0f);
    }
    CHECK(engine.ActiveVoiceCount() == 0u);
}

TEST_CASE("audio.engine: bus layout applies volumes/mutes and splices effect chains")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    layout.buses[static_cast<usize>(AudioBus::Music)].volume = 0.5f;
    layout.buses[static_cast<usize>(AudioBus::UI)].muted = true;
    AudioBusEffectDesc lowpass;
    lowpass.kind = AudioBusEffectKind::Lowpass;
    lowpass.frequencyHz = 2000.0f;
    AudioBusEffectDesc delay;
    delay.kind = AudioBusEffectKind::Delay;
    delay.delaySeconds = 0.1f;
    delay.delayDecay = 0.4f;
    layout.buses[static_cast<usize>(AudioBus::Effects)].effects.PushBack(lowpass);
    layout.buses[static_cast<usize>(AudioBus::Effects)].effects.PushBack(delay);

    engine.ApplyBusLayout(layout);
    CHECK(engine.BusVolume(AudioBus::Music) == doctest::Approx(0.5f));
    CHECK(engine.BusMuted(AudioBus::UI));
    CHECK(engine.BusEffectCount(AudioBus::Effects) == 2u);
    CHECK(engine.BusEffectCount(AudioBus::Master) == 0u);

    // Voices still route and play through the spliced chain.
    RefPtr<AudioClip> clip = MakeToneClip(0.5f);
    AudioPlayParams params;
    params.loop = true;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    engine.Update(1.0f / 60.0f);
    CHECK(engine.IsPlaying(voice));

    // Re-apply an empty layout: chains tear down cleanly, the voice survives.
    engine.ApplyBusLayout(AudioBusLayout{});
    CHECK(engine.BusEffectCount(AudioBus::Effects) == 0u);
    engine.Update(1.0f / 60.0f);
    CHECK(engine.IsPlaying(voice));
}

TEST_CASE("audio.engine: VoiceStatus.cursorSeconds is the TRUE voice cursor - it "
          "advances with the mixer and wraps on loop")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(1.0f); // 1 s one-shot
    AudioPlayParams params;
    params.allowDedupe = false;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());

    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    const f32 start = status.cursorSeconds;
    CHECK(start >= 0.0f);
    CHECK(start < 0.05f);

    // Pump ~0.3 s of mixing: the cursor advances with the data, not wall time.
    for (int i = 0; i < 18; ++i)
    {
        engine.Update(1.0f / 60.0f);
    }
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds > start + 0.2f);
    CHECK(status.cursorSeconds < 0.6f);
    const f32 mid = status.cursorSeconds;

    // A paused voice's cursor holds still.
    engine.SetPaused(voice, true);
    for (int i = 0; i < 12; ++i)
    {
        engine.Update(1.0f / 60.0f);
    }
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds == doctest::Approx(mid).epsilon(0.02));
    engine.SetPaused(voice, false);

    // Looping wraps: a 0.25 s loop pumped ~0.6 s reads back inside the clip.
    RefPtr<AudioClip> shortClip = MakeToneClip(0.25f, 8000, 1);
    AudioPlayParams loopParams;
    loopParams.loop = true;
    loopParams.allowDedupe = false;
    const VoiceHandle looping = engine.Play(shortClip, loopParams);
    REQUIRE(looping.IsValid());
    for (int i = 0; i < 36; ++i)
    {
        engine.Update(1.0f / 60.0f);
    }
    REQUIRE(engine.GetVoiceStatus(looping, status));
    CHECK(engine.IsPlaying(looping));
    CHECK(status.cursorSeconds >= 0.0f);
    CHECK(status.cursorSeconds < 0.26f); // wrapped, not 0.6
}

TEST_CASE("audio.engine: named custom buses - layout realizes the tree, voices route by "
          "name, volume/mute/effects work like fixed buses")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    AudioNamedBus drums;
    drums.name = String(u8"drums");
    drums.parent = String(u8"Effects");
    drums.settings.volume = 0.5f;
    AudioBusEffectDesc lowpass;
    lowpass.kind = AudioBusEffectKind::Lowpass;
    lowpass.frequencyHz = 1500.0f;
    drums.settings.effects.PushBack(lowpass);
    AudioNamedBus quiet;
    quiet.name = String(u8"quiet");
    quiet.parent = String(u8"drums"); // custom-under-custom nesting
    quiet.settings.muted = true;
    layout.customBuses.PushBack(drums);
    layout.customBuses.PushBack(quiet);
    engine.ApplyBusLayout(layout);

    CHECK(engine.NamedBusCount() == 2u);
    CHECK(engine.HasNamedBus(u8"drums"));
    CHECK(engine.HasNamedBus(u8"quiet"));
    CHECK_FALSE(engine.HasNamedBus(u8"nope"));
    CHECK(engine.NamedBusVolume(u8"drums") == doctest::Approx(0.5f));
    CHECK(engine.NamedBusMuted(u8"quiet"));
    CHECK(engine.NamedBusEffectCount(u8"drums") == 1u);
    CHECK(engine.BusEffectCount(AudioBus::Effects) == 0u); // fixed buses untouched

    // Voices address the custom bus by name; unknown names fall back to the enum bus.
    RefPtr<AudioClip> clip = MakeToneClip(1.0f);
    AudioPlayParams params;
    params.loop = true;
    params.busName = String(u8"drums");
    const VoiceHandle onDrums = engine.Play(clip, params);
    REQUIRE(onDrums.IsValid());
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(onDrums, status));
    CHECK(status.busName.AsView() == StringView(u8"drums"));

    AudioPlayParams unknown;
    unknown.loop = true;
    unknown.busName = String(u8"missing");
    unknown.allowDedupe = false;
    const VoiceHandle fallback = engine.Play(clip, unknown);
    REQUIRE(fallback.IsValid());
    REQUIRE(engine.GetVoiceStatus(fallback, status));
    CHECK(status.busName.IsEmpty());
    CHECK(status.bus == AudioBus::Effects);

    // Live named-bus tuning mirrors the fixed accessors.
    engine.SetNamedBusVolume(u8"drums", 0.25f);
    CHECK(engine.NamedBusVolume(u8"drums") == doctest::Approx(0.25f));
    engine.SetNamedBusMuted(u8"drums", true);
    CHECK(engine.NamedBusMuted(u8"drums"));
    engine.SetNamedBusMuted(u8"drums", false);
    CHECK(engine.NamedBusVolume(u8"drums") == doctest::Approx(0.25f)); // remembered

    engine.Update(1.0f / 60.0f);
    CHECK(engine.IsPlaying(onDrums));
}

TEST_CASE("audio.engine: a layout rebuild keeps voices ALIVE - kept buses update in "
          "place, removed buses re-home their voices to the fixed fallback")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    AudioNamedBus drums;
    drums.name = String(u8"drums");
    drums.parent = String(u8"Effects");
    layout.customBuses.PushBack(drums);
    AudioNamedBus voices;
    voices.name = String(u8"voices");
    layout.customBuses.PushBack(voices);
    engine.ApplyBusLayout(layout);

    RefPtr<AudioClip> clipA = MakeToneClip(1.0f);
    RefPtr<AudioClip> clipB = MakeToneClip(1.0f, 4000, 1);
    AudioPlayParams params;
    params.loop = true;
    params.busName = String(u8"drums");
    const VoiceHandle onDrums = engine.Play(clipA, params);
    params.busName = String(u8"voices");
    params.allowDedupe = false;
    const VoiceHandle onVoices = engine.Play(clipB, params);
    REQUIRE(onDrums.IsValid());
    REQUIRE(onVoices.IsValid());

    // Rebuild without "voices": drums persists (voice keeps its name), the removed
    // bus's voice survives on its fixed fallback (busName clears).
    AudioBusLayout rebuilt;
    AudioNamedBus drumsKept;
    drumsKept.name = String(u8"drums");
    drumsKept.parent = String(u8"Music"); // re-parent while live
    drumsKept.settings.volume = 0.8f;
    rebuilt.customBuses.PushBack(drumsKept);
    engine.ApplyBusLayout(rebuilt);

    CHECK(engine.NamedBusCount() == 1u);
    CHECK(engine.NamedBusVolume(u8"drums") == doctest::Approx(0.8f));
    engine.Update(1.0f / 60.0f);
    CHECK(engine.IsPlaying(onDrums));
    CHECK(engine.IsPlaying(onVoices));
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(onDrums, status));
    CHECK(status.busName.AsView() == StringView(u8"drums"));
    REQUIRE(engine.GetVoiceStatus(onVoices, status));
    CHECK(status.busName.IsEmpty()); // re-homed to the fixed bus
    engine.Update(1.0f / 60.0f);
    CHECK(engine.IsPlaying(onVoices));
}

TEST_CASE("audio.engine: custom-bus degenerates defuse - parent cycles land on Master, "
          "unknown parents warn, duplicates and fixed-name shadows are skipped")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    AudioNamedBus a;
    a.name = String(u8"a");
    a.parent = String(u8"b");
    AudioNamedBus b;
    b.name = String(u8"b");
    b.parent = String(u8"a"); // a <-> b cycle
    AudioNamedBus orphan;
    orphan.name = String(u8"orphan");
    orphan.parent = String(u8"ghost"); // unknown parent: Master
    AudioNamedBus dupe;
    dupe.name = String(u8"a"); // duplicate: skipped
    AudioNamedBus shadow;
    shadow.name = String(u8"Effects"); // shadows a fixed bus: skipped
    layout.customBuses.PushBack(a);
    layout.customBuses.PushBack(b);
    layout.customBuses.PushBack(orphan);
    layout.customBuses.PushBack(dupe);
    layout.customBuses.PushBack(shadow);
    engine.ApplyBusLayout(layout);

    CHECK(engine.NamedBusCount() == 3u); // a, b, orphan
    CHECK(engine.HasNamedBus(u8"a"));
    CHECK(engine.HasNamedBus(u8"b"));
    CHECK(engine.HasNamedBus(u8"orphan"));
    CHECK_FALSE(engine.HasNamedBus(u8"Effects"));

    // The defused graph still mixes: play on every custom bus, pump, all audible.
    RefPtr<AudioClip> clip = MakeToneClip(0.5f);
    AudioPlayParams params;
    params.loop = true;
    params.allowDedupe = false;
    const StringView names[3] = {u8"a", u8"b", u8"orphan"};
    for (StringView name : names)
    {
        params.busName = String(name);
        const VoiceHandle voice = engine.Play(clip, params);
        REQUIRE(voice.IsValid());
    }
    engine.Update(0.1f);
    CHECK(engine.ActiveVoiceCount() == 3u);
}

TEST_CASE("audio.engine: scene-group pause freezes custom-bus voices too (through the "
          "scene's child group under the custom bus)")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    AudioNamedBus drums;
    drums.name = String(u8"drums");
    layout.customBuses.PushBack(drums);
    engine.ApplyBusLayout(layout);

    const u64 sceneGroup = engine.CreateSceneGroup();
    REQUIRE(sceneGroup != 0u);
    RefPtr<AudioClip> clip = MakeToneClip(1.0f);
    AudioPlayParams params;
    params.loop = true;
    params.sceneGroup = sceneGroup;
    params.busName = String(u8"drums");
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());

    engine.Update(0.2f);
    engine.SetSceneGroupPaused(sceneGroup, true);
    engine.Update(0.05f); // the declick lands
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    const f32 pausedAt = status.cursorSeconds;
    for (int i = 0; i < 5; ++i)
    {
        engine.Update(0.1f);
    }
    CHECK(engine.IsValidHandle(voice)); // held, not reaped
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.busName.AsView() == StringView(u8"drums"));
    CHECK(status.cursorSeconds == doctest::Approx(pausedAt).epsilon(0.01)); // frozen in place

    engine.SetSceneGroupPaused(sceneGroup, false);
    engine.Update(0.1f);
    CHECK(engine.IsPlaying(voice));

    engine.DestroySceneGroup(sceneGroup);
    CHECK_FALSE(engine.IsValidHandle(voice));
}

TEST_CASE("audio.engine: a run reaches its custom-bus voices through the graph, with gains of "
          "its own, and a layout rebuild keeps them playing")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    AudioNamedBus drums;
    drums.name = String(u8"drums");
    drums.parent = String(u8"Music");
    layout.customBuses.PushBack(drums);
    engine.ApplyBusLayout(layout);

    const u64 run = engine.CreateRunGroup();
    const u64 other = engine.CreateRunGroup();
    const u64 scene = engine.CreateSceneGroup(run);
    RefPtr<AudioClip> clip = MakeToneClip(4.0f);
    AudioPlayParams params;
    params.loop = true;
    params.busName = String(u8"drums");
    params.sceneGroup = scene; // through the scene's child, the run's child, drums, then Music
    const VoiceHandle voice = engine.Play(clip, params);
    AudioPlayParams otherParams = params;
    otherParams.sceneGroup = 0;
    otherParams.runGroup = other;
    const VoiceHandle otherVoice = engine.Play(MakeToneClip(4.0f, 4000, 1), otherParams);
    REQUIRE(voice.IsValid());
    REQUIRE(otherVoice.IsValid());
    engine.Update(0.2f);

    // The run's own gain for the named bus: neither the bus nor another run moves.
    engine.SetRunNamedBusVolume(run, u8"drums", 0.3f);
    engine.SetRunNamedBusMuted(other, u8"drums", true);
    CHECK(engine.RunNamedBusVolume(run, u8"drums") == doctest::Approx(0.3f));
    CHECK(engine.NamedBusVolume(u8"drums") == doctest::Approx(1.0f));
    CHECK(engine.RunNamedBusVolume(other, u8"drums") == doctest::Approx(1.0f));
    CHECK(engine.RunNamedBusMuted(other, u8"drums"));
    CHECK_FALSE(engine.RunNamedBusMuted(run, u8"drums"));

    // The run's pause halts its child under the custom bus: the voice's cursor freezes.
    const auto cursor = [&](VoiceHandle handle)
    {
        VoiceStatus status;
        REQUIRE(engine.GetVoiceStatus(handle, status));
        return status.cursorSeconds;
    };
    engine.SetRunGroupPaused(run, true);
    engine.Update(0.05f);
    const f32 pausedAt = cursor(voice);
    const f32 otherAt = cursor(otherVoice);
    for (int i = 0; i < 4; ++i)
    {
        engine.Update(0.1f);
    }
    CHECK(cursor(voice) == doctest::Approx(pausedAt).epsilon(0.01));
    CHECK(cursor(otherVoice) > otherAt + 0.3f); // another run plays on
    engine.SetRunGroupPaused(run, false);

    // A rebuild that keeps the bus keeps the voice on it; one that drops it hands the voice back
    // to its fixed bus, alive, and frees the run's and scene's children under it.
    engine.ApplyBusLayout(layout);
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.busName.AsView() == StringView(u8"drums"));
    engine.ApplyBusLayout(AudioBusLayout{});
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.busName.IsEmpty());
    CHECK(engine.IsValidHandle(voice));
    CHECK(engine.IsValidHandle(otherVoice));

    // The run's stop still reaches it (now on its fixed bus); the other run is untouched.
    engine.StopRunGroup(run, 0.05f);
    engine.Update(0.2f);
    CHECK_FALSE(engine.IsValidHandle(voice));
    CHECK(engine.IsPlaying(otherVoice));

    // And a run destroyed while it has children under a live custom bus frees them cleanly.
    engine.ApplyBusLayout(layout);
    const VoiceHandle again = engine.Play(clip, otherParams);
    REQUIRE(again.IsValid());
    engine.DestroyRunGroup(other);
    CHECK_FALSE(engine.IsValidHandle(again));
    CHECK_FALSE(engine.IsValidHandle(otherVoice));
}

TEST_CASE("audio.cue: weighted resolution - no-repeat, sequential, jitter, degenerate")
{
    RefPtr<AudioClip> a = MakeToneClip(0.1f);
    RefPtr<AudioClip> b = MakeToneClip(0.1f);
    RefPtr<AudioClip> c = MakeToneClip(0.1f);

    SoundCue cue;
    cue.variants.PushBack(SoundCueVariant{a, 1.0f});
    cue.variants.PushBack(SoundCueVariant{RefPtr<AudioClip>{}, 5.0f}); // empty: skipped
    cue.variants.PushBack(SoundCueVariant{b, 0.0f});                   // zero weight: skipped
    cue.variants.PushBack(SoundCueVariant{c, 3.0f});
    cue.pitchMin = 0.9f;
    cue.pitchMax = 1.1f;

    Random rng(42);
    u32 cursor = 0;

    // RandomNoRepeat: only slots 0 and 3 are eligible; consecutive picks always differ
    // (with two choices, no-repeat must alternate), jitter stays in range.
    i32 last = -1;
    for (int i = 0; i < 50; ++i)
    {
        const SoundCuePick pick = ResolveSoundCue(cue, rng, last, cursor);
        REQUIRE((pick.variantIndex == 0 || pick.variantIndex == 3));
        if (last >= 0)
        {
            CHECK(pick.variantIndex != last);
        }
        CHECK(pick.pitch >= 0.9f);
        CHECK(pick.pitch <= 1.1f);
        CHECK(pick.volume == doctest::Approx(1.0f));
        last = pick.variantIndex;
    }

    // Random (repeats allowed): weights bias toward slot 3 (3:1).
    cue.mode = SoundCueMode::Random;
    int hits0 = 0, hits3 = 0;
    for (int i = 0; i < 400; ++i)
    {
        const SoundCuePick pick = ResolveSoundCue(cue, rng, -1, cursor);
        if (pick.variantIndex == 0)
        {
            ++hits0;
        }
        if (pick.variantIndex == 3)
        {
            ++hits3;
        }
    }
    CHECK(hits0 + hits3 == 400);
    CHECK(hits3 > hits0 * 2); // ~3x expected; 2x is a generous statistical floor

    // Sequential: round-robin over the eligible set in slot order.
    cue.mode = SoundCueMode::Sequential;
    cursor = 0;
    CHECK(ResolveSoundCue(cue, rng, -1, cursor).variantIndex == 0);
    CHECK(ResolveSoundCue(cue, rng, -1, cursor).variantIndex == 3);
    CHECK(ResolveSoundCue(cue, rng, -1, cursor).variantIndex == 0);

    // No playable variant gives -1.
    SoundCue empty;
    empty.variants.PushBack(SoundCueVariant{RefPtr<AudioClip>{}, 1.0f});
    CHECK(ResolveSoundCue(empty, rng, -1, cursor).variantIndex == -1);
}

TEST_CASE("audio.reverb: freeverb - dry passthrough at wet 0, a tail past the impulse, "
          "and damping shortens it")
{
    FreeverbState reverb;
    reverb.Initialize(44100);
    REQUIRE(reverb.IsInitialized());

    // wet 0: byte-exact passthrough.
    AudioReverbParams params;
    params.wet = 0.0f;
    reverb.SetParams(params);
    f32 impulse[512 * 2] = {};
    impulse[0] = 1.0f;
    impulse[1] = 1.0f;
    f32 output[512 * 2] = {};
    reverb.ProcessStereo(impulse, output, 512);
    CHECK(output[0] == doctest::Approx(1.0f));
    f32 tail = 0.0f;
    for (usize i = 2; i < 512 * 2; ++i)
    {
        tail += output[i] * output[i];
    }
    CHECK(tail == doctest::Approx(0.0f));

    // wet > 0: energy exists well past the impulse (the reverb tail), for seconds.
    FreeverbState wetReverb;
    wetReverb.Initialize(44100);
    params.wet = 0.8f;
    params.roomSize = 0.8f;
    params.damping = 0.1f;
    wetReverb.SetParams(params);
    f32 silent[512 * 2] = {};
    wetReverb.ProcessStereo(impulse, output, 512);
    f32 longTail = 0.0f;
    for (int block = 0; block < 40; ++block) // ~0.46 s after the impulse
    {
        wetReverb.ProcessStereo(silent, output, 512);
        if (block > 20)
        {
            for (usize i = 0; i < 512 * 2; ++i)
            {
                longTail += output[i] * output[i];
            }
        }
    }
    CHECK(longTail > 1.0e-6f);

    // Heavier damping and a smaller room: the same late window carries less energy.
    FreeverbState dampedReverb;
    dampedReverb.Initialize(44100);
    params.roomSize = 0.2f;
    params.damping = 0.9f;
    dampedReverb.SetParams(params);
    dampedReverb.ProcessStereo(impulse, output, 512);
    f32 dampedTail = 0.0f;
    for (int block = 0; block < 40; ++block)
    {
        dampedReverb.ProcessStereo(silent, output, 512);
        if (block > 20)
        {
            for (usize i = 0; i < 512 * 2; ++i)
            {
                dampedTail += output[i] * output[i];
            }
        }
    }
    CHECK(dampedTail < longTail * 0.5f);
}

TEST_CASE("audio.reverb: wet-only send mode - dry pinned to 0 passes NO dry signal but "
          "still rings a tail")
{
    FreeverbState send;
    send.Initialize(44100);
    AudioReverbParams params;
    params.wet = 1.0f;
    params.dry = 0.0f;
    params.roomSize = 0.8f;
    params.damping = 0.1f;
    send.SetParams(params);
    CHECK(send.Dry() == doctest::Approx(0.0f));

    f32 impulse[512 * 2] = {};
    impulse[0] = 1.0f;
    impulse[1] = 1.0f;
    f32 output[512 * 2] = {};
    send.ProcessStereo(impulse, output, 512);
    CHECK(output[0] == doctest::Approx(0.0f)); // no dry passthrough
    CHECK(output[1] == doctest::Approx(0.0f));

    f32 silent[512 * 2] = {};
    f32 tail = 0.0f;
    for (int block = 0; block < 20; ++block)
    {
        send.ProcessStereo(silent, output, 512);
        for (usize i = 0; i < 512 * 2; ++i)
        {
            tail += output[i] * output[i];
        }
    }
    CHECK(tail > 1.0e-6f); // the send tail rings

    // Default dry (< 0) keeps tracking 1 - wet (the classic insert mix).
    AudioReverbParams insert;
    insert.wet = 0.25f;
    send.SetParams(insert);
    CHECK(send.Dry() == doctest::Approx(0.75f));
}

TEST_CASE("audio.engine: per-voice reverb sends - splitter splices per voice, live "
          "scaling works, steal hands the splitter to the dying list")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings(/*voiceCount=*/2, /*streamVoiceCount=*/0));
    const u64 sceneGroup = engine.CreateSceneGroup();
    REQUIRE(sceneGroup != 0u);

    RefPtr<AudioClip> clip = MakeToneClip(1.0f);
    AudioPlayParams wet;
    wet.loop = true;
    wet.sceneGroup = sceneGroup;
    wet.reverbSend = 0.5f;
    wet.spatial = true;
    wet.distanceLowpassHz = 4000.0f; // send and low-pass coexist in one chain
    const VoiceHandle sending = engine.Play(clip, wet);
    REQUIRE(sending.IsValid());
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(sending, status));
    CHECK(status.reverbSend == doctest::Approx(0.5f));

    AudioPlayParams dry;
    dry.loop = true;
    dry.sceneGroup = sceneGroup;
    dry.allowDedupe = false;
    RefPtr<AudioClip> other = MakeToneClip(1.0f, 4000, 1);
    const VoiceHandle drier = engine.Play(other, dry);
    REQUIRE(drier.IsValid());
    REQUIRE(engine.GetVoiceStatus(drier, status));
    CHECK(status.reverbSend == doctest::Approx(0.0f)); // no splitter, no send

    // The graph mixes cleanly with the send spliced in.
    for (int i = 0; i < 10; ++i)
    {
        engine.Update(1.0f / 60.0f);
    }
    CHECK(engine.IsPlaying(sending));

    // Live scaling lands (and clamps); dry voices ignore it.
    engine.SetVoiceReverbSend(sending, 2.0f);
    REQUIRE(engine.GetVoiceStatus(sending, status));
    CHECK(status.reverbSend == doctest::Approx(1.0f));
    engine.SetVoiceReverbSend(drier, 0.7f);
    REQUIRE(engine.GetVoiceStatus(drier, status));
    CHECK(status.reverbSend == doctest::Approx(0.0f));

    // Zone params retune the send reverb without touching the voice's send level.
    AudioReverbParams zone;
    zone.roomSize = 0.9f;
    zone.damping = 0.2f;
    zone.wet = 0.6f;
    engine.SetSceneReverb(sceneGroup, zone);
    REQUIRE(engine.GetVoiceStatus(sending, status));
    CHECK(status.reverbSend == doctest::Approx(1.0f));

    // Steal the send voice (pool of 2, both taken, higher priority incoming): its
    // splitter and sound hand over to the dying list and reap cleanly.
    AudioPlayParams high;
    high.loop = true;
    high.priority = 200;
    high.allowDedupe = false;
    RefPtr<AudioClip> third = MakeToneClip(1.0f, 16000, 1);
    const VoiceHandle stealer = engine.Play(third, high);
    REQUIRE(stealer.IsValid());
    CHECK(engine.DyingVoiceCount() == 1u);
    for (int i = 0; i < 10; ++i)
    {
        engine.Update(0.05f);
    }
    CHECK(engine.DyingVoiceCount() == 0u);

    // Scene teardown destroys the send reverb with the group.
    engine.DestroySceneGroup(sceneGroup);
    engine.Update(1.0f / 60.0f);

    // Sends outside a scene group are inert (no send reverb to feed).
    AudioPlayParams global;
    global.loop = true;
    global.reverbSend = 0.8f;
    global.allowDedupe = false;
    const VoiceHandle globalVoice = engine.Play(clip, global);
    REQUIRE(globalVoice.IsValid());
    REQUIRE(engine.GetVoiceStatus(globalVoice, status));
    CHECK(status.reverbSend == doctest::Approx(0.0f));
}

TEST_CASE("audio.engine: a Reverb bus effect splices and the headless mixer survives it")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioBusLayout layout;
    AudioBusEffectDesc reverb;
    reverb.kind = AudioBusEffectKind::Reverb;
    reverb.roomSize = 0.7f;
    reverb.damping = 0.3f;
    reverb.wetLevel = 0.5f;
    layout.buses[static_cast<usize>(AudioBus::Effects)].effects.PushBack(reverb);
    engine.ApplyBusLayout(layout);
    CHECK(engine.BusEffectCount(AudioBus::Effects) == 1u);

    RefPtr<AudioClip> clip = MakeToneClip(0.3f);
    AudioPlayParams params;
    params.loop = true;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    for (int i = 0; i < 30; ++i)
    {
        engine.Update(1.0f / 60.0f);
    } // pumps through the tail
    CHECK(engine.IsPlaying(voice));
    engine.ApplyBusLayout(AudioBusLayout{}); // teardown mid-play stays clean
    engine.Update(1.0f / 60.0f);
    CHECK(engine.IsPlaying(voice));
}

TEST_CASE("audio.engine: among 2D voices of one priority, the oldest is taken, not slot 0")
{
    // 2D voices are all at distance 0 from the listener, so every tie went to the first slot:
    // with the pool full, each new sound took the one just started there.
    AudioEngine engine(DefaultAllocator(), HeadlessSettings(/*voiceCount=*/2, /*streamVoiceCount=*/0));
    RefPtr<AudioClip> clip = MakeToneClip(2.0f);
    AudioPlayParams flat;
    flat.loop = true;
    flat.priority = 50;
    const VoiceHandle first = engine.Play(clip, flat);
    const VoiceHandle second = engine.Play(clip, flat);
    REQUIRE(first.IsValid());
    REQUIRE(second.IsValid());
    const VoiceHandle third = engine.Play(clip, flat); // takes the oldest: first
    REQUIRE(third.IsValid());
    CHECK_FALSE(engine.IsValidHandle(first));
    CHECK(engine.IsValidHandle(second));
    const VoiceHandle fourth = engine.Play(clip, flat); // the oldest now is second, not third
    REQUIRE(fourth.IsValid());
    CHECK_FALSE(engine.IsValidHandle(second));
    CHECK(engine.IsValidHandle(third));
    CHECK_FALSE(engine.HasFreeVoice());
    engine.Stop(third);
    for (int i = 0; i < 10; ++i)
    {
        engine.Update(0.05f);
    }
    CHECK(engine.HasFreeVoice());
}

TEST_CASE("audio: reverb parameters set between blocks take effect on the next block")
{
    // The parameters were plain floats the game thread wrote while the audio thread read them (a
    // data race; only a thread sanitizer shows it). They are atomics read once per block: a block
    // processed after SetParams uses the new values.
    FreeverbState reverb;
    reverb.Initialize(48000);
    AudioReverbParams dryOnly;
    dryOnly.wet = 0.0f;
    dryOnly.dry = 1.0f;
    reverb.SetParams(dryOnly);
    f32 in[16];
    for (u32 i = 0; i < 16; ++i)
        in[i] = 0.25f * static_cast<f32>(i % 4) - 0.3f;
    f32 out[16] = {};
    reverb.ProcessStereo(in, out, 8);
    for (u32 i = 0; i < 16; ++i)
        CHECK(out[i] == doctest::Approx(in[i]));
    AudioReverbParams wetOnly;
    wetOnly.wet = 1.0f;
    wetOnly.dry = 0.0f;
    reverb.SetParams(wetOnly);
    CHECK(reverb.Wet() == doctest::Approx(1.0f));
    CHECK(reverb.Dry() == doctest::Approx(0.0f));
    reverb.ProcessStereo(in, out, 8);
    bool changed = false;
    for (u32 i = 0; i < 16; ++i)
        changed = changed || Abs(out[i] - in[i]) > 1.0e-3f;
    CHECK(changed); // no dry path: what comes out is the tail
}

TEST_CASE("audio.engine: a voice starts part way into its clip, and a seek moves its cursor")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    RefPtr<AudioClip> clip = MakeToneClip(2.0f);
    AudioPlayParams params;
    params.allowDedupe = false;
    params.startSeconds = 1.0f;
    const VoiceHandle voice = engine.Play(clip, params);
    REQUIRE(voice.IsValid());
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds == doctest::Approx(1.0f).epsilon(0.02));

    engine.Update(0.1f);
    engine.SeekVoice(voice, 0.25f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds == doctest::Approx(0.25f).epsilon(0.05));
    engine.Update(0.1f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds > 0.3f);
    CHECK(status.cursorSeconds < 0.45f);
}

// ---- the engine over a backend: streams decoded ahead, and a backend that lacks things ----

namespace
{
    // A clip streamed from memory, as a pak serves one.
    [[nodiscard]] RefPtr<AudioClip> MakeStreamClip(f32 seconds, bool keepCompressedInstead = false)
    {
        RefPtr<AudioClip> clip = MakeToneClip(seconds);
        if (keepCompressedInstead)
        {
            clip->keepCompressed = true;
            return clip;
        }
        clip->stream = true;
        clip->streamSource = UniquePtr<IAudioStreamSource>(DefaultAllocator().New<MemoryStreamSource>(clip->encodedData),
                                                           DefaultAllocator());
        clip->encodedData.Clear();
        return clip;
    }

    // An output that plays nothing: every node is a number, a voice ends when told.
    class SilentOutput final : public IAudioOutput
    {
    public:
        [[nodiscard]] bool HasDevice() const noexcept override { return false; }
        [[nodiscard]] u32 SampleRate() const noexcept override { return 48000; }
        [[nodiscard]] u32 Channels() const noexcept override { return 2; }
        [[nodiscard]] u32 ListenerCount() const noexcept override { return 1; }
        void SetMasterVolume(f32) override {}
        void Suspend() override {}
        void Resume() override {}
        void Pull(u64) override {}
        [[nodiscard]] AudioBufferId CreateBuffer(Span<const f32>, u32, u32) override { return AudioBufferId{++buffers}; }
        void DestroyBuffer(AudioBufferId) override {}
        [[nodiscard]] AudioNodeId Endpoint() const noexcept override { return AudioNodeId{1}; }
        [[nodiscard]] AudioNodeId CreateGroup() override { return Next(); }
        [[nodiscard]] AudioNodeId CreateFilter(AudioFilterKind, f32) override { return Next(); }
        void SetFilterCutoff(AudioNodeId, f32) override {}
        [[nodiscard]] AudioNodeId CreateDelay(f32, f32) override { return Next(); }
        [[nodiscard]] AudioNodeId CreateDsp(IAudioDsp&) override
        {
            ++dspStages;
            return Next();
        }
        [[nodiscard]] AudioNodeId CreateSplitter() override
        {
            ++splitters;
            return Next();
        }
        [[nodiscard]] AudioNodeId CreateVoice(const AudioVoiceDesc&) override { return Next(); }
        void DestroyNode(AudioNodeId) override {}
        bool Connect(AudioNodeId, u32, AudioNodeId) override { return true; }
        void SetOutputGain(AudioNodeId, u32, f32) override {}
        void SetVolume(AudioNodeId, f32) override {}
        void Start(AudioNodeId, u64) override {}
        void Stop(AudioNodeId, u64) override {}
        void FadeIn(AudioNodeId, u64) override {}
        [[nodiscard]] bool IsPlaying(AudioNodeId) const override { return true; }
        [[nodiscard]] bool AtEnd(AudioNodeId) const override { return false; }
        void SetPitch(AudioNodeId, f32) override {}
        void SetPan(AudioNodeId, f32) override {}
        void SetLooping(AudioNodeId, bool) override {}
        void SetLoopPoints(AudioNodeId, u64, u64) override {}
        void Seek(AudioNodeId, f32) override {}
        [[nodiscard]] f32 CursorSeconds(AudioNodeId) const override { return 0.0f; }
        void SetSpatialParams(AudioNodeId, const AudioSpatialParams&) override {}
        void SetPosition(AudioNodeId, Float3, Float3) override {}
        void SetListener(u32, Float3, Float3, Float3, Float3) override {}
        void SetListenerEnabled(u32, bool) override {}

        static inline u32 dspStages = 0;
        static inline u32 splitters = 0;

    private:
        [[nodiscard]] AudioNodeId Next() { return AudioNodeId{++m_next}; }
        u32 m_next = 1;
        u32 buffers = 0;
    };

    // A backend with no DSP stages and no splitters: no reverb, no reverb send.
    class PlainBackend final : public IAudioBackend
    {
    public:
        [[nodiscard]] StringView Id() const noexcept override { return u8"plain"; }
        [[nodiscard]] AudioFeatures Features() const override
        {
            AudioFeatures features;
            features.dspStages = false;
            features.splitters = false;
            return features;
        }
        [[nodiscard]] UniquePtr<IAudioOutput> CreateOutput(const AudioOutputSettings&, IAllocator& allocator) override
        {
            return UniquePtr<IAudioOutput>(allocator.New<SilentOutput>(), allocator);
        }
    };
}

TEST_CASE("audio.engine: a streamed clip decodes ahead, ends when it does not loop, and seeks")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioPlayParams params;
    params.bus = AudioBus::Music;
    params.allowDedupe = false;
    const VoiceHandle voice = engine.Play(MakeStreamClip(0.3f), params);
    REQUIRE(voice.IsValid());
    engine.Update(0.1f);
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds > 0.05f);
    CHECK(status.cursorSeconds < 0.2f);

    // A seek is told at once and plays on from there.
    engine.SeekVoice(voice, 0.25f);
    REQUIRE(engine.GetVoiceStatus(voice, status));
    CHECK(status.cursorSeconds == doctest::Approx(0.25f).epsilon(0.02));

    // Past its end it is done, and its voice is free again.
    for (int i = 0; i < 10 && engine.IsValidHandle(voice); ++i)
        engine.Update(0.1f);
    CHECK_FALSE(engine.IsValidHandle(voice));
    CHECK(engine.HasFreeVoice(true));
}

TEST_CASE("audio.engine: a streamed clip sought where its decoder cannot seek ends there")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioPlayParams params;
    params.bus = AudioBus::Music;
    params.allowDedupe = false;
    const f32 seeks[] = {0.3f, 5.0f};
    for (const f32 seconds : seeks)
    {
        CAPTURE(seconds);
        RefPtr<AudioClip> clip = MakeStreamClip(0.3f);
        clip->streamSource = UniquePtr<IAudioStreamSource>(
            DefaultAllocator().New<EndRefusingStreamSource>(Move(clip->streamSource)), DefaultAllocator());
        const VoiceHandle voice = engine.Play(clip, params);
        REQUIRE(voice.IsValid());
        engine.Update(0.1f);
        // A seek the decoder cannot take (some containers refuse one to the clip's very end, or
        // past it) left the voice playing silence for ever.
        engine.SeekVoice(voice, seconds);
        for (int i = 0; i < 10 && engine.IsValidHandle(voice); ++i)
            engine.Update(0.1f);
        CHECK_FALSE(engine.IsValidHandle(voice));
    }
}

TEST_CASE("audio.engine: a looping stream plays on past its end; a clip kept compressed plays and ends")
{
    AudioEngine engine(DefaultAllocator(), HeadlessSettings());
    AudioPlayParams params;
    params.bus = AudioBus::Music;
    params.loop = true;
    params.allowDedupe = false;
    const VoiceHandle looping = engine.Play(MakeStreamClip(0.2f), params);
    REQUIRE(looping.IsValid());
    for (int i = 0; i < 8; ++i)
        engine.Update(0.1f);
    CHECK(engine.IsPlaying(looping));
    VoiceStatus status;
    REQUIRE(engine.GetVoiceStatus(looping, status));
    CHECK(status.cursorSeconds < 0.2f); // wrapped, not past the end

    AudioPlayParams once;
    once.allowDedupe = false;
    const VoiceHandle compressed = engine.Play(MakeStreamClip(0.2f, true), once);
    REQUIRE(compressed.IsValid());
    CHECK(engine.IsPlaying(compressed));
    for (int i = 0; i < 6 && engine.IsValidHandle(compressed); ++i)
        engine.Update(0.1f);
    CHECK_FALSE(engine.IsValidHandle(compressed));
    engine.Stop(looping);
    engine.Update(0.1f);
}

TEST_CASE("audio.backends: the first registered stays active until another is chosen, and leaving hands it on")
{
    AudioBackends& backends = AudioBackends::Get();
    REQUIRE(backends.Active() != nullptr);
    CHECK(backends.Active()->Id() == kMiniaudioBackendId); // the suite's
    backends.Register(UniquePtr<IAudioBackend>(DefaultAllocator().New<PlainBackend>(), DefaultAllocator()));
    CHECK(backends.Active()->Id() == kMiniaudioBackendId); // a second does not take over
    CHECK(backends.Find(u8"plain") != nullptr);
    CHECK_FALSE(backends.SetActive(u8"nothing"));
    REQUIRE(backends.SetActive(u8"plain"));
    CHECK(backends.Active()->Id() == StringView(u8"plain"));
    CHECK(backends.Unregister(u8"plain"));
    CHECK(backends.Active()->Id() == kMiniaudioBackendId); // the one left
    CHECK_FALSE(backends.Unregister(u8"plain"));
}

// What a backend lacks is left out and said once; everything else plays.
TEST_CASE("audio.engine: on a backend with no DSP stages or splitters, the reverb and the send are left out and the voices play")
{
    AudioBackends::Get().Register(UniquePtr<IAudioBackend>(DefaultAllocator().New<PlainBackend>(), DefaultAllocator()));
    REQUIRE(AudioBackends::Get().SetActive(u8"plain"));
    SilentOutput::dspStages = 0;
    SilentOutput::splitters = 0;
    {
        AudioEngine engine(DefaultAllocator(), HeadlessSettings());
        AudioBusLayout layout;
        AudioBusEffectDesc reverb;
        reverb.kind = AudioBusEffectKind::Reverb;
        AudioBusEffectDesc lowpass;
        lowpass.kind = AudioBusEffectKind::Lowpass;
        lowpass.frequencyHz = 2000.0f;
        layout.buses[static_cast<usize>(AudioBus::Effects)].effects.PushBack(reverb);
        layout.buses[static_cast<usize>(AudioBus::Effects)].effects.PushBack(lowpass);
        engine.ApplyBusLayout(layout);
        CHECK(engine.BusEffectCount(AudioBus::Effects) == 1u); // the low-pass, not the reverb

        const u64 scene = engine.CreateSceneGroup();
        AudioReverbParams room;
        room.wet = 0.5f;
        engine.SetSceneReverb(scene, room);
        AudioPlayParams params;
        params.sceneGroup = scene;
        params.reverbSend = 0.5f;
        const VoiceHandle voice = engine.Play(MakeToneClip(0.5f), params);
        REQUIRE(voice.IsValid());
        VoiceStatus status;
        REQUIRE(engine.GetVoiceStatus(voice, status));
        CHECK(status.reverbSend == 0.0f); // played dry
        engine.Update(0.1f);
        CHECK(engine.IsPlaying(voice));
        engine.DestroySceneGroup(scene);
    }
    CHECK(SilentOutput::dspStages == 0u);
    CHECK(SilentOutput::splitters == 0u);
    CHECK(AudioBackends::Get().Unregister(u8"plain")); // miniaudio is active again
}
