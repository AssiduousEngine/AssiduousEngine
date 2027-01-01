// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::VFS.Pak::Pak - the `foundation.vfs.pak` module.
//
// A packed, read-only archive backend for the VFS (the shipping counterpart to
// the disk backend). PakFileSystem implements read + enumerate over a single
// .pak file; it is immutable at runtime (no write or watch). PakBuilder is the
// offline writer. It lives in its own module so compression codecs never pull
// into the core VFS.
//
// File format (little-endian as stored):
//   [Header, 32 bytes]
//     u32 magic   = 'RPAK'
//     u32 version = 2 (1 is read too: it is version 2 with every entry stored)
//     u64 entryCount
//     u64 tocOffset   bytes from start of file
//     u64 tocSize     bytes
//   [Data heap] entry bytes packed back-to-back (stored form)
//   [TOC at tocOffset] per entry:
//     u16 locatorLength (UTF-8 bytes)  | u8[] locator
//     u64 offset | u64 storedSize | u64 originalSize | u16 compression
//
// Compression 0 stores an entry as it is. Compression 1 (zstd blocks) stores it as independent
// blocks, so a read or a seek unpacks only the blocks it touches:
//     u32 blockSize | u32 blockCount | u32 storedBlockSize[blockCount] | the blocks back to back
// Every block holds blockSize bytes of the entry but the last, which holds the rest. A block whose
// stored size equals its size did not shrink and is stored as it is; every other block is one zstd
// frame. An entry whose blocks would not shrink it is stored with compression 0.

module;
#include "Core/Prelude.h"
#include <zstd.h>

export module foundation.vfs.pak;

import foundation.core;
import foundation.vfs;

using namespace foundation::core;

export namespace foundation::vfs
{
    inline constexpr u32 kPakMagic = 0x4B415052u; // 'RPAK'
    inline constexpr u32 kPakVersion = 2u;
    inline constexpr u16 kCompressionNone = 0u;
    inline constexpr u16 kCompressionZstdBlocks = 1u;
    inline constexpr u32 kPakBlockSize = 64u * 1024u;
    // zstd's level: building is slower as it rises and reading is not, and a pak is built once.
    inline constexpr i32 kPakDefaultCompressionLevel = 9;

    // An entry stored as zstd blocks, read as the plain bytes it holds. Seekable: a read decodes the
    // blocks it touches, and keeps the last one.
    class PakBlockStream final : public IStream
    {
    public:
        // The entry's stored bytes are `storedSize` bytes from `offset` of the file at `path`.
        PakBlockStream(StringView path, u64 offset, u64 storedSize, u64 originalSize, IAllocator& allocator)
            : m_region(path, offset, storedSize), m_originalSize(originalSize), m_blockEnds(allocator),
              m_decoded(allocator), m_staged(allocator)
        {
            m_valid = m_region.IsValid() && ReadTable(storedSize);
            if (m_valid)
            {
                m_context = ZSTD_createDCtx();
                m_valid = m_context != nullptr;
            }
        }

        ~PakBlockStream() override
        {
            if (m_context != nullptr)
            {
                ZSTD_freeDCtx(m_context);
            }
        }

        PakBlockStream(const PakBlockStream&) = delete;
        PakBlockStream& operator=(const PakBlockStream&) = delete;

        [[nodiscard]] bool IsValid() const override { return m_valid; }

        [[nodiscard]] u64 Read(void* destination, u64 bytes) override
        {
            u64 done = 0;
            byte* out = static_cast<byte*>(destination);
            while (m_valid && done < bytes && m_position < m_originalSize)
            {
                const u32 block = static_cast<u32>(m_position / m_blockSize);
                if (!Decode(block))
                {
                    m_valid = false;
                    break;
                }
                const u64 within = m_position - static_cast<u64>(block) * m_blockSize;
                const u64 left = m_decoded.Size() - within;
                const u64 wanted = Min(left, bytes - done);
                MemCopy(out + done, m_decoded.Data() + within, static_cast<usize>(wanted));
                done += wanted;
                m_position += wanted;
            }
            return done;
        }

