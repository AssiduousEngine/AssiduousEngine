// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Codec - the decoder the codec reads containers through, implemented in
// MiniaudioDecoders.cpp over miniaudio's decoders. Plain types only: the implementation is a plain
// translation unit (vendored code stays out of the module graph), and this header is included in
// the global module fragment of AudioCodecImpl.cpp. Private to the library.

#pragma once

#include <cstddef>
#include <cstdint>

namespace foundation::audio::codec_detail
{
    // Room for one decoder's state, given by the caller (no allocation here). The implementation
    // checks at compile time that miniaudio's decoder fits.
    inline constexpr std::size_t kDecoderStorageBytes = 16384;

    struct DecoderInfo
    {
        std::uint32_t channels = 0;
        std::uint32_t sampleRate = 0;
        std::uint64_t frameCount = 0; // 0 when the container cannot tell (some mp3s)
    };

    enum class SampleFormat : std::uint8_t
    {
        S16,
        F32,
    };

    // Opens a decoder over `size` bytes at `bytes` (kept alive by the caller until Close), in
    // `storage` (kDecoderStorageBytes, aligned to 16). `channels` 0 keeps the source's; 1 downmixes.
    bool Open(void* storage, const void* bytes, std::size_t size, SampleFormat format, std::uint32_t channels,
              DecoderInfo& info);
    // Reads up to `frames` frames into `out`; returns how many it read (fewer at the end).
    std::uint64_t Read(void* storage, void* out, std::uint64_t frames);
    void Close(void* storage);
}
