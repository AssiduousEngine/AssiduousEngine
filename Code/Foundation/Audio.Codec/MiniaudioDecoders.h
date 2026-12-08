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
    // A byte source the decoder pulls from: read up to `bytes` (returns how many) and seek
    // (`origin` 0 from the start, 1 from the cursor, 2 from the end; false on failure).
    struct ByteSource
    {
        void* user = nullptr;
        std::size_t (*read)(void* user, void* out, std::size_t bytes) = nullptr;
        bool (*seek)(void* user, std::int64_t offset, int origin) = nullptr;
    };

    // Opens a decoder over `source` (kept alive by the caller until Close), as Open does.
    bool OpenSource(void* storage, const ByteSource& source, SampleFormat format, std::uint32_t channels,
                    DecoderInfo& info);
    // Reads up to `frames` frames into `out`; returns how many it read (fewer at the end).
    std::uint64_t Read(void* storage, void* out, std::uint64_t frames);
    // Moves to frame `frame`; false when the container cannot.
    bool SeekToFrame(void* storage, std::uint64_t frame);
    void Close(void* storage);
}