        [[nodiscard]] u64 Write(const void*, u64) override { return 0; } // read-only

        [[nodiscard]] i64 Seek(i64 offset, SeekOrigin origin) override
        {
            i64 target = offset;
            if (origin == SeekOrigin::Current)
            {
                target += static_cast<i64>(m_position);
            }
            else if (origin == SeekOrigin::End)
            {
                target += static_cast<i64>(m_originalSize);
            }
            if (target < 0 || static_cast<u64>(target) > m_originalSize || !m_valid)
            {
                return -1;
            }
            m_position = static_cast<u64>(target);
            return target;
        }

        [[nodiscard]] i64 Tell() const override { return static_cast<i64>(m_position); }
        [[nodiscard]] i64 Size() const override { return static_cast<i64>(m_originalSize); }

    private:
        // The block table is read from a file that may be corrupt or hostile, and everything is
        // sized from it: every count and size is checked against the entry's stored bytes before
        // anything is allocated from it.
        [[nodiscard]] bool ReadTable(u64 storedSize)
        {
            BinaryReader reader(m_region);
            u32 blockSize = 0;
            u32 blockCount = 0;
            reader.Read(blockSize);
            reader.Read(blockCount);
            if (!reader.IsOk() || blockSize < 4096u || blockSize > 4u * 1024u * 1024u ||
                (blockSize & (blockSize - 1u)) != 0u)
            {
                return false;
            }
            const u64 expectedBlocks = (m_originalSize + blockSize - 1u) / blockSize;
            const u64 tableBytes = 8u + 4u * static_cast<u64>(blockCount);
            if (blockCount != expectedBlocks || tableBytes > storedSize)
            {
                return false;
            }
            m_blockSize = blockSize;
            m_blockEnds.Resize(blockCount);
            u64 end = tableBytes;
            for (u32 i = 0; i < blockCount; ++i)
            {
                u32 stored = 0;
                reader.Read(stored);
                // A block stores no more than it holds, and holds at least a byte.
                if (!reader.IsOk() || stored == 0u || stored > BlockBytes(i) || stored > storedSize - end)
                {
                    return false;
                }
                end += stored;
                m_blockEnds[i] = end;
            }
            return end == storedSize;
        }

        // The bytes block `block` holds: blockSize, or the rest for the last.
        [[nodiscard]] u64 BlockBytes(u32 block) const
        {
            const u64 start = static_cast<u64>(block) * m_blockSize;
            return Min(static_cast<u64>(m_blockSize), m_originalSize - start);
        }

        [[nodiscard]] bool Decode(u32 block)
        {
            if (m_decodedBlock == static_cast<i64>(block))
            {
                return true;
            }
            const u64 start = block == 0 ? 8u + 4u * static_cast<u64>(m_blockEnds.Size()) : m_blockEnds[block - 1];
            const u64 stored = m_blockEnds[block] - start;
            const u64 bytes = BlockBytes(block);
            m_decodedBlock = -1;
            m_decoded.Resize(static_cast<usize>(bytes));
            if (m_region.Seek(static_cast<i64>(start), SeekOrigin::Begin) != static_cast<i64>(start))
            {
                return false;
            }
            if (stored == bytes) // did not shrink: stored as it is
            {
                if (m_region.Read(m_decoded.Data(), bytes) != bytes)
                {
                    return false;
                }
            }
            else
            {
                m_staged.Resize(static_cast<usize>(stored));
                if (m_region.Read(m_staged.Data(), stored) != stored)
                {
                    return false;
                }
                // Exactly the block's bytes, or it is refused: a frame that decodes to more fails in
                // zstd, and one that decodes to fewer fails here.
                const usize got = ZSTD_decompressDCtx(m_context, m_decoded.Data(), static_cast<usize>(bytes),
                                                      m_staged.Data(), static_cast<usize>(stored));
                if (ZSTD_isError(got) || got != bytes)
                {
                    return false;
                }
            }
            m_decodedBlock = static_cast<i64>(block);
            return true;
        }

