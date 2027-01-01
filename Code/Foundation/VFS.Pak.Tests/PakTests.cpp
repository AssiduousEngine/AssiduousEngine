// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include <cstring>

import foundation.core;
import foundation.vfs;
import foundation.vfs.pak;

using namespace foundation::core;
using namespace foundation::vfs;

namespace
{
    Span<const byte> Bytes(const char* s)
    {
        return Span<const byte>{reinterpret_cast<const byte*>(s), std::strlen(s)};
    }
}

TEST_CASE("vfs.pak: build, open, read, enumerate")
{
    const StringView pak = u8"scratch_pak_test.pak";
    FileDelete(pak);

    // --- build ---
    {
        PakBuilder builder;
        builder.Add(u8"hello.txt", Bytes("hello world"));
        builder.Add(u8"data/blob.bin", Bytes("XYZ"));
        builder.Add(u8"data/deep/leaf.txt", Bytes("leaf"));
        REQUIRE(builder.Write(pak).IsOk());
    }

    // --- open ---
    PakFileSystem fs(pak);
    REQUIRE(fs.IsValid());
    CHECK(fs.EntryCount() == 3u);

    // Capabilities: read and enumerate, but not writable.
    CHECK(fs.AsEnumerable() != nullptr);
    CHECK(fs.AsWritable() == nullptr);

    // Existence.
    CHECK(fs.Exists(u8"hello.txt"));
    CHECK(fs.Exists(u8"data/blob.bin"));
    CHECK_FALSE(fs.Exists(u8"missing.txt"));

    // Read an entry back.
    {
        UniquePtr<IStream> stream = fs.Open(u8"hello.txt", FileMode::Read);
        REQUIRE(static_cast<bool>(stream));
        char buffer[16] = {};
        const u64 n = stream->Read(buffer, 11);
        CHECK(n == 11u);
        CHECK(std::strncmp(buffer, "hello world", 11) == 0);
    }

    // Write mode is unsupported (read-only archive).
    CHECK_FALSE(static_cast<bool>(fs.Open(u8"hello.txt", FileMode::Write)));
    // Missing entry.
    CHECK_FALSE(static_cast<bool>(fs.Open(u8"nope", FileMode::Read)));

    // Enumerate root: a file (hello.txt) and a directory (data/).
    {
        Array<DirEntry> entries;
        REQUIRE(fs.Enumerate(u8"", entries).IsOk());
        bool foundFile = false;
        bool foundDir = false;
        for (const DirEntry& e : entries)
        {
            if (e.name == u8"hello.txt")
            {
                foundFile = true;
                CHECK_FALSE(e.isDirectory);
            }
            if (e.name == u8"data")
            {
                foundDir = true;
                CHECK(e.isDirectory);
            }
        }
        CHECK(foundFile);
        CHECK(foundDir);
    }

    // Enumerate a subfolder: a file (blob.bin) and a nested directory (deep/).
    {
        Array<DirEntry> entries;
        REQUIRE(fs.Enumerate(u8"data", entries).IsOk());
        bool foundBlob = false;
        bool foundDeep = false;
        for (const DirEntry& e : entries)
        {
            if (e.name == u8"blob.bin")
            {
                foundBlob = true;
                CHECK_FALSE(e.isDirectory);
            }
            if (e.name == u8"deep")
            {
                foundDeep = true;
                CHECK(e.isDirectory);
            }
        }
        CHECK(foundBlob);
        CHECK(foundDeep);
    }

    FileDelete(pak);
}

TEST_CASE("vfs.pak: a non-pak file is rejected")
{
    const StringView path = u8"scratch_pak_bad.pak";
    const byte junk[] = {byte{1}, byte{2}, byte{3}, byte{4}};
    REQUIRE(WriteFile(path, Span<const byte>{junk, ArrayCount(junk)}).IsOk());

    PakFileSystem fs(path);
    CHECK_FALSE(fs.IsValid());
    CHECK_FALSE(fs.Exists(u8"anything"));

    FileDelete(path);
}

