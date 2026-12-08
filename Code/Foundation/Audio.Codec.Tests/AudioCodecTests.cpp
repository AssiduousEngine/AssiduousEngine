// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.audio.codec - each container a cooked clip keeps (Data/Tests/Audio, from
// make-fixtures.sh: a quarter second of a 440 Hz tone at half amplitude, mono, 22050 Hz) probed,
// decoded to both sample formats, downmixed and reduced to peaks; WAV written and read back;
// what is not audio refused.

#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include <cmath>

import foundation.core;
import foundation.audio.codec;

using namespace foundation::core;
using namespace foundation::audio;

namespace
{
    [[nodiscard]] Array<byte> Fixture(StringView name)
    {
        const String path =
            PathJoin(PathJoin(StringView(reinterpret_cast<const char8_t*>(TEST_SOURCE_DIR)), u8"Data/Tests/Audio").AsView(), name);
        Result<Array<byte>> bytes = ReadFile(path.AsView());
        REQUIRE(bytes.HasValue());
        return Move(bytes.Value());
    }

    [[nodiscard]] Span<const byte> View(const Array<byte>& bytes) { return Span<const byte>(bytes.Data(), bytes.Size()); }

    [[nodiscard]] Array<i16> MakeTone(f32 seconds, u32 sampleRate, u32 channels)
    {
        Array<i16> samples;
        const usize frameCount = static_cast<usize>(seconds * static_cast<f32>(sampleRate));
        for (usize frame = 0; frame < frameCount; ++frame)
        {
            const f32 t = static_cast<f32>(frame) / static_cast<f32>(sampleRate);
            const i16 sample = static_cast<i16>(0.5f * std::sin(2.0f * 3.14159265f * 440.0f * t) * 32000.0f);
            for (u32 channel = 0; channel < channels; ++channel)
                samples.PushBack(sample);
        }
        return samples;
    }
}

TEST_CASE("audio.codec: each container probes, decodes, downmixes and gives peaks")
{
    const char8_t* const names[] = {u8"tone.wav", u8"tone.flac", u8"tone.ogg", u8"tone.mp3"};
    for (const char8_t* name : names)
    {
        CAPTURE(reinterpret_cast<const char*>(name));
        const Array<byte> bytes = Fixture(name);

        AudioClipMetadata probed;
        REQUIRE(ProbeAudioClipMetadata(View(bytes), probed));
        CHECK(probed.channels == 1u);
        CHECK(probed.sampleRate == 22050u);

        Array<f32> floats;
        AudioClipMetadata decoded;
        REQUIRE(DecodeAudioClipToF32(View(bytes), 0, floats, decoded));
        CHECK(decoded.channels == 1u);
        // A quarter second; lossy encoders pad a frame or two at the edges.
        CHECK(decoded.durationSeconds == doctest::Approx(0.25f).epsilon(0.12));
        CHECK(floats.Size() == decoded.frameCount);
        f32 peak = 0.0f;
        for (const f32 sample : floats)
            peak = Max(peak, Abs(sample));
        CHECK(peak == doctest::Approx(0.5f).epsilon(0.1)); // the tone's amplitude, in every container

        Array<i16> shorts;
        AudioClipMetadata decoded16;
        REQUIRE(DecodeAudioClipToPcm16(View(bytes), 0, shorts, decoded16));
        CHECK(decoded16.frameCount == decoded.frameCount);

        // Asked for two channels, a mono file comes out as two equal ones.
        Array<f32> stereo;
        AudioClipMetadata stereoMetadata;
        REQUIRE(DecodeAudioClipToF32(View(bytes), 2, stereo, stereoMetadata));
        CHECK(stereoMetadata.channels == 2u);
        CHECK(stereo.Size() == decoded.frameCount * 2);

        Array<f32> peaks;
        REQUIRE(BuildWaveformPeaks(View(bytes), 8, peaks));
        REQUIRE(peaks.Size() == 8u);
        CHECK(peaks[3] > 0.4f);
    }
}

TEST_CASE("audio.codec: WAV written from PCM reads back sample for sample, and mono halves it")
{
    const Array<i16> samples = MakeTone(0.25f, 8000, 2);
    Array<byte> wav;
    REQUIRE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), 2, 8000, wav));

    AudioClipMetadata metadata;
    REQUIRE(ProbeAudioClipMetadata(View(wav), metadata));
    CHECK(metadata.channels == 2u);
    CHECK(metadata.sampleRate == 8000u);
    CHECK(metadata.frameCount == samples.Size() / 2);
    CHECK(metadata.durationSeconds == doctest::Approx(0.25f).epsilon(0.01));

    Array<i16> decoded;
    AudioClipMetadata decodedMetadata;
    REQUIRE(DecodeAudioClipToPcm16(View(wav), 0, decoded, decodedMetadata));
    REQUIRE(decoded.Size() == samples.Size());
    CHECK(decoded[100] == samples[100]);
    CHECK(decoded[101] == samples[101]);

    // Force-mono downmix halves the sample count and keeps the frame count.
    Array<i16> mono;
    AudioClipMetadata monoMetadata;
    REQUIRE(DecodeAudioClipToPcm16(View(wav), 1, mono, monoMetadata));
    CHECK(monoMetadata.channels == 1u);
    CHECK(monoMetadata.frameCount == metadata.frameCount);
    CHECK(mono.Size() == metadata.frameCount);

    // Bad shapes are refused.
    Array<byte> none;
    CHECK_FALSE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), 0, 8000, none));
    CHECK_FALSE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), 3), 2, 8000, none));
}