        FileRegionStream m_region;
        u64 m_originalSize = 0;
        u64 m_position = 0;
        u32 m_blockSize = 0;
        Array<u64> m_blockEnds; // where each block's stored bytes end, from the entry's start
        Array<byte> m_decoded;  // the last block decoded
        Array<byte> m_staged;   // a block's stored bytes, before decoding
        i64 m_decodedBlock = -1;
        ZSTD_DCtx* m_context = nullptr;
        bool m_valid = false;
    };

    // =======================================================================
    // PakFileSystem: read and enumerate over a .pak archive. Immutable.
    // =======================================================================
    class PakFileSystem final : public IFileSystem, public IEnumerableFileSystem
    {
    public:
        explicit PakFileSystem(StringView pakPath, IAllocator& allocator = DefaultAllocator())
            : m_path(pakPath, allocator), m_allocator(&allocator)
        {
            const FileStream file(m_path.AsView(), FileMode::Read);
            const i64 size = file.IsValid() ? file.Size() : 0;
            m_length = size > 0 ? static_cast<u64>(size) : 0u;
            Load();
        }

        // A pak inside another file: `length` bytes from `offset` of the file at `path` (a pak
        // stored in an Android APK, read in place). Its offsets are the pak's own, from its start.
        PakFileSystem(StringView path, u64 offset, u64 length, IAllocator& allocator)
            : m_path(path, allocator), m_allocator(&allocator), m_base(offset), m_length(length)
        {
            Load();
        }

