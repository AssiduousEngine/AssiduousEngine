// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Codec - the codec over the private decoder (MiniaudioDecoders.h).

module;
#include "Core/Prelude.h"
#include "MiniaudioDecoders.h"

module foundation.audio.codec;

import foundation.core;

using namespace foundation::core;

namespace foundation::audio
{
    namespace
    {
        namespace detail = codec_detail;

        // One open decoder over caller-held bytes, closed when it goes.
        class Decoder
        {
        public:
            Decoder(Span<const byte> bytes, detail::SampleFormat format, u32 channels)
            {
                m_open = !bytes.IsEmpty() && detail::Open(m_storage, bytes.Data(), bytes.Size(), format, channels, m_info);
            }
            ~Decoder()
            {
                if (m_open)
                    detail::Close(m_storage);
            }
            Decoder(const Decoder&) = delete;
            Decoder& operator=(const Decoder&) = delete;

            [[nodiscard]] bool IsOpen() const noexcept { return m_open; }
            [[nodiscard]] const detail::DecoderInfo& Info() const noexcept { return m_info; }
            [[nodiscard]] u64 Read(void* out, u64 frames) { return detail::Read(m_storage, out, frames); }

        private:
            alignas(16) byte m_storage[detail::kDecoderStorageBytes];
            detail::DecoderInfo m_info;
            bool m_open = false;
        };

        [[nodiscard]] f32 Seconds(u64 frames, u32 sampleRate)
        {
            return sampleRate > 0 ? static_cast<f32>(static_cast<f64>(frames) / sampleRate) : 0.0f;
        }

        // Reads every frame into `out` in chunks of `T`.
        template <typename T>
        [[nodiscard]] bool DecodeAll(Span<const byte> encoded, detail::SampleFormat format, u32 targetChannels,
                                     Array<T>& out, AudioClipMetadata& metadata)
        {
            metadata = AudioClipMetadata{};
            out.Clear();
            Decoder decoder(encoded, format, targetChannels);
            if (!decoder.IsOpen())
                return false;
            const u32 channels = decoder.Info().channels;
            metadata.channels = channels;
            metadata.sampleRate = decoder.Info().sampleRate;
            if (decoder.Info().frameCount > 0)
                out.Reserve(static_cast<usize>(decoder.Info().frameCount * channels));
            T chunk[4096];
            const u64 chunkFrames = 4096 / channels;
            for (;;)
            {
                const u64 read = decoder.Read(chunk, chunkFrames);
                for (u64 i = 0; i < read * channels; ++i)
                    out.PushBack(chunk[i]);
                metadata.frameCount += read;
                if (read < chunkFrames)
                    break;
            }
            metadata.durationSeconds = Seconds(metadata.frameCount, metadata.sampleRate);
            return metadata.frameCount > 0;
        }
    }

    bool ProbeAudioClipMetadata(Span<const byte> encodedBytes, AudioClipMetadata& outMetadata)
    {
        outMetadata = AudioClipMetadata{};
        Decoder decoder(encodedBytes, detail::SampleFormat::S16, 0);
        if (!decoder.IsOpen())
            return false;
        outMetadata.channels = decoder.Info().channels;
        outMetadata.sampleRate = decoder.Info().sampleRate;
        outMetadata.frameCount = decoder.Info().frameCount;
        outMetadata.durationSeconds = Seconds(outMetadata.frameCount, outMetadata.sampleRate);
        return true;
    }

    bool DecodeAudioClipToPcm16(Span<const byte> encodedBytes, u32 targetChannels, Array<i16>& outInterleavedSamples,
                                AudioClipMetadata& outMetadata)
    {
        return DecodeAll(encodedBytes, detail::SampleFormat::S16, targetChannels, outInterleavedSamples, outMetadata);
    }

    bool DecodeAudioClipToF32(Span<const byte> encodedBytes, u32 targetChannels, Array<f32>& outInterleavedSamples,
                              AudioClipMetadata& outMetadata)
    {
        return DecodeAll(encodedBytes, detail::SampleFormat::F32, targetChannels, outInterleavedSamples, outMetadata);
    }