namespace
{
    Array<u8> ReadAll(StringView path)
    {
        Array<u8> bytes;
        FileStream file(path, FileMode::Read);
        if (!file.IsValid())
        {
            return bytes;
        }
        bytes.Resize(static_cast<usize>(file.Size()));
        (void)file.Read(bytes.Data(), bytes.Size());
        return bytes;
    }
    void WriteAll(StringView path, const Array<u8>& bytes)
    {
        FileDelete(path);
        FileStream file(path, FileMode::Write);
        REQUIRE(file.IsValid());
        (void)file.Write(bytes.Data(), bytes.Size());
    }
    void PutU64(Array<u8>& bytes, usize at, u64 value)
    {
        for (usize i = 0; i < 8; ++i)
        {
            bytes[at + i] = static_cast<u8>((value >> (8 * i)) & 0xFFu);
        }
    }
    u64 GetU64(const Array<u8>& bytes, usize at)
    {
        u64 v = 0;
        for (usize i = 0; i < 8; ++i)
        {
            v |= static_cast<u64>(bytes[at + i]) << (8 * i);
        }
        return v;
    }
}

TEST_CASE("vfs.pak: a corrupt or truncated header is refused rather than sized from")
{
    // Header layout: magic u32 @0, version u32 @4, entryCount u64 @8, tocOffset u64 @16, tocSize u64 @24.
    const StringView good = u8"scratch_pak_good.pak";
    const StringView bad = u8"scratch_pak_bad.pak";
    FileDelete(good);
    {
        PakBuilder builder;
        builder.Add(u8"a.txt", Bytes("alpha"));
        builder.Add(u8"b.txt", Bytes("beta"));
        REQUIRE(builder.Write(good).IsOk());
    }
    const Array<u8> original = ReadAll(good);
    REQUIRE(original.Size() > 32u);
    const u64 tocOffset = GetU64(original, 16);
    const u64 tocSize = GetU64(original, 24);
    REQUIRE(tocOffset >= 32u);

    SUBCASE("entry count the table cannot hold")
    {
        Array<u8> bytes = original;
        PutU64(bytes, 8, 0x7FFFFFFFFFFFFFFFull);
        WriteAll(bad, bytes);
        PakFileSystem fs(bad);
        CHECK_FALSE(fs.IsValid());
    }
    SUBCASE("table past the end of the file")
    {
        Array<u8> bytes = original;
        PutU64(bytes, 16, static_cast<u64>(bytes.Size()) + 4096u);
        WriteAll(bad, bytes);
        PakFileSystem fs(bad);
        CHECK_FALSE(fs.IsValid());
    }
    SUBCASE("table longer than what follows its offset")
    {
        Array<u8> bytes = original;
        PutU64(bytes, 24, tocSize + 1000u);
        WriteAll(bad, bytes);
        PakFileSystem fs(bad);
        CHECK_FALSE(fs.IsValid());
    }
    SUBCASE("an entry whose bytes lie outside the data heap")
    {
        Array<u8> bytes = original;
        // Entry 0 at tocOffset: u16 locatorLength, locator, u64 offset, u64 storedSize ...
        const usize len = bytes[static_cast<usize>(tocOffset)] | (bytes[static_cast<usize>(tocOffset) + 1] << 8);
        const usize storedSizeAt = static_cast<usize>(tocOffset) + 2 + len + 8;
        PutU64(bytes, storedSizeAt, 1u << 30);
        WriteAll(bad, bytes);
        PakFileSystem fs(bad);
        CHECK_FALSE(fs.IsValid());
    }
    SUBCASE("a file truncated inside the table")
    {
        Array<u8> bytes = original;
        bytes.Resize(static_cast<usize>(tocOffset) + 5);
        WriteAll(bad, bytes);
        PakFileSystem fs(bad);
        CHECK_FALSE(fs.IsValid());
    }
    SUBCASE("the untouched file still opens")
    {
        PakFileSystem fs(good);
        CHECK(fs.IsValid());
        CHECK(fs.EntryCount() == 2u);
    }
    FileDelete(bad);
    FileDelete(good);
}

