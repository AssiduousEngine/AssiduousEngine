// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Codec - `foundation.audio.codec`.
//
// Audio containers with no device: probe, decode to PCM, write WAV and reduce to waveform peaks,
// over the containers a cooked clip keeps (wav, ogg, mp3, flac). The cook (force-mono, trim,
// normalize), the editor's previews and thumbnails, and the engine's decode of a clip before it
// plays all go through here, so every audio backend is handed the same samples. Pure functions:
// no state, safe from any thread. Implemented over miniaudio's decoders, compiled privately in
// MiniaudioDecoders.cpp.

module;
#include "Core/Prelude.h"

export module foundation.audio.codec;

import foundation.core;

using namespace foundation::core;

export namespace foundation::audio
{
    // Probed shape of an encoded audio payload.
    struct AudioClipMetadata
    {
        u32 channels = 0;
        u32 sampleRate = 0;
        u64 frameCount = 0;
        f32 durationSeconds = 0.0f;
    };

    /// Probes channels/rate/length of an encoded container (wav/ogg/mp3/flac).
    /// False when the bytes are not decodable audio.
    [[nodiscard]] bool ProbeAudioClipMetadata(Span<const byte> encodedBytes, AudioClipMetadata& outMetadata);

    /// Decodes an encoded container to interleaved 16-bit PCM. `targetChannels` 0 keeps
    /// the source channel count; 1 downmixes to mono (the force-mono import path).
    [[nodiscard]] bool DecodeAudioClipToPcm16(Span<const byte> encodedBytes, u32 targetChannels,
                                              Array<i16>& outInterleavedSamples, AudioClipMetadata& outMetadata);

    /// Decodes an encoded container to interleaved 32-bit float PCM, as a clip is decoded before
    /// it plays. `targetChannels` 0 keeps the source channel count; 1 downmixes to mono (a spatial
    /// voice's copy).
    [[nodiscard]] bool DecodeAudioClipToF32(Span<const byte> encodedBytes, u32 targetChannels,
                                            Array<f32>& outInterleavedSamples, AudioClipMetadata& outMetadata);

    /// Encodes interleaved 16-bit PCM as a WAV container. The import transforms (trim,
    /// normalize, force-mono) write their result back through it, losslessly.
    [[nodiscard]] bool EncodeWavFromPcm16(Span<const i16> interleavedSamples, u32 channels, u32 sampleRate,
                                          Array<byte>& outWavBytes);

    /// Decodes `encoded` container bytes and reduces them to `buckets` per-bucket peak magnitudes
    /// in [0, 1] (max |sample| across channels), for the editor's waveform thumbnail.
    /// False on decode failure, empty input, or zero buckets.
    [[nodiscard]] bool BuildWaveformPeaks(Span<const byte> encoded, u32 buckets, Array<f32>& outPeaks);

    /// Room for one decoder's state inside an AudioStreamDecoder (checked where it is used).
    inline constexpr usize kAudioDecoderStateBytes = 16384;

    /// Decodes a container a piece at a time as interleaved float PCM in its own channel count,
    /// from bytes held in memory or from a stream: a streamed clip, or one kept compressed. One
    /// thread uses it at a time; it allocates nothing of its own once open.
    class AudioStreamDecoder
    {
    public:
        AudioStreamDecoder() noexcept = default;
        ~AudioStreamDecoder();
        AudioStreamDecoder(const AudioStreamDecoder&) = delete;
        AudioStreamDecoder& operator=(const AudioStreamDecoder&) = delete;

        /// Over `bytes`, which outlive the decoder. False when they are not decodable audio.
        [[nodiscard]] bool OpenMemory(Span<const byte> bytes);
        /// Over `stream`, which the decoder now holds. False when it is not decodable audio.
        [[nodiscard]] bool OpenStream(UniquePtr<IStream> stream);
        void Close();

        [[nodiscard]] bool IsOpen() const noexcept { return m_open; }
        [[nodiscard]] u32 Channels() const noexcept { return m_channels; }
        [[nodiscard]] u32 SampleRate() const noexcept { return m_sampleRate; }
        /// 0 when the container cannot tell (some mp3s).
        [[nodiscard]] u64 FrameCount() const noexcept { return m_frameCount; }

        /// Reads up to `frames` frames into `out` (frames * Channels() floats); fewer at the end.
        [[nodiscard]] u64 Read(f32* out, u64 frames);
        /// Moves to frame `frame`; false when the container cannot.
        [[nodiscard]] bool SeekToFrame(u64 frame);

    private:
        [[nodiscard]] bool Open();

        alignas(16) byte m_state[kAudioDecoderStateBytes];
        alignas(8) byte m_source[32]; // the byte source the decoder pulls from (the implementation's)
        Span<const byte> m_bytes;
        u64 m_position = 0; // in m_bytes
        UniquePtr<IStream> m_stream;
        u32 m_channels = 0;
        u32 m_sampleRate = 0;
        u64 m_frameCount = 0;
        bool m_open = false;
    };
}
