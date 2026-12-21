// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::VFS - :native_filesystem partition
//
// NativeFileSystem: backs logical paths with a real directory prefix. Supports
// read, enumerate, write, stat, and watch.
//
// Links make a folder within the mount another folder on disk ("Code" a project's code folder,
// "Plugins/dialogue" a plugin package's content): a path under a link resolves under its folder,
// listing the link's parent shows it in place of any folder of its name there, and the folders
// above it are listed though nothing is on disk for them. A read-only link refuses every write
// through it (ErrorCode::ReadOnly), and a link's own folder, or one above it, cannot be moved,
// deleted or made by hand.
//
// The watch capability is a stat-sweep change source: Track(dir) snapshots every regular file
// under the directory (recursive; "" is the whole mount), and each Poll() re-walks the tracked
// trees and diffs (size, mtime) against the snapshot, emitting added, changed and removed
// locators. It is deterministic and portable (no inotify or ReadDirectoryChangesW plumbing). A
// sweep is O(files), so callers throttle the poll rate (the editor polls every couple of
// seconds). A platform event backend could replace the sweep behind the same Poll().

module;
#include "Core/Prelude.h"

export module foundation.vfs:native_filesystem;

import foundation.core;
import :ifilesystem;
import :source_path; // AfterFolder

using namespace foundation::core;

export namespace foundation::vfs
{
    // Stat-sweep change source over a NativeFileSystem (see the header comment).
    class NativeChangeSource final : public IChangeSource
    {
    public:
        explicit NativeChangeSource(IFileSystem& fs) : m_fs(&fs) {}

        /// The folders the walk does not enter (`skip` given a folder's path on the mount): what
        /// changes there is no change of the mount's. Set between polls, never while one runs;
        /// files already known under a folder newly passed by are reported removed at the next.
        void SetSkipFolder(Function<bool(StringView folder)> skip) { m_skipFolder = Move(skip); }

        void Track(StringView locator) override
        {
            for (const String& existing : m_roots)
            {
                if (existing.AsView() == locator)
                {
                    return;
                }
            }
            m_roots.PushBack(String(locator));
            // Baseline without emitting: pre-existing files are not changes.
            Sweep(locator, nullptr);
        }

        void Untrack(StringView locator) override
        {
            for (usize i = 0; i < m_roots.Size(); ++i)
            {
                if (m_roots[i].AsView() == locator)
                {
                    m_roots.RemoveAt(i);
                    break;
                }
            }
            RebuildSnapshotFromRoots();
        }

        [[nodiscard]] bool Poll(Array<String>& outChanged) override
        {
            const usize before = outChanged.Size();

            // Mark-and-sweep: files seen this walk are marked; snapshot entries left
            // unmarked were removed since the last poll.
            for (auto& [path, entry] : m_snapshot)
            {
                entry.seen = false;
            }
            for (const String& root : m_roots)
            {
                Sweep(root.AsView(), &outChanged);
            }

            Array<String> removed;
            for (auto& [path, entry] : m_snapshot)
            {
                if (!entry.seen)
                {
                    removed.PushBack(String(path.AsView()));
                }
            }
            for (const String& path : removed)
            {
                m_snapshot.Remove(path);
                outChanged.PushBack(String(path.AsView()));
            }
            return outChanged.Size() != before;
        }

    private:
        struct Entry
        {
            u64 size = 0;
            i64 modifiedTime = 0;
            bool seen = false;
        };

        // Walk `folder` recursively; stat regular files; diff against the snapshot. Null
        // `outChanged` means baseline mode (record without emitting).
        void Sweep(StringView folder, Array<String>* outChanged)
        {
            IEnumerableFileSystem* enumerable = m_fs->AsEnumerable();
            IStatFileSystem* stat = m_fs->AsStat();
            if (enumerable == nullptr || stat == nullptr)
            {
                return;
            }

            Array<DirEntry> entries;
            if (!enumerable->Enumerate(folder, entries).IsOk())
            {
                return;
            }
            for (const DirEntry& entry : entries)
            {
                String path(folder);
                if (!path.IsEmpty())
                {
                    path.PushBack(utf8char('/'));
                }
                path.Append(entry.name.AsView());

                if (entry.isDirectory)
                {
                    if (!m_skipFolder || !m_skipFolder(path.AsView()))
                    {
                        Sweep(path.AsView(), outChanged);
                    }
                    continue;
                }
                FileStatInfo info;
                if (!stat->Stat(path.AsView(), info))
                {
                    continue;
                }

                Entry* known = m_snapshot.Find(path);
                const bool changed = (known == nullptr) || known->size != info.size ||
                                     known->modifiedTime != info.modifiedTime;
                m_snapshot.InsertOrAssign(path, Entry{info.size, info.modifiedTime, true});
                if (changed && outChanged != nullptr)
                {
                    outChanged->PushBack(Move(path));
                }
            }
        }