TEST_CASE("audio.codec: peaks bucket the decoded signal; silence reads near zero")
{
    // Tone for the first half, silence for the second: front buckets sit near the tone
    // amplitude (~0.49 after 16-bit quantization), back buckets near zero.
    const u32 rate = 8000;
    Array<i16> samples = MakeTone(0.5f, rate, 1);
    const usize toneCount = samples.Size();
    for (usize i = 0; i < toneCount; ++i)
        samples.PushBack(0);
    Array<byte> wav;
    REQUIRE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), 1, rate, wav));

    Array<f32> peaks;
    REQUIRE(BuildWaveformPeaks(View(wav), 16, peaks));
    REQUIRE(peaks.Size() == 16u);
    for (usize i = 0; i < 7; ++i) // tone half (skip the boundary bucket)
    {
        CHECK(peaks[i] > 0.4f);
        CHECK(peaks[i] <= 1.0f);
    }
    for (usize i = 9; i < 16; ++i) // silent half
        CHECK(peaks[i] < 0.01f);
}

TEST_CASE("audio.codec: what is not audio is refused, not misread")
{
    Array<byte> garbage;
    for (int i = 0; i < 64; ++i)
        garbage.PushBack(static_cast<byte>(i * 7));
    AudioClipMetadata metadata;
    CHECK_FALSE(ProbeAudioClipMetadata(View(garbage), metadata));
    Array<f32> floats;
    CHECK_FALSE(DecodeAudioClipToF32(View(garbage), 0, floats, metadata));
    CHECK(floats.IsEmpty());
    Array<f32> peaks;
    CHECK_FALSE(BuildWaveformPeaks(Span<const byte>{}, 16, peaks));
    CHECK_FALSE(BuildWaveformPeaks(View(garbage), 16, peaks));
    const Array<byte> wav = Fixture(u8"tone.wav");
    CHECK_FALSE(BuildWaveformPeaks(View(wav), 0, peaks));
}

// A streamed clip decodes a piece at a time: the pieces are the whole decode, from memory or from
// a stream, and a seek lands on the frame asked for.
TEST_CASE("audio.codec: a stream decoder reads the clip in pieces and seeks to a frame")
{
    const char8_t* const names[] = {u8"tone.wav", u8"tone.flac", u8"tone.ogg"};
    for (const char8_t* name : names)
    {
        CAPTURE(reinterpret_cast<const char*>(name));
        const Array<byte> bytes = Fixture(name);
        Array<f32> whole;
        AudioClipMetadata metadata;
        REQUIRE(DecodeAudioClipToF32(View(bytes), 0, whole, metadata));

        AudioStreamDecoder decoder;
        REQUIRE(decoder.OpenMemory(View(bytes)));
        CHECK(decoder.Channels() == 1u);
        CHECK(decoder.SampleRate() == 22050u);
        Array<f32> pieces;
        f32 chunk[333];
        for (;;)
        {
            const u64 read = decoder.Read(chunk, 333);
            for (u64 i = 0; i < read; ++i)
                pieces.PushBack(chunk[i]);
            if (read < 333)
                break;
        }
        REQUIRE(pieces.Size() == whole.Size());
        CHECK(pieces[1234] == whole[1234]);
        CHECK(pieces[pieces.Size() - 1] == whole[whole.Size() - 1]);

        REQUIRE(decoder.SeekToFrame(1000));
        f32 after[64];
        REQUIRE(decoder.Read(after, 64) == 64u);
        CHECK(after[0] == doctest::Approx(whole[1000]).epsilon(0.001));
        CHECK(after[63] == doctest::Approx(whole[1063]).epsilon(0.001));

        // From a stream, the same samples.
        MemoryStream* memory = DefaultAllocator().New<MemoryStream>();
        (void)memory->Write(bytes.Data(), bytes.Size());
        (void)memory->Seek(0, SeekOrigin::Begin);
        AudioStreamDecoder streamed;
        REQUIRE(streamed.OpenStream(UniquePtr<IStream>(memory, DefaultAllocator())));
        f32 first[16];
        REQUIRE(streamed.Read(first, 16) == 16u);
        CHECK(first[7] == whole[7]);
    }

    AudioStreamDecoder refused;
    const byte garbage[64] = {};
    CHECK_FALSE(refused.OpenMemory(Span<const byte>(garbage, 64)));
    CHECK_FALSE(refused.IsOpen());
}
