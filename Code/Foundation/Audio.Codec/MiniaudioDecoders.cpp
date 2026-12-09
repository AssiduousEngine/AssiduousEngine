// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Codec - miniaudio's decoders and stb_vorbis, compiled once. Every miniaudio
// function here is static (MA_API static), so this copy is private to the codec and cannot clash
// with the device and mixer of a backend's own miniaudio in the same binary. Decoding only: no
// device, engine, resource manager, node graph or encoder. stb_vorbis keeps its own (external)
// names: this is its one implementation in a binary.

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wshift-op-parentheses"
#pragma clang diagnostic ignored "-Wtautological-compare"
#endif

#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c" // header-only pass: enables miniaudio's built-in vorbis decoder

#define MA_API static
// The miniaudio globals MA_API does not reach: renamed so they are this copy's own.
#define ma_atomic_global_lock ma_codec_atomic_global_lock
#define ma_android_sdk_version ma_codec_android_sdk_version
#define MA_NO_DEVICE_IO
#define MA_NO_ENGINE
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_GENERATION
#define MA_NO_ENCODING
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#undef STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c" // implementation pass

#include "MiniaudioDecoders.h"

namespace foundation::audio::codec_detail
{
    static_assert(sizeof(ma_decoder) <= kDecoderStorageBytes, "raise kDecoderStorageBytes");
    static_assert(alignof(ma_decoder) <= 16, "the storage is aligned to 16");

    bool Open(void* storage, const void* bytes, std::size_t size, SampleFormat format, std::uint32_t channels,
              DecoderInfo& info)
    {
        info = DecoderInfo{};
        ma_decoder* decoder = static_cast<ma_decoder*>(storage);
        const ma_decoder_config config =
            ma_decoder_config_init(format == SampleFormat::F32 ? ma_format_f32 : ma_format_s16, channels, 0);
        if (ma_decoder_init_memory(bytes, size, &config, decoder) != MA_SUCCESS)
            return false;
        info.channels = decoder->outputChannels;
        info.sampleRate = decoder->outputSampleRate;
        ma_uint64 frames = 0;
        if (ma_decoder_get_length_in_pcm_frames(decoder, &frames) == MA_SUCCESS)
            info.frameCount = frames;
        if (info.channels == 0 || info.sampleRate == 0)
        {
            ma_decoder_uninit(decoder);
            return false;
        }
        return true;
    }

    namespace
    {
        // The decoder's user data is the ByteSource, which outlives it (the caller keeps it).
        ma_result SourceRead(ma_decoder* decoder, void* out, size_t bytes, size_t* read)
        {
            const ByteSource& source = *static_cast<const ByteSource*>(decoder->pUserData);
            const std::size_t got = source.read(source.user, out, bytes);
            if (read != nullptr)
                *read = got;
            return got == 0 && bytes > 0 ? MA_AT_END : MA_SUCCESS;
        }

        ma_result SourceSeek(ma_decoder* decoder, ma_int64 offset, ma_seek_origin origin)
        {
            const ByteSource& source = *static_cast<const ByteSource*>(decoder->pUserData);
            const int mapped = origin == ma_seek_origin_start ? 0 : origin == ma_seek_origin_current ? 1 : 2;
            return source.seek(source.user, offset, mapped) ? MA_SUCCESS : MA_ERROR;
        }
    }

    bool OpenSource(void* storage, const ByteSource& source, SampleFormat format, std::uint32_t channels,
                    DecoderInfo& info)
    {
        info = DecoderInfo{};
        ma_decoder* decoder = static_cast<ma_decoder*>(storage);
        const ma_decoder_config config =
            ma_decoder_config_init(format == SampleFormat::F32 ? ma_format_f32 : ma_format_s16, channels, 0);
        if (ma_decoder_init(&SourceRead, &SourceSeek, const_cast<ByteSource*>(&source), &config, decoder) != MA_SUCCESS)
            return false;
        info.channels = decoder->outputChannels;
        info.sampleRate = decoder->outputSampleRate;
        ma_uint64 frames = 0;
        if (ma_decoder_get_length_in_pcm_frames(decoder, &frames) == MA_SUCCESS)
            info.frameCount = frames;
        if (info.channels == 0 || info.sampleRate == 0)
        {
            ma_decoder_uninit(decoder);
            return false;
        }
        return true;
    }

    bool SeekToFrame(void* storage, std::uint64_t frame)
    {
        return ma_decoder_seek_to_pcm_frame(static_cast<ma_decoder*>(storage), frame) == MA_SUCCESS;
    }

    std::uint64_t Read(void* storage, void* out, std::uint64_t frames)
    {
        ma_uint64 read = 0;
        (void)ma_decoder_read_pcm_frames(static_cast<ma_decoder*>(storage), out, frames, &read);
        return read;
    }

    void Close(void* storage)
    {
        ma_decoder_uninit(static_cast<ma_decoder*>(storage));
    }
}