        // True if the archive opened and parsed.
        [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
        [[nodiscard]] usize EntryCount() const noexcept { return m_entries.Size(); }

        // --- IFileSystem ---
        [[nodiscard]] UniquePtr<IStream> Open(StringView locator, FileMode mode) override
        {
            if (!m_valid || mode != FileMode::Read)
            {
                return UniquePtr<IStream>{};
            }

            const Entry* entry = Find(locator);
            if (entry == nullptr)
            {
                return UniquePtr<IStream>{};
            }

            if (entry->compression == kCompressionZstdBlocks)
            {
                PakBlockStream* blocks = m_allocator->New<PakBlockStream>(
                    m_path.AsView(), m_base + entry->offset, entry->storedSize, entry->originalSize, *m_allocator);
                if (!blocks->IsValid())
                {
                    m_allocator->Delete(blocks);
                    return UniquePtr<IStream>{};
                }
                return UniquePtr<IStream>{blocks, *m_allocator};
            }

            // A view over the entry's region, on a handle of its own (no shared seek lock): read as
            // the caller reads. The entry was read whole into a buffer and copied again into a
            // memory stream, so a scan that wants an envelope's header paid for the whole of it.
            FileRegionStream* stream =
                m_allocator->New<FileRegionStream>(m_path.AsView(), m_base + entry->offset, entry->storedSize);
            if (!stream->IsValid())
            {
                m_allocator->Delete(stream);
                return UniquePtr<IStream>{};
            }
            return UniquePtr<IStream>{stream, *m_allocator};
        }

        [[nodiscard]] bool Exists(StringView locator) override
        {
            return m_valid && Find(locator) != nullptr;
        }

        [[nodiscard]] IEnumerableFileSystem* AsEnumerable() noexcept override { return this; }

        // --- IEnumerableFileSystem ---
        [[nodiscard]] Status Enumerate(StringView folder, Array<DirEntry>& out) override
        {
            if (!m_valid)
            {
                return Status{ErrorCode::NotFound};
            }

            for (const Entry& entry : m_entries)
            {
                StringView rel;
                if (!RelativeUnder(entry.locator.AsView(), folder, rel))
                {
                    continue;
                }

                // First path segment of `rel`: a '/' means it's a subdirectory.
                usize slash = rel.Size();
                for (usize i = 0; i < rel.Size(); ++i)
                {
                    if (rel[i] == utf8char('/'))
                    {
                        slash = i;
                        break;
                    }
                }

                if (slash == rel.Size())
                {
                    out.PushBack(DirEntry{String(rel), false}); // a file
                }
                else
                {
                    const StringView dir = rel.SubStr(0, slash);
                    if (!ContainsDir(out, dir))
                    {
                        out.PushBack(DirEntry{String(dir), true});
                    }
                }
            }
            return Status{};
        }

    private:
        struct Entry
        {
            String locator;
            u64 offset = 0;
            u64 storedSize = 0;
            u64 originalSize = 0;
            u16 compression = kCompressionNone;
        };

        void Load()
        {
            FileRegionStream file(m_path.AsView(), m_base, m_length);
            if (!file.IsValid())
            {
                return;
            }

            BinaryReader reader(file);
            u32 magic = 0;
            u32 version = 0;
            u64 entryCount = 0;
            u64 tocOffset = 0;
            u64 tocSize = 0;
            reader.Read(magic);
            reader.Read(version);
            reader.Read(entryCount);
            reader.Read(tocOffset);
            reader.Read(tocSize);
            if (!reader.IsOk() || magic != kPakMagic || (version != 1u && version != kPakVersion))
            {
                return;
            }

            // The header is the least trustworthy part of a corrupt or truncated file, and
            // everything below is sized from it: the table must lie inside the file, past the
            // header, and the count must be one the table can actually hold.
            const i64 fileSizeSigned = file.Size();
            const u64 fileSize = fileSizeSigned > 0 ? static_cast<u64>(fileSizeSigned) : 0u;
            constexpr u64 kHeaderBytes = 4 + 4 + 8 + 8 + 8;
            constexpr u64 kMinEntryBytes = 2 + 8 + 8 + 8 + 2; // an empty locator and the fixed fields
            if (tocOffset < kHeaderBytes || tocOffset > fileSize || tocSize > fileSize - tocOffset ||
                entryCount > tocSize / kMinEntryBytes)
            {
                return;
            }

            if (file.Seek(static_cast<i64>(tocOffset), SeekOrigin::Begin) < 0)
            {
                return;
            }
            for (u64 i = 0; i < entryCount; ++i)
            {
                u16 locatorLength = 0;
                reader.Read(locatorLength);
                Array<byte> locatorBytes(static_cast<usize>(locatorLength), *m_allocator);
                if (locatorLength > 0 && !reader.ReadBytes(locatorBytes.Data(), locatorLength))
                {
                    return;
                }

                Entry entry;
                // Locator is stored as UTF-8 on disk; String is already UTF-8.
                entry.locator = String(StringView(
                    reinterpret_cast<const utf8char*>(locatorBytes.Data()), locatorLength));
                reader.Read(entry.offset);
                reader.Read(entry.storedSize);
                reader.Read(entry.originalSize);
                reader.Read(entry.compression);
                if (!reader.IsOk())
                {
                    return;
                }
                // An entry's bytes live in the data heap between the header and the table;
                // a range outside it would hand a reader garbage or nothing. A stored entry is its
                // own size; version 1 knows no other compression. A block table is checked when the
                // entry opens, so loading reads the table of contents alone.
                if (entry.offset < kHeaderBytes || entry.offset > tocOffset ||
                    entry.storedSize > tocOffset - entry.offset)
                {
                    return;
                }
                const bool stored = entry.compression == kCompressionNone && entry.storedSize == entry.originalSize;
                const bool blocks = entry.compression == kCompressionZstdBlocks && version >= 2u;
                if (!stored && !blocks)
                {
                    return;
                }
                m_index.InsertOrAssign(entry.locator, m_entries.Size());
                m_entries.PushBack(static_cast<Entry&&>(entry));
            }
            m_valid = true;
        }

        // Through the index built at load: a linear search of the table made every open of a
        // large pak (thousands of entries) cost a pass over it.
        [[nodiscard]] const Entry* Find(StringView locator) const
        {
            const usize* index = m_index.Find(String(locator, *m_allocator));
            return index != nullptr ? &m_entries[*index] : nullptr;
        }

        // Is `locator` under `folder`? If so, `outRel` is the remainder.
        [[nodiscard]] static bool RelativeUnder(StringView locator, StringView folder,
                                                StringView& outRel)
        {
            if (folder.IsEmpty())
            {
                outRel = locator;
                return true;
            }
            if (locator.Size() <= folder.Size() + 1)
            {
                return false;
            }
            if (locator.SubStr(0, folder.Size()) != folder)
            {
                return false;
            }
            if (locator[folder.Size()] != utf8char('/'))
            {
                return false;
            }
            outRel = locator.SubStr(folder.Size() + 1, locator.Size() - folder.Size() - 1);
            return true;
        }

        [[nodiscard]] static bool ContainsDir(const Array<DirEntry>& out, StringView name)
        {
            for (const DirEntry& entry : out)
            {
                if (entry.isDirectory && entry.name.AsView() == name)
                {
                    return true;
                }
            }
            return false;
        }

        String m_path;
        IAllocator* m_allocator;
        u64 m_base = 0;   // where the pak starts in its file (0: the file is the pak)
        u64 m_length = 0; // its bytes
        Array<Entry> m_entries;
        HashMap<String, usize> m_index; // locator -> its entry in m_entries (Find)
        bool m_valid = false;
    };

