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
}
