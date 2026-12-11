// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::VFS - :ifilesystem partition
//
// The filesystem contract: a minimal read interface (IFileSystem) plus optional
// capability interfaces a backend implements only if it can (enumerate, write,
// watch). C++ has no real interfaces and we build -fno-rtti, so capability
// discovery is done with virtual As*() query methods that return the interface
// pointer or null, the same idiom the RHI uses (see RHI/Commands.cppm). The
// capability interfaces are independent bases (not derived from IFileSystem), so
// there is no diamond; the As*() override returns `this` (a correct compile-time
// upcast).

module;
#include "Core/Prelude.h"

export module foundation.vfs:ifilesystem;

import foundation.core;

using namespace foundation::core;

export namespace foundation::vfs
{
    class IEnumerableFileSystem;
    class IWritableFileSystem;
    class IWatchableFileSystem;
    class IStatFileSystem;

    // One entry returned by enumeration. `name` is mount-relative (a single path
    // component), not a full path.
    struct DirEntry
    {
        String name;
        bool isDirectory = false;
    };

    // Minimum surface: read bytes addressed by a logical path.
    class IFileSystem
    {
    public:
        virtual ~IFileSystem() = default;

        // Opens a stream for the logical path, or null on failure.
        [[nodiscard]] virtual UniquePtr<IStream> Open(StringView path, FileMode mode) = 0;
        [[nodiscard]] virtual bool Exists(StringView path) = 0;

        // Capability queries: default null; capable backends override to return
        // `this`. Consumers do `if (auto* w = fs.AsWritable())` rather than cast.
        [[nodiscard]] virtual IEnumerableFileSystem* AsEnumerable() noexcept { return nullptr; }
        [[nodiscard]] virtual IWritableFileSystem* AsWritable() noexcept { return nullptr; }
        [[nodiscard]] virtual IWatchableFileSystem* AsWatchable() noexcept { return nullptr; }
        [[nodiscard]] virtual IStatFileSystem* AsStat() noexcept { return nullptr; }
    };

    // Capability: list directory contents.
    class IEnumerableFileSystem
    {
    public:
        virtual ~IEnumerableFileSystem() = default;

        // Appends the immediate children of `folder` ("" = root) to `out`.
        // Returns NotFound if the folder can't be opened.
        [[nodiscard]] virtual Status Enumerate(StringView folder, Array<DirEntry>& out) = 0;
    };

    // Capability: write and delete entries (creating parent dirs as needed).
    class IWritableFileSystem
    {
    public:
        virtual ~IWritableFileSystem() = default;

        [[nodiscard]] virtual Status Save(StringView path, Span<const byte> data) = 0;
        [[nodiscard]] virtual Status Delete(StringView path) = 0;
        /// Create a directory and any missing ancestors (idempotent). For persisting an empty
        /// directory: writing a file makes its parents implicitly, but an empty folder (e.g. a
        /// freshly created, still-empty content group) needs this. Default: unsupported.
        [[nodiscard]] virtual Status CreateDirectory(StringView path)
        {
            (void)path;
            return Status{ErrorCode::NotSupported};
        }
        /// Rename or move a file or directory within the mount. Default: unsupported (archive
        /// and read-only backends).
        [[nodiscard]] virtual Status Move(StringView from, StringView to)
        {
            (void)from;
            (void)to;
            return Status{ErrorCode::NotSupported};
        }
        /// Whether a write to `path` is refused for the place it is in (a read-only link): what
        /// changes several files asks first, so it refuses before changing any. Default: none is.
        [[nodiscard]] virtual bool IsReadOnly(StringView path) const
        {
            (void)path;
            return false;
        }
        /// Whether the folder `path` is a link: another folder on disk shown at that path (a
        /// plugin's content). Default: none is.
        [[nodiscard]] virtual bool IsLink(StringView path) const
        {
            (void)path;
            return false;
        }
        /// Whether the folder `path` is one the mount keeps where it is (a link's own folder, or one
        /// on the way to a link): it cannot be moved or deleted, so nothing under it may be emptied
        /// out for a delete either. Default: none is.
        [[nodiscard]] virtual bool IsFixed(StringView path) const
        {
            (void)path;
            return false;
        }
        /// Remove an empty directory. Callers empty it first: deleting a directory tree is a
        /// policy decision that belongs above the mount. Default: unsupported.
        [[nodiscard]] virtual Status DeleteDirectory(StringView path)
        {
            (void)path;
            return Status{ErrorCode::NotSupported};
        }
    };

    // Size and last-write time of one entry.
    struct FileStatInfo
    {
        u64 size = 0;
        i64 modifiedTime = 0; // seconds since the unix epoch
    };

    // Capability: cheap file metadata (the cook pipeline's file-hash memo key). Backends whose
    // content is immutable (pak) don't implement it; consumers fall back to hashing.
    class IStatFileSystem
    {
    public:
        virtual ~IStatFileSystem() = default;

        // False when `path` is not a regular file on this mount.
        [[nodiscard]] virtual bool Stat(StringView path, FileStatInfo& out) = 0;
    };

    // Per-mount notifier for content changes (hot reload). Polled by consumers.
    class IChangeSource
    {
    public:
        virtual ~IChangeSource() = default;

        virtual void Track(StringView locator) = 0;
        virtual void Untrack(StringView locator) = 0;
        // Appends changed locators to `outChanged`; returns true if any changed.
        [[nodiscard]] virtual bool Poll(Array<String>& outChanged) = 0;
    };

    // Capability: expose a change source for hot reload.
    class IWatchableFileSystem
    {
    public:
        virtual ~IWatchableFileSystem() = default;

        [[nodiscard]] virtual IChangeSource* ChangeSource() = 0;
    };

    // Moves a file on `fs` that could not be read out of the way, as core::SetAsideUnreadable does
    // on the disk: to "<path>.unreadable", or "-2", "-3" and on when taken, so what replaces it
    // never writes over it. The path it went to, or an error when it could not be moved (a mount
    // that cannot write, or a failed move): then nothing may be written over it.
    [[nodiscard]] inline Result<String> SetAsideUnreadable(IFileSystem& fs, StringView path)
    {
        IWritableFileSystem* writable = fs.AsWritable();
        if (writable == nullptr)
        {
            return Err(ErrorCode::NotSupported);
        }
        String aside(path);
        aside.Append(u8".unreadable");
        for (u32 n = 2; fs.Exists(aside.AsView()); ++n)
        {
            aside = String(path);
            aside.Append(Format(u8".unreadable-{}", n).AsView());
        }
        if (const Status moved = writable->Move(path, aside.AsView()); !moved.IsOk())
        {
            return Err(moved.Code());
        }
        return aside;
    }
}