    // =======================================================================
    // PakBuilder: offline writer. Add entries, then Write the archive.
    // =======================================================================
    class PakBuilder
    {
    public:
        PakBuilder() = default;
        ~PakBuilder()
        {
            if (m_context != nullptr)
            {
                ZSTD_freeCCtx(m_context);
            }
        }
        PakBuilder(const PakBuilder&) = delete;
        PakBuilder& operator=(const PakBuilder&) = delete;

        // zstd's level for the entries added after it; 0 stores every entry as it is.
        void SetCompressionLevel(i32 level) noexcept { m_level = level; }
        [[nodiscard]] i32 GetCompressionLevel() const noexcept { return m_level; }

        // Copies `data` immediately, compressed when that shrinks it, so the builder holds the
        // stored form alone; the caller may free its buffer afterwards.
        void Add(StringView locator, Span<const byte> data)
        {
            PendingEntry entry;
            entry.locator = String(locator);
            entry.originalSize = data.Size();
            if (!(m_level > 0 && data.Size() > 0 && Compress(data, entry.data)))
            {
                entry.compression = kCompressionNone;
                entry.data.Resize(data.Size());
                if (data.Size() > 0)
                {
                    MemCopy(entry.data.Data(), data.Data(), data.Size());
                }
            }
            else
            {
                entry.compression = kCompressionZstdBlocks;
            }
            m_entries.PushBack(static_cast<PendingEntry&&>(entry));
        }

