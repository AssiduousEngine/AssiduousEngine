// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio - :stream partition (internal to the module).
//
// AudioPcmStream: a clip decoded ahead of the voice that plays it, for a streamed clip and one kept
// compressed. A ring of blocks of decoded frames, about a second, with one writer (Fill, run by a
// job on the global job system, or by the engine's update where there is no worker) and one reader
// (the backend's mixing thread, through IAudioPcmSource), without locks. A seek bumps an epoch:
// the writer decodes from the new place and tags its blocks with it, and the reader drops blocks of
// an older one. Looping and loop points are the writer's: it wraps the decoder, so the reader only
// ever sees frames in order, and the stream ends only when it does not loop.

module;
#include "Core/Prelude.h"

#include <atomic>

module foundation.audio:stream;

import foundation.core;
import foundation.audio.codec;
import foundation.audio.backend;
import :clip;

using namespace foundation::core;

namespace foundation::audio
{
    class AudioPcmStream final : public IAudioPcmSource
    {
    public:
        static constexpr u32 kBlockFrames = 2048;

        explicit AudioPcmStream(IAllocator& allocator) : m_samples(allocator), m_blocks(allocator) {}

        /// Over `clip`'s stream source, or its bytes when it keeps them compressed. False when they
        /// do not decode.
        [[nodiscard]] bool Open(AudioClip& clip)
        {
            const bool opened = clip.stream && clip.streamSource
                                    ? m_decoder.OpenStream(clip.streamSource->OpenStream())
                                    : m_decoder.OpenMemory(clip.EncodedBytes());
            if (!opened)
                return false;
            m_channels = m_decoder.Channels();
            m_sampleRate = m_decoder.SampleRate();
            m_length.store(m_decoder.FrameCount(), std::memory_order_relaxed);
            // About a second of blocks, and never fewer than four.
            const u32 count = Max<u32>(4, (m_sampleRate + kBlockFrames - 1) / kBlockFrames + 1);
            m_blocks.Resize(count);
            m_samples.Resize(static_cast<usize>(count) * kBlockFrames * m_channels);
            return true;
        }

        // ---- the engine's side (main thread) ----

        void SetLooping(bool looping) noexcept { m_looping.store(looping, std::memory_order_relaxed); }
        /// The loop's frames (end 0: the clip's end).
        void SetLoopPoints(u64 startFrame, u64 endFrame) noexcept
        {
            m_loopStart.store(startFrame, std::memory_order_relaxed);
            m_loopEnd.store(endFrame, std::memory_order_relaxed);
        }
        /// Plays on from `frame`: what is decoded ahead is dropped, and the next fill starts there.
        void Seek(u64 frame) noexcept
        {
            m_seekFrame.store(frame, std::memory_order_relaxed);
            m_cursor.store(frame, std::memory_order_relaxed); // where it plays from, told at once
            m_epoch.fetch_add(1, std::memory_order_release);
        }
        [[nodiscard]] f32 CursorSeconds() const noexcept
        {
            return m_sampleRate > 0
                       ? static_cast<f32>(static_cast<f64>(m_cursor.load(std::memory_order_relaxed)) / m_sampleRate)
                       : 0.0f;
        }
        /// Whether a fill would decode anything: a block free, or a seek not yet taken.
        [[nodiscard]] bool WantsFill() const noexcept
        {
            if (m_epoch.load(std::memory_order_acquire) != m_fillEpoch)
                return true;
            return !m_decoderDone &&
                   m_write.load(std::memory_order_relaxed) - m_read.load(std::memory_order_acquire) < m_blocks.Size();
        }

        // ---- the job that fills it (one at a time) ----

        /// Decodes into every free block.
        void Fill()
        {
            const u64 epoch = m_epoch.load(std::memory_order_acquire);
            if (epoch != m_fillEpoch)
            {
                m_fillEpoch = epoch;
                m_position = m_seekFrame.load(std::memory_order_relaxed);
                m_decoderDone = false;
                // A seek the decoder cannot take (to the clip's very end, or past it) ends the clip
                // there, or wraps to the loop when it loops. It is told with an empty block marked as
                // the end: without one the reader never learns the clip ended, and the voice plays
                // silence for ever.
                m_seekFailed = !m_decoder.SeekToFrame(m_position) && m_position != 0 &&
                               !(m_looping.load(std::memory_order_relaxed) && Wrap());
            }
            while (!m_decoderDone)
            {
                const u64 write = m_write.load(std::memory_order_relaxed);
                if (write - m_read.load(std::memory_order_acquire) >= m_blocks.Size())
                    return; // full
                if (m_epoch.load(std::memory_order_acquire) != epoch)
                    return; // a seek came in: the next fill takes it
                const usize index = static_cast<usize>(write % m_blocks.Size());
                Block& block = m_blocks[index];
                f32* out = m_samples.Data() + index * kBlockFrames * m_channels;
                block.startFrame = m_position;
                if (m_seekFailed)
                {
                    m_seekFailed = false;
                    block.frames = 0;
                    block.end = true;
                }
                else
                {
                    block.frames = Decode(out, block.end);
                }
                block.epoch = epoch;
                m_decoderDone = block.end;
                m_write.store(write + 1, std::memory_order_release);
            }
        }

        // ---- the backend's side (its mixing thread) ----

        [[nodiscard]] u32 Channels() const noexcept override { return m_channels; }
        [[nodiscard]] u32 SampleRate() const noexcept override { return m_sampleRate; }