TEST_CASE("vfs.pak: an entry opens as a view over its region, and every one of thousands is found")
{
    // Find searched the table linearly, and Open read the entry whole into a buffer and copied it
    // again into a memory stream: a header read paid for the whole envelope.
    const StringView pak = u8"scratch_pak_view.pak";
    FileDelete(pak);
    constexpr int kEntries = 3000;
    {
        PakBuilder builder;
        builder.SetCompressionLevel(0); // stored, as it is a stored entry that opens as a view
        for (int i = 0; i < kEntries; ++i)
        {
            String name = Format(u8"set/entry{}.bin", i);
            String text = Format(u8"payload-{}-", i);
            for (int r = 0; r < 20; ++r)
            {
                text.Append(u8"0123456789");
            }
            Array<byte> bytes;
            for (const utf8char c : text.AsView())
            {
                bytes.PushBack(static_cast<byte>(c));
            }
            builder.Add(name.AsView(), Span<const byte>{bytes.Data(), bytes.Size()});
        }
        REQUIRE(builder.Write(pak).IsOk());
    }
    PakFileSystem fs(pak);
    REQUIRE(fs.IsValid());
    REQUIRE(fs.EntryCount() == static_cast<usize>(kEntries));
    const int probes[] = {0, 1234, kEntries - 1};
    for (const int i : probes)
    {
        const String name = Format(u8"set/entry{}.bin", i);
        UniquePtr<IStream> stream = fs.Open(name.AsView(), FileMode::Read);
        REQUIRE(static_cast<bool>(stream));
        const String head = Format(u8"payload-{}-", i);
        CHECK(stream->Size() == static_cast<i64>(head.Size() + 200));
        Array<char> buffer;
        buffer.Resize(head.Size());
        REQUIRE(stream->Read(buffer.Data(), buffer.Size()) == buffer.Size());
        CHECK(std::strncmp(buffer.Data(), reinterpret_cast<const char*>(head.Data()), head.Size()) == 0);
        // Seeking within the region reads from it, not from the archive's start.
        REQUIRE(stream->Seek(-10, SeekOrigin::End) >= 0);
        char tail[10] = {};
        REQUIRE(stream->Read(tail, 10) == 10u);
        CHECK(std::strncmp(tail, "0123456789", 10) == 0);
    }
    CHECK_FALSE(fs.Exists(u8"set/entry3000.bin"));
    FileDelete(pak);
}

namespace
{
    // Bytes that compress: runs of text with a counter in them, so no two blocks are alike.
    Array<byte> Compressible(usize size)
    {
        Array<byte> out;
        out.Resize(size);
        for (usize i = 0; i < size; ++i)
        {
            out[i] = static_cast<byte>("the quick brown fox "[i % 20] + ((i / 4096) % 7));
        }
        return out;
    }
    // Bytes that do not: a xorshift's output.
    Array<byte> Noise(usize size)
    {
        Array<byte> out;
        out.Resize(size);
        u64 state = 0x9E3779B97F4A7C15ull;
        for (usize i = 0; i < size; ++i)
        {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            out[i] = static_cast<byte>(state & 0xFFu);
        }
        return out;
    }
    // Where entry `index`'s fixed fields start in the table of contents (its u64 offset).
    usize EntryFields(const Array<u8>& bytes, usize index)
    {
        usize at = static_cast<usize>(GetU64(bytes, 16));
        for (usize i = 0;; ++i)
        {
            const usize len = bytes[at] | (bytes[at + 1] << 8);
            if (i == index)
            {
                return at + 2 + len;
            }
            at += 2 + len + 8 + 8 + 8 + 2;
        }
    }
    u16 EntryCompression(const Array<u8>& bytes, usize index)
    {
        const usize at = EntryFields(bytes, index) + 24;
        return static_cast<u16>(bytes[at] | (bytes[at + 1] << 8));
    }
}