    bool EncodeWavFromPcm16(Span<const i16> interleavedSamples, u32 channels, u32 sampleRate, Array<byte>& outWavBytes)
    {
        if (channels == 0 || sampleRate == 0 || interleavedSamples.Size() % channels != 0)
        {
            return false;
        }
        // A canonical 44-byte PCM16 RIFF header and the sample payload (no encoder state
        // needed: WAV is the one container we write, and it is trivial).
        const u32 dataBytes = static_cast<u32>(interleavedSamples.Size() * sizeof(i16));
        const u32 byteRate = sampleRate * channels * static_cast<u32>(sizeof(i16));
        const u16 blockAlign = static_cast<u16>(channels * sizeof(i16));

        outWavBytes.Clear();
        outWavBytes.Reserve(44 + dataBytes);
        auto pushBytes = [&](const void* source, usize size)
        {
            const byte* p = static_cast<const byte*>(source);
            for (usize i = 0; i < size; ++i)
            {
                outWavBytes.PushBack(p[i]);
            }
        };
        auto pushU32 = [&](u32 value) { pushBytes(&value, 4); };
        auto pushU16 = [&](u16 value) { pushBytes(&value, 2); };

        pushBytes("RIFF", 4);
        pushU32(36 + dataBytes);
        pushBytes("WAVE", 4);
        pushBytes("fmt ", 4);
        pushU32(16);
        pushU16(1); // PCM
        pushU16(static_cast<u16>(channels));
        pushU32(sampleRate);
        pushU32(byteRate);
        pushU16(blockAlign);
        pushU16(16); // bits per sample
        pushBytes("data", 4);
        pushU32(dataBytes);
        pushBytes(interleavedSamples.Data(), dataBytes);
        return true;
    }

    bool BuildWaveformPeaks(Span<const byte> encoded, u32 buckets, Array<f32>& outPeaks)
    {
        outPeaks.Clear();
        if (encoded.IsEmpty() || buckets == 0)
        {
            return false;
        }
        Decoder decoder(encoded, detail::SampleFormat::F32, 0);
        if (!decoder.IsOpen())
        {
            return false;
        }
        const u32 channels = decoder.Info().channels;
        // Total length drives the frame-to-bucket map; fall back to collecting per-frame peaks
        // when the container cannot report it (some mp3s).
        const u64 totalFrames = decoder.Info().frameCount;

        outPeaks.Resize(buckets);
        for (u32 i = 0; i < buckets; ++i)
        {
            outPeaks[i] = 0.0f;
        }

        f32 chunk[4096];
        const u64 chunkFrames = 4096 / channels;
        u64 frameCursor = 0;
        Array<f32> unknownLengthPeaks; // per-frame peaks when length is unknown
        for (;;)
        {
            const u64 read = decoder.Read(chunk, chunkFrames);
            for (u64 frame = 0; frame < read; ++frame)
            {
                f32 peak = 0.0f;
                for (u32 c = 0; c < channels; ++c)
                {
                    const f32 magnitude = Abs(chunk[frame * channels + c]);
                    if (magnitude > peak)
                    {
                        peak = magnitude;
                    }
                }
                if (totalFrames > 0)
                {
                    const u64 bucket = Min<u64>((frameCursor + frame) * buckets / totalFrames, buckets - 1);
                    if (peak > outPeaks[static_cast<usize>(bucket)])
                    {
                        outPeaks[static_cast<usize>(bucket)] = peak;
                    }
                }
                else
                {
                    unknownLengthPeaks.PushBack(peak);
                }
            }
            frameCursor += read;
            if (read < chunkFrames)
            {
                break;
            }
        }
        if (frameCursor == 0)
        {
            outPeaks.Clear();
            return false;
        }

        if (totalFrames == 0)
        {
            // Unknown length: rebucket the collected per-frame peaks now that the total is known.
            const u64 total = unknownLengthPeaks.Size();
            for (u64 i = 0; i < total; ++i)
            {
                const u64 bucket = Min<u64>(i * buckets / total, buckets - 1);
                if (unknownLengthPeaks[static_cast<usize>(i)] > outPeaks[static_cast<usize>(bucket)])
                {
                    outPeaks[static_cast<usize>(bucket)] = unknownLengthPeaks[static_cast<usize>(i)];
                }
            }
        }
        for (u32 i = 0; i < buckets; ++i)
        {
            outPeaks[i] = Min(outPeaks[i], 1.0f);
        }
        return true;
    }
}