        [[nodiscard]] u64 Read(f32* out, u64 frames) override
        {
            u64 done = 0;
            const u64 epoch = m_epoch.load(std::memory_order_acquire);
            while (done < frames)
            {
                const u64 read = m_read.load(std::memory_order_relaxed);
                if (read == m_write.load(std::memory_order_acquire))
                    break; // an underrun (or the end, once the last block is through)
                const Block& block = m_blocks[static_cast<usize>(read % m_blocks.Size())];
                if (block.epoch != epoch)
                {
                    m_offset = 0; // from before a seek: dropped
                    m_read.store(read + 1, std::memory_order_release);
                    continue;
                }
                const u64 take = Min<u64>(block.frames - m_offset, frames - done);
                const f32* from = m_samples.Data() + (static_cast<usize>(read % m_blocks.Size()) * kBlockFrames + m_offset) * m_channels;
                MemCopy(out + done * m_channels, from, static_cast<usize>(take * m_channels * sizeof(f32)));
                done += take;
                m_offset += static_cast<u32>(take);
                m_cursor.store(InLoop(block.startFrame + m_offset), std::memory_order_relaxed);
                if (m_offset >= block.frames)
                {
                    const bool end = block.end;
                    m_offset = 0;
                    m_read.store(read + 1, std::memory_order_release);
                    if (end)
                    {
                        m_endedEpoch.store(epoch, std::memory_order_release);
                        break;
                    }
                }
            }
            return done;
        }

        [[nodiscard]] bool Ended() const noexcept override
        {
            return m_endedEpoch.load(std::memory_order_acquire) == m_epoch.load(std::memory_order_acquire);
        }

    private:
        // A frame counted on from a block's first is past the loop's end when the block wraps:
        // folded back into the loop.
        [[nodiscard]] u64 InLoop(u64 frame) const noexcept
        {
            if (!m_looping.load(std::memory_order_relaxed))
                return frame;
            const u64 loopEnd = m_loopEnd.load(std::memory_order_relaxed);
            const u64 end = loopEnd > 0 ? loopEnd : m_length.load(std::memory_order_relaxed);
            const u64 start = m_loopStart.load(std::memory_order_relaxed);
            if (end <= start || frame < end)
                return frame;
            return start + (frame - start) % (end - start);
        }

        struct Block
        {
            u64 epoch = 0;
            u64 startFrame = 0; // where in the clip it begins (the cursor)
            u32 frames = 0;
            bool end = false;   // the clip's last block (it does not loop)
        };

        // Decodes one block's worth into `out`, wrapping at the loop or the clip's end when it
        // loops. `end` says the clip ended without looping.
        [[nodiscard]] u32 Decode(f32* out, bool& end)
        {
            end = false;
            u32 filled = 0;
            u32 emptyWraps = 0; // a loop that decodes nothing would spin: give up after two
            while (filled < kBlockFrames)
            {
                const bool looping = m_looping.load(std::memory_order_relaxed);
                const u64 loopEnd = looping ? m_loopEnd.load(std::memory_order_relaxed) : 0;
                if (loopEnd > 0 && m_position >= loopEnd)
                {
                    if (!Wrap() || ++emptyWraps > 2)
                    {
                        end = true;
                        break;
                    }
                    continue;
                }
                u64 want = kBlockFrames - filled;
                if (loopEnd > 0)
                    want = Min(want, loopEnd - m_position);
                const u64 got = m_decoder.Read(out + static_cast<usize>(filled) * m_channels, want);
                filled += static_cast<u32>(got);
                m_position += got;
                if (got > 0)
                    emptyWraps = 0;
                if (got < want && (loopEnd == 0 || m_position < loopEnd))
                {
                    // The clip's end, and so its length (some containers cannot tell it before).
                    m_length.store(m_position, std::memory_order_relaxed);
                    if (!looping || !Wrap() || ++emptyWraps > 2)
                    {
                        end = true;
                        break;
                    }
                }
            }
            return filled;
        }

        [[nodiscard]] bool Wrap()
        {
            m_position = m_loopStart.load(std::memory_order_relaxed);
            return m_decoder.SeekToFrame(m_position);
        }

        AudioStreamDecoder m_decoder;
        u32 m_channels = 0;
        u32 m_sampleRate = 0;
        Array<f32> m_samples; // the blocks' frames, kBlockFrames each
        Array<Block> m_blocks;

        std::atomic<u64> m_write{0}; // blocks written (the writer's)
        std::atomic<u64> m_read{0};  // blocks read (the reader's)
        std::atomic<u64> m_epoch{0}; // bumped by each seek
        std::atomic<u64> m_seekFrame{0};
        std::atomic<bool> m_looping{false};
        std::atomic<u64> m_loopStart{0};
        std::atomic<u64> m_loopEnd{0};
        std::atomic<u64> m_length{0}; // the clip's frames, once known

        // The writer's own.
        u64 m_fillEpoch = 0;
        u64 m_position = 0; // the decoder's frame
        bool m_decoderDone = false;
        bool m_seekFailed = false; // the last seek failed: the next block is an empty one marked as the end

        // The reader's own, and what it tells.
        u32 m_offset = 0; // frames read of the current block
        std::atomic<u64> m_cursor{0};
        std::atomic<u64> m_endedEpoch{~0ull};
    };
}