TEST_CASE("vfs.pak: an entry that compresses is stored as zstd blocks and reads back whole, and by seeking")
{
    const StringView pak = u8"scratch_pak_zstd.pak";
    FileDelete(pak);
    const Array<byte> big = Compressible(5 * kPakBlockSize + 1234); // six blocks, the last short
    {
        PakBuilder builder;
        builder.Add(u8"big.bin", Span<const byte>{big.Data(), big.Size()});
        REQUIRE(builder.Write(pak).IsOk());
    }
    const Array<u8> file = ReadAll(pak);
    CHECK(file.Size() < big.Size() / 4); // it shrank
    CHECK(EntryCompression(file, 0) == kCompressionZstdBlocks);

    PakFileSystem fs(pak);
    REQUIRE(fs.IsValid());
    UniquePtr<IStream> stream = fs.Open(u8"big.bin", FileMode::Read);
    REQUIRE(static_cast<bool>(stream));
    CHECK(stream->Size() == static_cast<i64>(big.Size()));

    Array<byte> whole;
    whole.Resize(big.Size() + 16);
    CHECK(stream->Read(whole.Data(), whole.Size()) == big.Size()); // and no further
    CHECK(MemCompare(whole.Data(), big.Data(), big.Size()) == 0);

    // A read that starts in one block and ends in the next, after seeking back.
    const i64 at = static_cast<i64>(3 * kPakBlockSize - 100);
    REQUIRE(stream->Seek(at, SeekOrigin::Begin) == at);
    byte span[300] = {};
    REQUIRE(stream->Read(span, 300) == 300u);
    CHECK(MemCompare(span, big.Data() + at, 300) == 0);
    CHECK(stream->Tell() == at + 300);

    // The tail of the short last block.
    REQUIRE(stream->Seek(-10, SeekOrigin::End) >= 0);
    byte tail[10] = {};
    REQUIRE(stream->Read(tail, 10) == 10u);
    CHECK(MemCompare(tail, big.Data() + big.Size() - 10, 10) == 0);
    CHECK(stream->Seek(1, SeekOrigin::End) == -1);
    FileDelete(pak);
}

TEST_CASE("vfs.pak: an entry that does not shrink, and every entry at level 0, is stored as it is")
{
    const StringView pak = u8"scratch_pak_plain.pak";
    FileDelete(pak);
    const Array<byte> noise = Noise(3 * kPakBlockSize);
    const Array<byte> text = Compressible(2 * kPakBlockSize);
    {
        PakBuilder builder;
        builder.Add(u8"noise.bin", Span<const byte>{noise.Data(), noise.Size()});
        builder.SetCompressionLevel(0);
        builder.Add(u8"text.bin", Span<const byte>{text.Data(), text.Size()});
        REQUIRE(builder.Write(pak).IsOk());
    }
    const Array<u8> file = ReadAll(pak);
    CHECK(EntryCompression(file, 0) == kCompressionNone);
    CHECK(EntryCompression(file, 1) == kCompressionNone);

    PakFileSystem fs(pak);
    REQUIRE(fs.IsValid());
    UniquePtr<IStream> stream = fs.Open(u8"noise.bin", FileMode::Read);
    REQUIRE(static_cast<bool>(stream));
    Array<byte> back;
    back.Resize(noise.Size());
    REQUIRE(stream->Read(back.Data(), back.Size()) == noise.Size());
    CHECK(MemCompare(back.Data(), noise.Data(), noise.Size()) == 0);
    FileDelete(pak);
}