        // Straight to the file, rather than through a copy of the whole archive in memory.
        [[nodiscard]] Status Write(StringView path) const
        {
            FileStream out(path, FileMode::Write);
            if (!out.IsValid())
            {
                return Status{ErrorCode::Internal};
            }
            BinaryWriter writer(out);

            const u32 magic = kPakMagic;
            const u32 version = kPakVersion;
            u64 entryCount = m_entries.Size();
            u64 tocOffset = 0;
            u64 tocSize = 0;

            // Header placeholder (patched once offsets are known).
            WriteHeader(writer, magic, version, entryCount, tocOffset, tocSize);

            // Data heap.
            Array<u64> offsets;
            u64 at = 4 + 4 + 8 + 8 + 8;
            for (const PendingEntry& entry : m_entries)
            {
                offsets.PushBack(at);
                if (!entry.data.IsEmpty())
                {
                    writer.WriteBytes(entry.data.Data(), entry.data.Size());
                }
                at += entry.data.Size();
            }

            // TOC.
            tocOffset = at;
            for (usize i = 0; i < m_entries.Size(); ++i)
            {
                // Locator is already UTF-8; write directly.
                const String& locatorStr = m_entries[i].locator;
                const u16 locatorLength = static_cast<u16>(locatorStr.Size());
                writer.Write(locatorLength);
                if (locatorLength > 0)
                {
                    writer.WriteBytes(locatorStr.CStr(), locatorStr.Size());
                }
                writer.Write(offsets[i]);
                writer.Write(static_cast<u64>(m_entries[i].data.Size())); // storedSize
                writer.Write(m_entries[i].originalSize);
                writer.Write(m_entries[i].compression);
                at += 2u + locatorLength + 8u + 8u + 8u + 2u;
            }
            tocSize = at - tocOffset;

            // Patch the header in place.
            if (out.Seek(0, SeekOrigin::Begin) != 0)
            {
                return Status{ErrorCode::Internal};
            }
            WriteHeader(writer, magic, version, entryCount, tocOffset, tocSize);

            if (!writer.IsOk())
            {
                return Status{ErrorCode::Internal};
            }
            return Status{};
        }

    private:
        struct PendingEntry
        {
            String locator;
            Array<byte> data; // the stored form
            u64 originalSize = 0;
            u16 compression = kCompressionNone;
        };

        // `data` as zstd blocks into `out`; false when that would not shrink it, or zstd failed.
        [[nodiscard]] bool Compress(Span<const byte> data, Array<byte>& out)
        {
            if (m_context == nullptr)
            {
                m_context = ZSTD_createCCtx();
                if (m_context == nullptr)
                {
                    return false;
                }
            }
            const u64 blockCount = (data.Size() + kPakBlockSize - 1u) / kPakBlockSize;
            if (blockCount > 0xFFFFFFFFu)
            {
                return false;
            }
            const u64 tableBytes = 8u + 4u * blockCount;
            out.Resize(static_cast<usize>(tableBytes));
            const u32 blockSize = kPakBlockSize;
            const u32 count = static_cast<u32>(blockCount);
            MemCopy(out.Data(), &blockSize, 4);
            MemCopy(out.Data() + 4, &count, 4);

            Array<byte> frame(ZSTD_compressBound(kPakBlockSize));
            for (u64 i = 0; i < blockCount; ++i)
            {
                const u64 start = i * kPakBlockSize;
                const usize bytes = static_cast<usize>(Min(static_cast<u64>(kPakBlockSize), data.Size() - start));
                const byte* source = data.Data() + start;
                const usize packed = ZSTD_compressCCtx(m_context, frame.Data(), frame.Size(), source, bytes, m_level);
                // A block that does not shrink is stored as it is, and read straight from the file.
                const bool plain = ZSTD_isError(packed) || packed >= bytes;
                const byte* stored = plain ? source : frame.Data();
                const u32 storedSize = static_cast<u32>(plain ? bytes : packed);
                MemCopy(out.Data() + 8 + 4 * i, &storedSize, 4);
                const usize end = out.Size();
                out.Resize(end + storedSize);
                MemCopy(out.Data() + end, stored, storedSize);
                if (out.Size() >= data.Size())
                {
                    return false; // the blocks do not shrink the entry: it is stored as it is
                }
            }
            return true;
        }

        static void WriteHeader(BinaryWriter& writer, u32 magic, u32 version, u64 entryCount,
                                u64 tocOffset, u64 tocSize)
        {
            writer.Write(magic);
            writer.Write(version);
            writer.Write(entryCount);
            writer.Write(tocOffset);
            writer.Write(tocSize);
        }

        Array<PendingEntry> m_entries;
        ZSTD_CCtx* m_context = nullptr;
        i32 m_level = kPakDefaultCompressionLevel;
    };
}
