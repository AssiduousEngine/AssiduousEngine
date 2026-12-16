// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Render - the `:material_table` partition.
///
/// Every material's constants in one GPU buffer of 16-byte rows. A constant buffer packs its members
/// in such rows, so a material's constants take the rows they took in a buffer of their own, whatever
/// its properties: one table serves every shader, and a draw says which material it reads by that
/// material's first row. Draws that differ only by their constants can then be one draw.

module;
#include "Core/Prelude.h"

export module foundation.render:material_table;

import foundation.core;
import foundation.rhi;
import :instance_table;

using namespace foundation::core;
namespace rhi = foundation::rhi;

export namespace foundation::render
{
    class MaterialTable
    {
    public:
        static constexpr u32 kRowBytes = sizeof(Float4);
        /// No material's rows.
        static constexpr u32 kNoRow = 0xFFFFFFFFu;

        MaterialTable(IAllocator& allocator, rhi::Device& device, u32 framesInFlight)
            : m_gpu(allocator, device, framesInFlight, u8"mesh.materials"), m_rows(allocator), m_isChanged(allocator),
              m_changed(allocator), m_free(allocator)
        {
        }
        MaterialTable(const MaterialTable&) = delete;
        MaterialTable& operator=(const MaterialTable&) = delete;

        /// The rows that hold `bytes` of constants.
        [[nodiscard]] static constexpr u32 RowsFor(usize bytes) noexcept
        {
            return static_cast<u32>((bytes + kRowBytes - 1u) / kRowBytes);
        }

        /// The first of `count` neighbouring rows, zeroed; kNoRow for none. A range of the same length
        /// given back is taken again first. Frames in flight are safe from that: the rows change on the
        /// GPU's own timeline, in the copy Upload records, after every earlier frame has read them.
        [[nodiscard]] u32 Allocate(u32 count)
        {
            if (count == 0)
            {
                return kNoRow;
            }
            if (Array<u32>* free = m_free.Find(count); free != nullptr && !free->IsEmpty())
            {
                const u32 first = (*free)[free->Size() - 1];
                free->PopBack();
                for (u32 row = first; row < first + count; ++row)
                {
                    m_rows[row] = Float4{};
                    MarkChanged(row);
                }
                return first;
            }
            const u32 first = static_cast<u32>(m_rows.Size());
            m_rows.Resize(m_rows.Size() + count, Float4{});
            m_isChanged.Resize(m_rows.Size(), static_cast<u8>(0));
            for (u32 row = first; row < first + count; ++row)
            {
                MarkChanged(row);
            }
            return first;
        }

        /// Gives back the rows Allocate(count) answered.
        void Free(u32 first, u32 count)
        {
            if (first == kNoRow || count == 0)
            {
                return;
            }
            Array<u32>* free = m_free.Find(count);
            if (free == nullptr)
            {
                free = &m_free.InsertOrAssign(count, Array<u32>(m_rows.Allocator()));
            }
            free->PushBack(first);
        }

        /// Writes constants into the rows from `first`, as they lie in a constant buffer. Only the rows
        /// that differ are uploaded.
        void Write(u32 first, Span<const u8> constants)
        {
            const u32 count = RowsFor(constants.Size());
            for (u32 i = 0; i < count; ++i)
            {
                const usize at = static_cast<usize>(i) * kRowBytes;
                Float4 row{};
                MemCopy(&row, constants.Data() + at, Min(static_cast<usize>(kRowBytes), constants.Size() - at));
                if (MemCompare(&row, &m_rows[first + i], kRowBytes) != 0)
                {
                    m_rows[first + i] = row;
                    MarkChanged(first + i);
                }
            }
        }

        /// Records the copy of every row changed since the last one, before the passes that read them.
        void Upload(rhi::CommandEncoder& encoder, u32 frameIndex)
        {
            m_stats = {};
            m_stats.written = static_cast<u32>(m_changed.Size());
            if (m_rows.IsEmpty())
            {
                return;
            }
            m_gpu.Upload(encoder, frameIndex, Span<const Float4>(m_rows.Data(), m_rows.Size()),
                         Span<const u32>(m_changed.Data(), m_changed.Size()), m_stats);
            for (const u32 row : m_changed)
            {
                m_isChanged[row] = 0;
            }
            m_changed.Clear();
        }

        [[nodiscard]] rhi::BufferHandle Buffer() const noexcept { return m_gpu.Buffer(); }
        /// Moves when the buffer is made again, and with it every bind group over it.
        [[nodiscard]] u32 Generation() const noexcept { return m_gpu.Generation(); }
        [[nodiscard]] u32 RowCount() const noexcept { return static_cast<u32>(m_rows.Size()); }
        [[nodiscard]] const Float4& Row(u32 row) const noexcept { return m_rows[row]; }
        [[nodiscard]] const InstanceTableFrameStats& FrameStats() const noexcept { return m_stats; }

    private:
        void MarkChanged(u32 row)
        {
            if (m_isChanged[row] == 0)
            {
                m_isChanged[row] = 1;
                m_changed.PushBack(row);
            }
        }

        GpuRecordBuffer<Float4> m_gpu;
        Array<Float4> m_rows;     // every row in use or given back: the CPU's copy
        Array<u8> m_isChanged;    // by row: in m_changed already
        Array<u32> m_changed;     // rows to upload
        HashMap<u32, Array<u32>> m_free; // by length: the first rows of the ranges given back
        InstanceTableFrameStats m_stats;
    };
}