TEST_CASE("vfs.pak: a version 1 pak still opens")
{
    const StringView pak = u8"scratch_pak_v1.pak";
    FileDelete(pak);
    {
        PakBuilder builder;
        builder.SetCompressionLevel(0); // version 1 stored every entry
        builder.Add(u8"a.txt", Bytes("alpha"));
        REQUIRE(builder.Write(pak).IsOk());
    }
    Array<u8> bytes = ReadAll(pak);
    bytes[4] = 1u; // the version, as a version 1 builder wrote it
    WriteAll(pak, bytes);
    PakFileSystem fs(pak);
    REQUIRE(fs.IsValid());
    UniquePtr<IStream> stream = fs.Open(u8"a.txt", FileMode::Read);
    REQUIRE(static_cast<bool>(stream));
    char buffer[5] = {};
    CHECK(stream->Read(buffer, 5) == 5u);
    CHECK(std::strncmp(buffer, "alpha", 5) == 0);

    // Version 1 knows no compression, so an entry that claims one is refused.
    const usize compressionAt = EntryFields(bytes, 0) + 24;
    bytes[compressionAt] = static_cast<u8>(kCompressionZstdBlocks);
    WriteAll(pak, bytes);
    PakFileSystem claimed(pak);
    CHECK_FALSE(claimed.IsValid());
    FileDelete(pak);
}

TEST_CASE("vfs.pak: a corrupt block table or block is refused rather than sized from")
{
    const StringView good = u8"scratch_pak_zgood.pak";
    const StringView bad = u8"scratch_pak_zbad.pak";
    FileDelete(good);
    const Array<byte> big = Compressible(3 * kPakBlockSize);
    {
        PakBuilder builder;
        builder.Add(u8"big.bin", Span<const byte>{big.Data(), big.Size()});
        REQUIRE(builder.Write(good).IsOk());
    }
    const Array<u8> original = ReadAll(good);
    const usize fields = EntryFields(original, 0);
    const usize entry = static_cast<usize>(GetU64(original, fields)); // the entry's stored bytes
    REQUIRE(EntryCompression(original, 0) == kCompressionZstdBlocks);

    const auto opens = [&](const Array<u8>& bytes) {
        WriteAll(bad, bytes);
        PakFileSystem fs(bad);
        REQUIRE(fs.IsValid()); // the table of contents is sound; the entry is what is broken
        UniquePtr<IStream> stream = fs.Open(u8"big.bin", FileMode::Read);
        if (!stream)
        {
            return false;
        }
        Array<byte> whole;
        whole.Resize(big.Size());
        return stream->Read(whole.Data(), whole.Size()) == big.Size() &&
               MemCompare(whole.Data(), big.Data(), big.Size()) == 0;
    };

    SUBCASE("a block count that does not match the entry's size")
    {
        Array<u8> bytes = original;
        bytes[entry + 4] = 0xFFu; // u32 blockCount at +4
        bytes[entry + 7] = 0x7Fu;
        CHECK_FALSE(opens(bytes));
    }
    SUBCASE("a block size that is not a power of two")
    {
        Array<u8> bytes = original;
        bytes[entry + 0] = 0x01u; // u32 blockSize at +0
        CHECK_FALSE(opens(bytes));
    }
    SUBCASE("a block that claims more than the entry stores")
    {
        Array<u8> bytes = original;
        bytes[entry + 8 + 3] = 0x40u; // the first block's stored size, past the entry's end
        CHECK_FALSE(opens(bytes));
    }
    SUBCASE("a block whose frame is broken")
    {
        Array<u8> bytes = original;
        const usize frame = entry + 8 + 4 * 3; // the first frame, after a table of three sizes
        bytes[frame] ^= 0xFFu;                 // its magic number
        CHECK_FALSE(opens(bytes));
    }
    SUBCASE("the untouched file reads back")
    {
        CHECK(opens(original));
    }
    FileDelete(bad);
    FileDelete(good);
}
