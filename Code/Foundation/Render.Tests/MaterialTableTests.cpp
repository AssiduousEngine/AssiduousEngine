// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The material table: each material's constants in rows of their own in one buffer, uploaded when
// they change and not otherwise, their rows taken again once given back.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.rhi;
import foundation.rhi.null;
import foundation.render;

using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;

namespace
{
    // A Null device and the table; Upload records one frame's copy.
    struct Bed
    {
        rhi::null::NullDevice device{DefaultAllocator()};
        MaterialTable table{DefaultAllocator(), device, 2};
        rhi::CommandPool* pool = nullptr;
        u32 frame = 0;

        Bed() { REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk()); }
        ~Bed() { device.DestroyCommandPool(pool); }

        const InstanceTableFrameStats& Upload()
        {
            rhi::CommandEncoder* encoder = nullptr;
            REQUIRE(pool->CreateEncoder(encoder).IsOk());
            table.Upload(*encoder, frame++ % 2);
            pool->DestroyEncoder(encoder);
            return table.FrameStats();
        }
    };

    [[nodiscard]] Span<const u8> Bytes(const f32* values, usize count)
    {
        return Span<const u8>{reinterpret_cast<const u8*>(values), count * sizeof(f32)};
    }
}

TEST_CASE("material table: constants keep their constant buffer's rows, a short last one padded with zeros")
{
    Bed bed;
    CHECK(MaterialTable::RowsFor(0) == 0u);
    CHECK(MaterialTable::RowsFor(16) == 1u);
    CHECK(MaterialTable::RowsFor(24) == 2u);
    const u32 other = bed.table.Allocate(1);
    const u32 first = bed.table.Allocate(2);
    CHECK(first != other);
    const f32 constants[6] = {1, 2, 3, 4, 5, 6};
    bed.table.Write(first, Bytes(constants, 6));
    CHECK(bed.table.Row(first).x == 1.0f);
    CHECK(bed.table.Row(first).w == 4.0f);
    CHECK(bed.table.Row(first + 1).y == 6.0f);
    CHECK(bed.table.Row(first + 1).z == 0.0f);
    CHECK(bed.table.Row(other).x == 0.0f);
    CHECK(bed.table.Allocate(0) == MaterialTable::kNoRow);
}

TEST_CASE("material table: only rows that changed are uploaded, and a frame without one records nothing")
{
    Bed bed;
    const u32 a = bed.table.Allocate(4);
    const u32 b = bed.table.Allocate(4);
    f32 constants[16] = {};
    constants[0] = 1.0f;
    bed.table.Write(a, Bytes(constants, 16));
    bed.table.Write(b, Bytes(constants, 16));
    CHECK(bed.Upload().bytes == 8u * MaterialTable::kRowBytes);
    CHECK(bed.table.Buffer().IsValid());

    // The same constants again change nothing.
    bed.table.Write(a, Bytes(constants, 16));
    const InstanceTableFrameStats rest = bed.Upload();
    CHECK(rest.written == 0u);
    CHECK(rest.copies == 0u);
    CHECK(rest.transitions == 0u);

    // One value of one material: its row alone, once, however often it was written.
    constants[5] = 2.0f;
    bed.table.Write(b, Bytes(constants, 16));
    constants[5] = 3.0f;
    bed.table.Write(b, Bytes(constants, 16));
    const InstanceTableFrameStats edited = bed.Upload();
    CHECK(edited.written == 1u);
    CHECK(edited.bytes == MaterialTable::kRowBytes);
    CHECK(bed.table.Row(b + 1).y == 3.0f);
    CHECK(bed.table.Row(a + 1).y == 0.0f);
}

TEST_CASE("material table: rows given back are taken again by the same length, zeroed, and no other")
{
    Bed bed;
    const u32 a = bed.table.Allocate(2);
    const u32 b = bed.table.Allocate(2);
    const f32 constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    bed.table.Write(a, Bytes(constants, 8));
    (void)bed.Upload();
    bed.table.Free(a, 2);
    bed.table.Free(MaterialTable::kNoRow, 2); // none to give back

    const u32 longer = bed.table.Allocate(3);
    CHECK(longer != a);
    CHECK(longer != b);
    const u32 rows = bed.table.RowCount();
    CHECK(bed.table.Allocate(2) == a);
    CHECK(bed.table.RowCount() == rows);
    CHECK(bed.table.Row(a).x == 0.0f);
    CHECK(bed.Upload().written == 5u); // the three new rows and the two taken again
}

TEST_CASE("material table: outgrown, the buffer is made again and filled whole")
{
    Bed bed;
    const u32 first = bed.table.Allocate(4);
    (void)bed.Upload();
    const u32 generation = bed.table.Generation();
    const u32 capacity = GpuRecordBuffer<Float4>::kInitialSlots;
    while (bed.table.RowCount() <= capacity)
    {
        (void)bed.table.Allocate(4);
    }
    const InstanceTableFrameStats grown = bed.Upload();
    CHECK(grown.grew);
    CHECK(bed.table.Generation() == generation + 1u);
    CHECK(grown.bytes == static_cast<u64>(bed.table.RowCount()) * MaterialTable::kRowBytes);
    CHECK(first == 0u);
}