        void RebuildSnapshotFromRoots()
        {
            m_snapshot.Clear();
            for (const String& root : m_roots)
            {
                Sweep(root.AsView(), nullptr);
            }
        }

        IFileSystem* m_fs;
        Array<String> m_roots;
        HashMap<String, Entry> m_snapshot;
        Function<bool(StringView)> m_skipFolder; // empty: every folder is walked
    };

    class NativeFileSystem final : public IFileSystem,
                                   public IEnumerableFileSystem,
                                   public IWritableFileSystem,
                                   public IStatFileSystem,
                                   public IWatchableFileSystem
    {
    public:
        NativeFileSystem(StringView root, IAllocator& allocator)
            : m_root(root, allocator), m_allocator(&allocator), m_links(allocator)
        {
        }

        // --- IFileSystem ---
        [[nodiscard]] UniquePtr<IStream> Open(StringView path, FileMode mode) override
        {
            const String full = FullPath(path);
            FileStream* stream = m_allocator->New<FileStream>(full.AsView(), mode);
            if (stream == nullptr)
            {
                return UniquePtr<IStream>{};
            }
            if (!stream->IsValid())
            {
                m_allocator->Delete(stream);
                return UniquePtr<IStream>{};
            }
            return UniquePtr<IStream>{stream, *m_allocator};
        }

        [[nodiscard]] bool Exists(StringView path) override
        {
            if (AboveLink(path))
                return true;
            const String full = FullPath(path);
            return FileExists(full.AsView()) || DirectoryExists(full.AsView());
        }

        [[nodiscard]] IEnumerableFileSystem* AsEnumerable() noexcept override { return this; }
        [[nodiscard]] IWritableFileSystem* AsWritable() noexcept override { return this; }
        [[nodiscard]] IStatFileSystem* AsStat() noexcept override { return this; }
        [[nodiscard]] IWatchableFileSystem* AsWatchable() noexcept override { return this; }

        // --- IWatchableFileSystem ---
        [[nodiscard]] IChangeSource* ChangeSource() override
        {
            if (!m_changeSource)
            {
                m_changeSource = MakeUnique<NativeChangeSource>(*m_allocator, *this);
            }
            return m_changeSource.Get();
        }

        /// The folders this mount's change source does not walk (NativeChangeSource::SetSkipFolder).
        void SetChangeSkip(Function<bool(StringView folder)> skip)
        {
            (void)ChangeSource();
            m_changeSource->SetSkipFolder(foundation::core::Move(skip)); // the class's own Move renames a file
        }

        // --- IStatFileSystem ---
        [[nodiscard]] bool Stat(StringView path, FileStatInfo& out) override
        {
            const String full = FullPath(path);
            return FileStat(full.AsView(), out.size, out.modifiedTime);
        }

        // --- IEnumerableFileSystem ---
        [[nodiscard]] Status Enumerate(StringView folder, Array<DirEntry>& out) override
        {
            const String full = FullPath(folder);
            const usize first = out.Size();
            bool ok = ListDirectory(
                full.AsView(),
                [](void* ctx, StringView name, bool isDir)
                {
                    auto* dst = static_cast<Array<DirEntry>*>(ctx);
                    dst->PushBack(DirEntry{String(name), isDir});
                },
                &out);
            // A link directly in the folder stands in for any folder of its name there; one deeper
            // shows the folder on its way, made or not.
            for (const LinkedFolder& link : m_links)
            {
                StringView below;
                if (!Within(link.path.AsView(), folder, below) || below.IsEmpty())
                    continue;
                const usize slash = below.Find(utf8char('/'));
                const StringView name = slash == StringView::kNotFound ? below : below.SubStr(0, slash);
                const bool direct = slash == StringView::kNotFound;
                bool listed = false;
                for (usize i = out.Size(); i-- > first;)
                {
                    if (out[i].name != name)
                        continue;
                    if (direct)
                        out.RemoveAt(i);
                    else
                        listed = listed || out[i].isDirectory;
                }
                if (!listed && (!direct || DirectoryExists(link.folder.AsView())))
                {
                    out.PushBack(DirEntry{String(name), true});
                    ok = true;
                }
            }
            return ok ? Status{} : Status{ErrorCode::NotFound};
        }

        // --- IWritableFileSystem ---
        [[nodiscard]] Status Save(StringView path, Span<const byte> data) override
        {
            if (const Status refused = RefuseWrite(path); !refused.IsOk())
                return refused;
            const String full = FullPath(path);
            EnsureParentDirectories(full.AsView());

            // Whole or not at all: a crash or a full disk mid-save leaves the old file, never a
            // truncated one.
            const Status written = WriteFileAtomic(full.AsView(), data, *m_allocator);
            Wrote(path); // the file is as it will stay
            return written;
        }

        [[nodiscard]] Status Delete(StringView path) override
        {
            if (const Status refused = RefuseWrite(path); !refused.IsOk())
                return refused;
            const String full = FullPath(path);
            const bool deleted = FileDelete(full.AsView());
            if (deleted)
            {
                Wrote(path);
            }
            return deleted ? Status{} : Status{ErrorCode::NotFound};
        }

        [[nodiscard]] Status Move(StringView from, StringView to) override
        {
            if (const Status refused = RefuseWrite(from); !refused.IsOk())
                return refused;
            if (const Status refused = RefuseWrite(to); !refused.IsOk())
                return refused;
            const String fullFrom = FullPath(from);
            const String fullTo = FullPath(to);
            EnsureParentDirectories(fullTo.AsView());
            const bool moved = FileMove(fullFrom.AsView(), fullTo.AsView());
            if (moved)
            {
                Wrote(from);
                Wrote(to);
            }
            return moved ? Status{} : Status{ErrorCode::NotFound};
        }

        [[nodiscard]] Status DeleteDirectory(StringView path) override
        {
            if (const Status refused = RefuseWrite(path); !refused.IsOk())
                return refused;
            const String full = FullPath(path);
            const bool removed = RemoveDirectory(full.AsView());
            if (removed)
            {
                Wrote(path);
            }
            return removed ? Status{} : Status{ErrorCode::NotFound};
        }

        [[nodiscard]] Status CreateDirectory(StringView path) override
        {
            if (AboveLink(path) || IsLink(path))
                return Status{}; // there already
            if (const Status refused = RefuseWrite(path); !refused.IsOk())
                return refused;
            const String full = FullPath(path);
            EnsureParentDirectories(full.AsView()); // the ancestors
            // ...then the leaf itself (qualified: the member CreateDirectory shadows it here).
            const bool made = foundation::core::CreateDirectory(full.AsView());
            if (made)
            {
                Wrote(path);
            }
            return made ? Status{} : Status{ErrorCode::Unknown};
        }

        /// The mount's folder on disk, as it was given.
        [[nodiscard]] StringView Root() const noexcept { return m_root.AsView(); }

        /// Makes the folder `path` within this mount (one part, "Code", or more, "Plugins/dialogue")
        /// the folder `folder` on disk: a path under it resolves under `folder`, and listing its
        /// parent shows it in place of any folder of its name there. A read-only link refuses every
        /// write through it. A second link at the same path replaces the first.
        void Link(StringView path, StringView folder, bool readOnly = false)
        {
            (void)Unlink(path);
            m_links.PushBack(LinkedFolder{String(path, *m_allocator), String(folder, *m_allocator), readOnly});
        }

        /// Takes the link at `path` away; what it showed is gone from the mount. False when none is there.
        bool Unlink(StringView path)
        {
            for (usize i = 0; i < m_links.Size(); ++i)
            {
                if (m_links[i].path.AsView() == path)
                {
                    m_links.RemoveAt(i);
                    return true;
                }
            }
            return false;
        }

        /// Whether `path` is a link's own folder.
        [[nodiscard]] bool IsLink(StringView path) const override
        {
            for (const LinkedFolder& link : m_links)
                if (link.path.AsView() == path)
                    return true;
            return false;
        }

        /// Takes every link away (what follows a changed set links it again).
        void UnlinkAll() { m_links.Clear(); }

        /// Whether `path` is a link's own folder or one on the way to a link ("Plugins" for
        /// "Plugins/dialogue"): the links', which no write through the mount moves or deletes.
        [[nodiscard]] bool IsFixed(StringView path) const override { return IsLink(path) || AboveLink(path); }

        /// Whether a write to `path` is refused: it is under a read-only link.
        [[nodiscard]] bool IsReadOnly(StringView path) const override
        {
            const LinkedFolder* link = LinkOf(path);
            return link != nullptr && link->readOnly;
        }

        /// The file on disk that `path` (relative to the mount) names.
        [[nodiscard]] String FullPath(StringView path) const
        {
            StringView rest;
            if (const LinkedFolder* link = LinkOf(path, &rest))
                return rest.IsEmpty() ? String(link->folder.AsView(), *m_allocator) : PathJoin(link->folder.AsView(), rest, *m_allocator);
            return PathJoin(m_root.AsView(), path, *m_allocator);
        }

        /// Told, after the fact, of each path a write through this mount touched: a file saved or
        /// deleted, a directory made or removed, both ends of a move (a call that touched nothing
        /// says nothing). Whoever watches the
        /// folder for changes made elsewhere hears its own process's writes here, so they never
        /// come back to it as outside changes. Called on the thread that wrote.
        Function<void(StringView)> OnWritten;

    private:
        void Wrote(StringView path)
        {
            if (OnWritten)
            {
                OnWritten(path);
            }
        }

        // Creates every ancestor directory of `full` (idempotent). The final
        // component is the file itself and is left to the caller.
        static void EnsureParentDirectories(StringView full)
        {
            for (usize i = 1; i < full.Size(); ++i)
            {
                if (full[i] == utf8char('/') || full[i] == utf8char('\\'))
                {
                    (void)foundation::core::CreateDirectory(full.SubStr(0, i));
                }
            }
        }

        struct LinkedFolder
        {
            String path;   // within the mount
            String folder; // on disk
            bool readOnly = false;
        };

        // Whether `path` is `folder` or under it (the root, "" or ".", holds everything); `rest` is
        // what follows it.
        static bool Within(StringView path, StringView folder, StringView& rest)
        {
            if (folder.IsEmpty() || folder == StringView(u8"."))
            {
                rest = path;
                return true;
            }
            return AfterFolder(path, folder, rest);
        }

        // The link `path` is at or under (the deepest), `rest` what follows it; null when none.
        [[nodiscard]] const LinkedFolder* LinkOf(StringView path, StringView* rest = nullptr) const
        {
            const LinkedFolder* found = nullptr;
            StringView after;
            for (const LinkedFolder& link : m_links)
            {
                StringView candidate;
                if (AfterFolder(path, link.path.AsView(), candidate) && (found == nullptr || link.path.Size() > found->path.Size()))
                {
                    found = &link;
                    after = candidate;
                }
            }
            if (rest != nullptr)
                *rest = after;
            return found;
        }



        // Whether `path` is a folder on the way to a link ("Plugins" for "Plugins/dialogue"), which
        // the mount shows whether or not it is on disk.
        [[nodiscard]] bool AboveLink(StringView path) const
        {
            if (path.IsEmpty())
                return false;
            for (const LinkedFolder& link : m_links)
            {
                StringView below;
                if (AfterFolder(link.path.AsView(), path, below) && !below.IsEmpty())
                    return true;
            }
            return false;
        }

        // Why a write to `path` is refused, or Ok: under a read-only link (ReadOnly), or a link's
        // own folder, one above it or something new in one above it, which are the links' and not
        // the mount's (NotSupported).
        [[nodiscard]] Status RefuseWrite(StringView path) const
        {
            // Nor is anything made beside the links in a folder above them ("Plugins/Other").
            if (IsLink(path) || AboveLink(path) || AboveLink(PathParent(path)))
                return Status{ErrorCode::NotSupported};
            return IsReadOnly(path) ? Status{ErrorCode::ReadOnly} : Status{};
        }

        String m_root;
        IAllocator* m_allocator;
        Array<LinkedFolder> m_links;
        UniquePtr<NativeChangeSource> m_changeSource; // lazy (most mounts never watch)
    };
}
