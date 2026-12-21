// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

#include <doctest/doctest.h>

#include <initializer_list>

#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;

using namespace foundation::core;
using namespace foundation::vfs;

TEST_CASE("vfs: NativeFileSystem read + scheme-routed VirtualFileSystem")
{
    const StringView file = u8"scratch_vfs_test.tmp";
    const byte data[] = {byte{7}, byte{8}, byte{9}};
    REQUIRE(WriteFile(file, Span<const byte>{data, ArrayCount(data)}).IsOk());

    NativeFileSystem native(u8".", DefaultAllocator());
    CHECK(native.Exists(u8"scratch_vfs_test.tmp"));
    CHECK_FALSE(native.Exists(u8"scratch_vfs_nope.xyz"));
    {
        UniquePtr<IStream> stream = native.Open(u8"scratch_vfs_test.tmp", FileMode::Read);
        REQUIRE(static_cast<bool>(stream));
        byte buffer[3] = {};
        CHECK(stream->Read(buffer, 3) == 3u);
        CHECK(buffer[0] == byte{7});
        CHECK(buffer[2] == byte{9});
    }

    // Mount under a scheme; address as "assets://...".
    VirtualFileSystem vfs;
    vfs.Mount(u8"assets", native);
    CHECK(vfs.GetMount(u8"assets") == &native);
    CHECK(vfs.GetMount(u8"missing") == nullptr);
    CHECK(vfs.Exists(u8"assets://scratch_vfs_test.tmp"));
    CHECK_FALSE(vfs.Exists(u8"assets://nope.xyz"));
    CHECK_FALSE(vfs.Exists(u8"unmounted://whatever"));
    CHECK_FALSE(vfs.Exists(u8"schemeless/path")); // no scheme -> rejected
    {
        UniquePtr<IStream> stream = vfs.Open(u8"assets://scratch_vfs_test.tmp", FileMode::Read);
        REQUIRE(static_cast<bool>(stream));
        byte b = byte{0};
        CHECK(stream->Read(&b, 1) == 1u);
        CHECK(b == byte{7});
    }
    CHECK_FALSE(static_cast<bool>(vfs.Open(u8"unmounted://x", FileMode::Read)));

    CHECK(FileDelete(file));
}

TEST_CASE("vfs: capability queries via As*()")
{
    NativeFileSystem native(u8".", DefaultAllocator());
    IFileSystem& fs = native;

    REQUIRE(fs.AsEnumerable() != nullptr);
    REQUIRE(fs.AsWritable() != nullptr);
    REQUIRE(fs.AsStat() != nullptr);
    REQUIRE(fs.AsWatchable() != nullptr);

    // A router advertises no capabilities of its own.
    VirtualFileSystem vfs;
    CHECK(vfs.AsEnumerable() == nullptr);
    CHECK(vfs.AsWritable() == nullptr);
}

TEST_CASE("vfs: writable + enumerable round-trip")
{
    NativeFileSystem native(u8".", DefaultAllocator());
    IWritableFileSystem* w = native.AsWritable();
    IEnumerableFileSystem* e = native.AsEnumerable();
    REQUIRE(w != nullptr);
    REQUIRE(e != nullptr);

    // Save creates intermediate directories.
    const byte payload[] = {byte{1}, byte{2}, byte{3}, byte{4}};
    REQUIRE(
        w->Save(u8"scratch_vfs_dir/sub/blob.bin", Span<const byte>{payload, ArrayCount(payload)})
            .IsOk());
    CHECK(native.Exists(u8"scratch_vfs_dir/sub/blob.bin"));

    // Enumerate the subfolder; the blob is listed and is not a directory.
    Array<DirEntry> entries;
    REQUIRE(e->Enumerate(u8"scratch_vfs_dir/sub", entries).IsOk());
    bool foundBlob = false;
    for (const DirEntry& entry : entries)
    {
        if (entry.name == u8"blob.bin")
        {
            foundBlob = true;
            CHECK_FALSE(entry.isDirectory);
        }
    }
    CHECK(foundBlob);

    // Enumerate the parent; "sub" is listed as a directory.
    Array<DirEntry> parent;
    REQUIRE(e->Enumerate(u8"scratch_vfs_dir", parent).IsOk());
    bool foundSub = false;
    for (const DirEntry& entry : parent)
    {
        if (entry.name == u8"sub")
        {
            foundSub = true;
            CHECK(entry.isDirectory);
        }
    }
    CHECK(foundSub);

    // Enumerate of a missing folder fails.
    Array<DirEntry> missing;
    CHECK_FALSE(e->Enumerate(u8"scratch_vfs_dir/nope", missing).IsOk());

    // Cleanup.
    CHECK(w->Delete(u8"scratch_vfs_dir/sub/blob.bin").IsOk());
    CHECK(RemoveDirectory(u8"scratch_vfs_dir/sub"));
    CHECK(RemoveDirectory(u8"scratch_vfs_dir"));
}

TEST_CASE("vfs: CreateDirectory persists an EMPTY directory (empty content group survives a rescan)")
{
    NativeFileSystem native(u8".", DefaultAllocator());
    IWritableFileSystem* w = native.AsWritable();
    IEnumerableFileSystem* e = native.AsEnumerable();
    REQUIRE(w != nullptr);
    REQUIRE(e != nullptr);

    // An empty directory with a missing ancestor and no file under it (the empty-group case, which
    // Save-driven parent creation never reaches).
    REQUIRE(w->CreateDirectory(u8"scratch_vfs_empty/group").IsOk());

    // The parent lists "group" as a directory, so the content scanner would rebuild the group on
    // reopen even though it holds no instances.
    Array<DirEntry> parent;
    REQUIRE(e->Enumerate(u8"scratch_vfs_empty", parent).IsOk());
    bool foundGroup = false;
    for (const DirEntry& entry : parent)
    {
        if (entry.name == u8"group")
        {
            foundGroup = true;
            CHECK(entry.isDirectory);
        }
    }
    CHECK(foundGroup);

    // The empty directory itself enumerates successfully, with no entries.
    Array<DirEntry> inside;
    CHECK(e->Enumerate(u8"scratch_vfs_empty/group", inside).IsOk());
    CHECK(inside.IsEmpty());

    // Cleanup (innermost first).
    CHECK(RemoveDirectory(u8"scratch_vfs_empty/group"));
    CHECK(RemoveDirectory(u8"scratch_vfs_empty"));
}

TEST_CASE("vfs: NativeFileSystem stat reports size + modified time")
{
    NativeFileSystem native(u8".", DefaultAllocator());
    IWritableFileSystem* w = native.AsWritable();
    IStatFileSystem* st = native.AsStat();
    REQUIRE(w != nullptr);
    REQUIRE(st != nullptr);

    const byte payload[5] = {byte{1}, byte{2}, byte{3}, byte{4}, byte{5}};
    REQUIRE(w->Save(u8"vfs_stat_test.bin", Span<const byte>(payload, 5)).IsOk());

    FileStatInfo info;
    REQUIRE(st->Stat(u8"vfs_stat_test.bin", info));
    CHECK(info.size == 5u);
    CHECK(info.modifiedTime > 0); // a plausible wall-clock epoch time

    // Rewriting changes the size; mtime moves monotonically (>=, same-second writes allowed).
    const i64 firstTime = info.modifiedTime;
    REQUIRE(w->Save(u8"vfs_stat_test.bin", Span<const byte>(payload, 3)).IsOk());
    REQUIRE(st->Stat(u8"vfs_stat_test.bin", info));
    CHECK(info.size == 3u);
    CHECK(info.modifiedTime >= firstTime);

    // Missing files and directories are not regular files.
    CHECK_FALSE(st->Stat(u8"vfs_stat_missing.bin", info));
    CHECK_FALSE(st->Stat(u8"", info));

    REQUIRE(w->Delete(u8"vfs_stat_test.bin").IsOk());
}

// Each write through the mount names the path it touched, after the fact: what lets a watcher of
// the folder tell its own process's writes from someone else's.
TEST_CASE("vfs: NativeFileSystem names every path a write touched")
{
    const StringView scratch = u8"vfs_written_scratch";
    RemoveDirectoryRecursive(scratch);
    CreateDirectories(scratch);
    {
        NativeFileSystem fs(scratch, DefaultAllocator());
        Array<String> heard;
        i64 sizeWhenHeard = -1;
        fs.OnWritten = [&](StringView path)
        {
            heard.PushBack(String(path));
            // Told once the file is as it stays: a stat then sees the whole of it.
            FileStatInfo info;
            if (path == StringView(u8"a/one.txt") && fs.Stat(path, info))
            {
                sizeWhenHeard = static_cast<i64>(info.size);
            }
        };

        const byte payload[3] = {byte{1}, byte{2}, byte{3}};
        REQUIRE(fs.Save(u8"a/one.txt", Span<const byte>(payload, 3)).IsOk());
        CHECK(sizeWhenHeard == 3);
        REQUIRE(fs.Move(u8"a/one.txt", u8"b/two.txt").IsOk());
        REQUIRE(fs.Delete(u8"b/two.txt").IsOk());
        REQUIRE(fs.CreateDirectory(u8"c").IsOk());
        REQUIRE(fs.DeleteDirectory(u8"c").IsOk());
        const StringView expected[] = {u8"a/one.txt", u8"a/one.txt", u8"b/two.txt", u8"b/two.txt", u8"c", u8"c"};
        REQUIRE(heard.Size() == 6);
        for (usize i = 0; i < 6; ++i)
        {
            CHECK(heard[i].AsView() == expected[i]);
        }

        // A delete of nothing touches nothing, and says nothing.
        CHECK_FALSE(fs.Delete(u8"nope.txt").IsOk());
        CHECK(heard.Size() == 6);
    }
    RemoveDirectoryRecursive(scratch);
}

TEST_CASE("vfs: NativeFileSystem change source detects adds, edits, and removals")
{
    const StringView dir = u8"scratch_vfs_watch_dir";
    NativeFileSystem cleaner(dir, DefaultAllocator());
    {
        Array<DirEntry> entries;
        if (cleaner.AsEnumerable()->Enumerate(u8"sub", entries).IsOk())
        {
            for (const DirEntry& e : entries)
            {
                (void)cleaner.AsWritable()->Delete(PathJoin(u8"sub", e.name.AsView()).AsView());
            }
        }
        entries.Clear();
        if (cleaner.AsEnumerable()->Enumerate(u8"", entries).IsOk())
        {
            for (const DirEntry& e : entries)
            {
                if (!e.isDirectory)
                {
                    (void)cleaner.AsWritable()->Delete(e.name.AsView());
                }
            }
        }
    }
    (void)CreateDirectory(dir);

    NativeFileSystem fs(dir, DefaultAllocator());
    IWatchableFileSystem* watchable = fs.AsWatchable();
    REQUIRE(watchable != nullptr);
    IChangeSource* source = watchable->ChangeSource();
    REQUIRE(source != nullptr);

    // A pre-existing file is part of the baseline, not a change.
    const byte a[2] = {byte{1}, byte{2}};
    REQUIRE(fs.AsWritable()->Save(u8"before.bin", Span<const byte>(a, 2)).IsOk());
    source->Track(u8"");

    Array<String> changed;
    CHECK_FALSE(source->Poll(changed));
    CHECK(changed.IsEmpty());

    // An added file (here inside a subdirectory) is reported once, then goes quiet.
    REQUIRE(fs.AsWritable()->Save(u8"sub/new.bin", Span<const byte>(a, 2)).IsOk());
    CHECK(source->Poll(changed));
    REQUIRE(changed.Size() == 1u);
    CHECK(changed[0] == StringView(u8"sub/new.bin"));
    changed.Clear();
    CHECK_FALSE(source->Poll(changed));

    // Content edit (different size, so the stat diff can't false-negative on same-second mtime).
    const byte b[5] = {byte{1}, byte{2}, byte{3}, byte{4}, byte{5}};
    REQUIRE(fs.AsWritable()->Save(u8"before.bin", Span<const byte>(b, 5)).IsOk());
    changed.Clear();
    CHECK(source->Poll(changed));
    REQUIRE(changed.Size() == 1u);
    CHECK(changed[0] == StringView(u8"before.bin"));

    // Removal is reported.
    REQUIRE(fs.AsWritable()->Delete(u8"sub/new.bin").IsOk());
    changed.Clear();
    CHECK(source->Poll(changed));
    REQUIRE(changed.Size() == 1u);
    CHECK(changed[0] == StringView(u8"sub/new.bin"));

    // Untrack: edits go unreported.
    source->Untrack(u8"");
    REQUIRE(fs.AsWritable()->Save(u8"before.bin", Span<const byte>(a, 2)).IsOk());
    changed.Clear();
    CHECK_FALSE(source->Poll(changed));

    (void)fs.AsWritable()->Delete(u8"before.bin");
    (void)RemoveDirectory(PathJoin(dir, u8"sub"));
    (void)RemoveDirectory(dir);
}

// A folder the mount's change source is told to skip is not walked, a linked one included: what
// changes there is no change. Skipped after the baseline, the files it knew are reported removed
// once, and are quiet after.
TEST_CASE("vfs: a change source passes by the folders it is told to skip")
{
    const StringView dir = u8"scratch_vfs_watch_skip";
    (void)RemoveDirectoryRecursive(dir);
    const String sources = PathJoin(dir, u8"Sources");
    const String code = PathJoin(dir, u8"Code");
    REQUIRE(CreateDirectories(PathJoin(code.AsView(), u8"obj").AsView()));
    REQUIRE(CreateDirectories(sources.AsView()));
    NativeFileSystem fs(sources.AsView(), DefaultAllocator());
    fs.Link(u8"Code", code.AsView());
    const byte a[2] = {byte{1}, byte{2}};
    REQUIRE(fs.AsWritable()->Save(u8"Code/obj/Known.cs", Span<const byte>(a, 2)).IsOk());

    IChangeSource* source = fs.ChangeSource();
    REQUIRE(source != nullptr);
    source->Track(u8"");
    fs.SetChangeSkip([](StringView folder) { return folder == StringView(u8"Code/obj"); });
    Array<String> changed;
    CHECK(source->Poll(changed));
    REQUIRE(changed.Size() == 1u);
    CHECK(changed[0] == StringView(u8"Code/obj/Known.cs"));

    changed.Clear();
    REQUIRE(fs.AsWritable()->Save(u8"Code/obj/Generated.cs", Span<const byte>(a, 2)).IsOk());
    REQUIRE(fs.AsWritable()->Save(u8"Code/Player.cs", Span<const byte>(a, 2)).IsOk());
    CHECK(source->Poll(changed));
    REQUIRE(changed.Size() == 1u);
    CHECK(changed[0] == StringView(u8"Code/Player.cs"));
    changed.Clear();
    CHECK_FALSE(source->Poll(changed));
    (void)RemoveDirectoryRecursive(dir);
}

// --- SourcePath (foundation.vfs:source_path) ---------------------------------------------

TEST_CASE("vfs.sourcePath: normalization table")
{
    // Backslashes heal, duplicate slashes and '.' segments collapse, trailing slash drops.
    CHECK(SourcePath(u8"Fonts\\Roboto.ttf").View() == u8"Fonts/Roboto.ttf");
    CHECK(SourcePath(u8"Fonts//Sub///Roboto.ttf").View() == u8"Fonts/Sub/Roboto.ttf");
    CHECK(SourcePath(u8"./Fonts/./Roboto.ttf").View() == u8"Fonts/Roboto.ttf");
    CHECK(SourcePath(u8"Fonts/Roboto.ttf/").View() == u8"Fonts/Roboto.ttf");
    CHECK(SourcePath(u8"Roboto.ttf").View() == u8"Roboto.ttf");
    CHECK(SourcePath(u8"").IsEmpty());

    // Contract violations normalize to empty: a missing reference, never a wrong one.
    CHECK(SourcePath(u8"/abs/path.ttf").IsEmpty());          // absolute
    CHECK(SourcePath(u8"\\abs\\path.ttf").IsEmpty());        // absolute (backslash)
    CHECK(SourcePath(u8"../escape.ttf").IsEmpty());          // escapes the mount
    CHECK(SourcePath(u8"Fonts/../../up.ttf").IsEmpty());     // buried escape
    CHECK(SourcePath(u8"c:/windows/f.ttf").IsEmpty());       // volume
    CHECK(SourcePath(u8"file://x/f.ttf").IsEmpty());         // scheme
}

TEST_CASE("vfs.sourcePath: accessors")
{
    const SourcePath p(u8"Fonts/Sub/Roboto-Regular.TTF");
    CHECK(p.FileName() == u8"Roboto-Regular.TTF");
    CHECK(p.Stem() == u8"Roboto-Regular");
    CHECK(p.Extension().AsView() == u8"ttf"); // lowercased
    CHECK(p.Directory() == u8"Fonts/Sub");

    const SourcePath flat(u8"Roboto.ttf");
    CHECK(flat.Directory() == u8"");
    CHECK(flat.FileName() == u8"Roboto.ttf");

    const SourcePath noExt(u8"Fonts/README");
    CHECK(noExt.Extension().IsEmpty());
    CHECK(noExt.Stem() == u8"README");

    // Comparison is case-sensitive everywhere (one rule; a lint catches case bugs).
    CHECK(SourcePath(u8"a.ttf") != SourcePath(u8"A.ttf"));
    CHECK(SourcePath(u8"A.ttf") < SourcePath(u8"a.ttf"));
    CHECK(SourcePath(u8"a/b.ttf") == SourcePath(u8"a\\b.ttf"));
}

TEST_CASE("vfs.sourcePath: wire shape is String-compatible (existing data loads)")
{
    // Write a plain String field and read it back as a SourcePath, as an existing .xasset or
    // .rasset does on load. Windows-authored separators are fixed on read.
    MemoryStream stream;
    {
        BinarySerializer ar(stream, SerializeMode::Write);
        String legacy(u8"Fonts\\Roboto.ttf");
        Serialize(ar, "fileName", legacy);
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    {
        BinarySerializer ar(stream, SerializeMode::Read);
        SourcePath upgraded;
        Serialize(ar, "fileName", upgraded);
        CHECK(upgraded.View() == u8"Fonts/Roboto.ttf");
    }

    // And the reverse: a SourcePath field reads back as a String unchanged.
    MemoryStream reverse;
    {
        BinarySerializer ar(reverse, SerializeMode::Write);
        SourcePath path(u8"Fonts/Roboto.ttf");
        Serialize(ar, "fileName", path);
    }
    (void)reverse.Seek(0, SeekOrigin::Begin);
    {
        BinarySerializer ar(reverse, SerializeMode::Read);
        String back;
        Serialize(ar, "fileName", back);
        CHECK(back.AsView() == u8"Fonts/Roboto.ttf");
    }
}

TEST_CASE("vfs: data-root discovery via the .dataroot marker")
{
    const StringView base = u8"scratch_dataroot_test";
    const String dataDir = PathJoin(base, u8"Data");
    REQUIRE(CreateDirectories(dataDir.AsView()));
    const String marker = PathJoin(dataDir.AsView(), kDataRootMarker);
    const byte one[] = {byte{'1'}};
    REQUIRE(WriteFile(marker.AsView(), Span<const byte>{one, 1}).IsOk());

    // IsDataRoot: true for the marked dir, false for its parent (no marker).
    CHECK(IsDataRoot(dataDir.AsView()));
    CHECK_FALSE(IsDataRoot(base));

    // FindDataRootFrom returns <ancestor>/Data, walking up from a deeper start.
    CHECK(FindDataRootFrom(base) == dataDir);
    const String deep = PathJoin(PathJoin(base, u8"sub").AsView(), u8"deep");
    CHECK(FindDataRootFrom(deep.AsView()) == dataDir);
    // No Data/.dataroot anywhere up the chain: empty.
    CHECK(FindDataRootFrom(u8"scratch_dataroot_absent").IsEmpty());

    // DataPath joins; an empty root passes the relative through unchanged.
    CHECK(DataPath(dataDir.AsView(), u8"Assets/x.ttf") ==
          PathJoin(dataDir.AsView(), u8"Assets/x.ttf"));
    CHECK(DataPath(u8"", u8"Assets/x.ttf") == String(u8"Assets/x.ttf"));

    // ResolveDataRoot: a valid override wins verbatim; an override without the marker is
    // refused (empty, logged) rather than silently used; no override means the discovery walk.
    CHECK(ResolveDataRoot(dataDir.AsView()) == dataDir);
    CHECK(ResolveDataRoot(base).IsEmpty());
    CHECK(ResolveDataRoot(u8"scratch_dataroot_absent").IsEmpty());
    // The test binary lives under Bin/ in the source tree: the walk finds the repo's Data/.
    const String discovered = ResolveDataRoot(u8"");
    CHECK_FALSE(discovered.IsEmpty());
    CHECK(IsDataRoot(discovered.AsView()));
    CHECK(discovered == FindDataRoot());

    // DataRootFromArguments: both spellings, absent, and a dangling flag.
    {
        const char* two[] = {"app", "--data-root", "some/Data"};
        CHECK(DataRootFromArguments(3, const_cast<char**>(two)) == String(u8"some/Data"));
        const char* eq[] = {"app", "--vk", "--data-root=other/Data"};
        CHECK(DataRootFromArguments(3, const_cast<char**>(eq)) == String(u8"other/Data"));
        const char* none[] = {"app", "--vk"};
        CHECK(DataRootFromArguments(2, const_cast<char**>(none)).IsEmpty());
        const char* dangling[] = {"app", "--data-root"};
        CHECK(DataRootFromArguments(2, const_cast<char**>(dangling)).IsEmpty());
        CHECK(DataRootFromArguments(0, nullptr).IsEmpty());
        // The entry-point form composes the two.
        const char* full[] = {"app", "--data-root", "scratch_dataroot_test/Data"};
        CHECK(ResolveDataRoot(3, const_cast<char**>(full)) == dataDir);
    }

    // Remove the scratch files; ignore failure (the temp dir is discarded regardless).
    NativeFileSystem scratch(base, DefaultAllocator());
    if (IWritableFileSystem* w = scratch.AsWritable())
    {
        (void)w->Delete(u8"Data/.dataroot");
    }
    (void)RemoveDirectory(dataDir.AsView());
    (void)RemoveDirectory(base);
}

TEST_CASE("vfs: a save replaces the file whole; a reader that had it open keeps the old bytes")
{
    const StringView dir = u8"scratch_vfs_atomic_save";
    (void)RemoveDirectoryRecursive(dir);
    NativeFileSystem native(dir, DefaultAllocator());
    const byte before[] = {byte{1}, byte{2}, byte{3}, byte{4}};
    const byte after[] = {byte{9}};
    REQUIRE(native.Save(u8"a.bin", Span<const byte>{before, 4}).IsOk());

    // A save truncating in place would leave this reader looking at the new bytes, or at nothing
    // (a crash between the truncate and the write leaves the file empty). A replacing save leaves
    // the reader the file it opened.
    UniquePtr<IStream> reader = native.Open(u8"a.bin", FileMode::Read);
    REQUIRE(reader);
    REQUIRE(native.Save(u8"a.bin", Span<const byte>{after, 1}).IsOk());
    byte held[4] = {};
    CHECK(reader->Read(held, 4) == 4);
    CHECK(held[3] == byte{4});
    reader.Reset();

    Result<Array<byte>> now = ReadFile(u8"scratch_vfs_atomic_save/a.bin");
    REQUIRE(now.HasValue());
    REQUIRE(now.Value().Size() == 1);
    CHECK(now.Value()[0] == byte{9});
    (void)RemoveDirectoryRecursive(dir);
}

// A mapped top-level folder: a project's Code/ read through its Sources/ mount. A path starting
// with the name resolves under the other folder; listing the root shows the mapped folder in place
// of a folder of the same name under the root; a watch sweeps into it.
TEST_CASE("vfs: NativeFileSystem maps one top-level folder to another on disk")
{
    const StringView sources = u8"scratch_vfs_map/Sources";
    const StringView code = u8"scratch_vfs_map/Code";
    REQUIRE(foundation::core::CreateDirectory(u8"scratch_vfs_map"));
    NativeFileSystem disk(u8".", DefaultAllocator());
    const byte art[] = {byte{1}};
    const byte script[] = {byte{2}, byte{3}};
    const byte hidden[] = {byte{9}};
    REQUIRE(disk.Save(u8"scratch_vfs_map/Sources/Models/a.bin", Span<const byte>{art, 1}).IsOk());
    REQUIRE(disk.Save(u8"scratch_vfs_map/Code/Weapon.cs", Span<const byte>{script, 2}).IsOk());
    REQUIRE(disk.Save(u8"scratch_vfs_map/Sources/Code/Old.cs", Span<const byte>{hidden, 1}).IsOk());

    NativeFileSystem project(sources, DefaultAllocator());
    project.Link(u8"Code", code);
    CHECK(project.Exists(u8"Models/a.bin"));
    CHECK(project.Exists(u8"Code/Weapon.cs"));
    CHECK_FALSE(project.Exists(u8"Code/Old.cs")); // the folder of that name under Sources/ is hidden
    CHECK(project.FullPath(u8"Code/Weapon.cs") == PathJoin(code, u8"Weapon.cs"));
    CHECK(project.FullPath(u8"Codex/x.cs") == PathJoin(sources, u8"Codex/x.cs")); // a longer name is not it

    // Writes land in the mapped folder.
    REQUIRE(project.Save(u8"Code/Enemies/Enemy.cs", Span<const byte>{script, 2}).IsOk());
    CHECK(disk.Exists(u8"scratch_vfs_map/Code/Enemies/Enemy.cs"));

    // The root lists Code once, and it is the mapped one.
    Array<DirEntry> top;
    REQUIRE(project.Enumerate(u8"", top).IsOk());
    usize codes = 0;
    for (const DirEntry& entry : top)
        codes += entry.name == StringView(u8"Code") ? 1u : 0u;
    CHECK(codes == 1u);
    Array<DirEntry> inCode;
    REQUIRE(project.Enumerate(u8"Code", inCode).IsOk());
    bool hasWeapon = false;
    for (const DirEntry& entry : inCode)
        hasWeapon = hasWeapon || entry.name == StringView(u8"Weapon.cs");
    CHECK(hasWeapon);

    // A watch of the root sees a file added under the mapped folder.
    IChangeSource* changes = project.ChangeSource();
    REQUIRE(changes != nullptr);
    changes->Track(u8"");
    REQUIRE(disk.Save(u8"scratch_vfs_map/Code/New.cs", Span<const byte>{script, 2}).IsOk());
    Array<String> changed;
    (void)changes->Poll(changed);
    bool sawNew = false;
    for (const String& path : changed)
        sawNew = sawNew || path == StringView(u8"Code/New.cs");
    CHECK(sawNew);

    const StringView files[] = {StringView(u8"scratch_vfs_map/Sources/Models/a.bin"), StringView(u8"scratch_vfs_map/Code/Weapon.cs"),
                                  StringView(u8"scratch_vfs_map/Sources/Code/Old.cs"), StringView(u8"scratch_vfs_map/Code/Enemies/Enemy.cs"),
                                  StringView(u8"scratch_vfs_map/Code/New.cs")};
    for (const StringView file : files)
        (void)disk.Delete(file);
    const StringView folders[] = {StringView(u8"scratch_vfs_map/Sources/Models"), StringView(u8"scratch_vfs_map/Sources/Code"),
                                    StringView(u8"scratch_vfs_map/Code/Enemies"), StringView(u8"scratch_vfs_map/Sources"),
                                    StringView(u8"scratch_vfs_map/Code"), StringView(u8"scratch_vfs_map")};
    for (const StringView folder : folders)
        (void)RemoveDirectory(folder);
}

namespace
{
    // A folder of files on disk for the layer tests: `files` written with one byte each.
    void WriteTree(StringView root, std::initializer_list<StringView> files)
    {
        NativeFileSystem disk(root, DefaultAllocator());
        const byte one[] = {byte{1}};
        for (const StringView file : files)
            REQUIRE(disk.Save(file, Span<const byte>{one, 1}).IsOk());
    }

    [[nodiscard]] bool Lists(LayeredFileSystem& fs, StringView folder, StringView name)
    {
        Array<DirEntry> entries;
        if (!fs.Enumerate(folder, entries).IsOk())
            return false;
        usize count = 0;
        for (const DirEntry& entry : entries)
            count += entry.name == name ? 1u : 0u;
        return count == 1u;
    }
}

TEST_CASE("vfs: a layer's files are read at their paths in the base, and leave with it")
{
    (void)RemoveDirectoryRecursive(u8"scratch_vfs_layers");
    WriteTree(u8"scratch_vfs_layers/Data", {u8"Engine/Shaders/forward.hlsl", u8"Editor/Code/xml.xml"});
    WriteTree(u8"scratch_vfs_layers/Lamp/Data", {u8"Engine/Shaders/lamp.hlsl", u8"Editor/Lamp/Page.xml"});

    LayeredFileSystem data(MakeUnique<NativeFileSystem>(DefaultAllocator(), u8"scratch_vfs_layers/Data", DefaultAllocator()),
                           u8"the data root", DefaultAllocator());
    CHECK_FALSE(data.Exists(u8"Engine/Shaders/lamp.hlsl"));
    REQUIRE(data.AddLayer(u8"lamp", MakeUnique<NativeFileSystem>(DefaultAllocator(), u8"scratch_vfs_layers/Lamp/Data",
                                                                 DefaultAllocator())).IsOk());
    CHECK(data.HasLayer(u8"lamp"));
    CHECK(data.Exists(u8"Engine/Shaders/lamp.hlsl"));
    CHECK(data.Exists(u8"Engine/Shaders/forward.hlsl"));
    CHECK(static_cast<bool>(data.Open(u8"Editor/Lamp/Page.xml", FileMode::Read)));
    FileStatInfo info;
    CHECK(data.Stat(u8"Engine/Shaders/lamp.hlsl", info));
    CHECK(info.size == 1u);

    // A folder both hold is listed once, with the files of each.
    CHECK(Lists(data, u8"", u8"Engine"));
    CHECK(Lists(data, u8"Engine/Shaders", u8"forward.hlsl"));
    CHECK(Lists(data, u8"Engine/Shaders", u8"lamp.hlsl"));
    CHECK(Lists(data, u8"Editor", u8"Lamp"));

    // A write lands where the path is held; a new file goes to the base.
    const byte two[] = {byte{2}, byte{2}};
    REQUIRE(data.Save(u8"Editor/Lamp/Page.xml", Span<const byte>{two, 2}).IsOk());
    CHECK(FileExists(u8"scratch_vfs_layers/Lamp/Data/Editor/Lamp/Page.xml"));
    CHECK_FALSE(FileExists(u8"scratch_vfs_layers/Data/Editor/Lamp/Page.xml"));
    REQUIRE(data.Save(u8"Editor/new.xml", Span<const byte>{two, 2}).IsOk());
    CHECK(FileExists(u8"scratch_vfs_layers/Data/Editor/new.xml"));

    CHECK(data.RemoveLayer(u8"lamp"));
    CHECK_FALSE(data.RemoveLayer(u8"lamp"));
    CHECK_FALSE(data.Exists(u8"Engine/Shaders/lamp.hlsl"));
    CHECK_FALSE(Lists(data, u8"Editor", u8"Lamp"));
    CHECK(data.Exists(u8"Engine/Shaders/forward.hlsl"));

    (void)RemoveDirectoryRecursive(u8"scratch_vfs_layers");
}

TEST_CASE("vfs: a layer holding a path already held is refused, naming both")
{
    (void)RemoveDirectoryRecursive(u8"scratch_vfs_clash");
    WriteTree(u8"scratch_vfs_clash/Data", {u8"Engine/Shaders/forward.hlsl"});
    WriteTree(u8"scratch_vfs_clash/Lamp", {u8"Engine/Shaders/lamp.hlsl"});
    WriteTree(u8"scratch_vfs_clash/Torch", {u8"Engine/Shaders/lamp.hlsl"});
    WriteTree(u8"scratch_vfs_clash/Bad", {u8"Engine/Shaders/forward.hlsl"});
    const auto mount = [](StringView dir) { return MakeUnique<NativeFileSystem>(DefaultAllocator(), dir, DefaultAllocator()); };

    LayeredFileSystem data(mount(u8"scratch_vfs_clash/Data"), u8"the data root", DefaultAllocator());
    REQUIRE(data.AddLayer(u8"lamp", mount(u8"scratch_vfs_clash/Lamp")).IsOk());

    String refusal;
    const Status torch = data.AddLayer(u8"torch", mount(u8"scratch_vfs_clash/Torch"), &refusal);
    CHECK(torch.Code() == ErrorCode::AlreadyExists);
    CHECK(refusal == StringView(u8"'Engine/Shaders/lamp.hlsl' is in both torch and lamp"));
    CHECK_FALSE(data.HasLayer(u8"torch"));

    const Status bad = data.AddLayer(u8"bad", mount(u8"scratch_vfs_clash/Bad"), &refusal);
    CHECK(bad.Code() == ErrorCode::AlreadyExists);
    CHECK(refusal == StringView(u8"'Engine/Shaders/forward.hlsl' is in both bad and the data root"));

    // A second layer of a name already laid is refused too.
    CHECK(data.AddLayer(u8"lamp", mount(u8"scratch_vfs_clash/Torch"), &refusal).Code() == ErrorCode::InvalidArgument);
    CHECK(data.LayerCount() == 1u);

    (void)RemoveDirectoryRecursive(u8"scratch_vfs_clash");
}

TEST_CASE("vfs: a layered mount's watch sees a change in a layer, one laid after the watch began included")
{
    (void)RemoveDirectoryRecursive(u8"scratch_vfs_watch");
    WriteTree(u8"scratch_vfs_watch/Data", {u8"Engine/Shaders/forward.hlsl"});
    WriteTree(u8"scratch_vfs_watch/Lamp", {u8"Engine/Shaders/lamp.hlsl"});

    LayeredFileSystem data(MakeUnique<NativeFileSystem>(DefaultAllocator(), u8"scratch_vfs_watch/Data", DefaultAllocator()),
                           u8"the data root", DefaultAllocator());
    IChangeSource* changes = data.ChangeSource();
    REQUIRE(changes != nullptr);
    changes->Track(u8"Engine/Shaders");
    REQUIRE(data.AddLayer(u8"lamp", MakeUnique<NativeFileSystem>(DefaultAllocator(), u8"scratch_vfs_watch/Lamp",
                                                                 DefaultAllocator())).IsOk());
    Array<String> changed;
    CHECK_FALSE(changes->Poll(changed)); // what was there when it was laid is no change

    WriteTree(u8"scratch_vfs_watch/Lamp", {u8"Engine/Shaders/lamp_extra.hlsl"});
    REQUIRE(changes->Poll(changed));
    bool sawExtra = false;
    for (const String& path : changed)
        sawExtra = sawExtra || path == StringView(u8"Engine/Shaders/lamp_extra.hlsl");
    CHECK(sawExtra);

    (void)RemoveDirectoryRecursive(u8"scratch_vfs_watch");
}

// A plugin's content is linked into a project's sources at Plugins/<id>: the mount reads, lists,
// writes and renames through the link as through its own folders, shows Plugins though nothing is on
// disk for it, and forgets the link's files when it is taken away.
TEST_CASE("vfs: a link at a nested path is read, listed, written and renamed through, and leaves with Unlink")
{
    (void)RemoveDirectoryRecursive(u8"scratch_vfs_link");
    WriteTree(u8"scratch_vfs_link/Sources", {u8"Models/a.bin"});
    WriteTree(u8"scratch_vfs_link/Lamp/Content", {u8"Shades/red.xasset"});

    NativeFileSystem sources(u8"scratch_vfs_link/Sources", DefaultAllocator());
    sources.Link(u8"Plugins/lamp", u8"scratch_vfs_link/Lamp/Content");
    CHECK(sources.Exists(u8"Plugins"));
    CHECK(sources.Exists(u8"Plugins/lamp"));
    CHECK(sources.Exists(u8"Plugins/lamp/Shades/red.xasset"));
    CHECK(static_cast<bool>(sources.Open(u8"Plugins/lamp/Shades/red.xasset", FileMode::Read)));

    Array<DirEntry> top;
    REQUIRE(sources.Enumerate(u8"", top).IsOk());
    usize plugins = 0;
    for (const DirEntry& entry : top)
        plugins += entry.name == StringView(u8"Plugins") && entry.isDirectory ? 1u : 0u;
    CHECK(plugins == 1u);
    Array<DirEntry> links;
    REQUIRE(sources.Enumerate(u8"Plugins", links).IsOk()); // nothing on disk for Plugins itself
    REQUIRE(links.Size() == 1u);
    CHECK(links[0].name == StringView(u8"lamp"));

    // Writes and a rename land in the linked folder.
    const byte two[] = {byte{2}, byte{2}};
    REQUIRE(sources.Save(u8"Plugins/lamp/Shades/blue.xasset", Span<const byte>{two, 2}).IsOk());
    CHECK(FileExists(u8"scratch_vfs_link/Lamp/Content/Shades/blue.xasset"));
    REQUIRE(sources.Move(u8"Plugins/lamp/Shades/blue.xasset", u8"Plugins/lamp/Shades/green.xasset").IsOk());
    CHECK(FileExists(u8"scratch_vfs_link/Lamp/Content/Shades/green.xasset"));
    CHECK_FALSE(FileExists(u8"scratch_vfs_link/Sources/Plugins/lamp/Shades/green.xasset"));

    // The link's own folder and the one above it are the link's, not the mount's.
    CHECK(sources.DeleteDirectory(u8"Plugins/lamp").Code() == ErrorCode::NotSupported);
    CHECK(sources.Move(u8"Plugins", u8"Other").Code() == ErrorCode::NotSupported);
    CHECK(sources.CreateDirectory(u8"Plugins").IsOk()); // there already: nothing to make

    // A watch of the root sees a file added through the link.
    IChangeSource* changes = sources.ChangeSource();
    REQUIRE(changes != nullptr);
    changes->Track(u8"");
    WriteTree(u8"scratch_vfs_link/Lamp/Content", {u8"Shades/new.xasset"});
    Array<String> changed;
    (void)changes->Poll(changed);
    bool sawNew = false;
    for (const String& path : changed)
        sawNew = sawNew || path == StringView(u8"Plugins/lamp/Shades/new.xasset");
    CHECK(sawNew);

    CHECK(sources.Unlink(u8"Plugins/lamp"));
    CHECK_FALSE(sources.Unlink(u8"Plugins/lamp"));
    CHECK_FALSE(sources.Exists(u8"Plugins/lamp/Shades/red.xasset"));
    CHECK_FALSE(sources.Exists(u8"Plugins"));
    CHECK(FileExists(u8"scratch_vfs_link/Lamp/Content/Shades/red.xasset")); // the files stay where they are

    (void)RemoveDirectoryRecursive(u8"scratch_vfs_link");
}

TEST_CASE("vfs: a read-only link refuses every write through it, and reads as any other")
{
    (void)RemoveDirectoryRecursive(u8"scratch_vfs_readonly");
    WriteTree(u8"scratch_vfs_readonly/Sources", {u8"Models/a.bin"});
    WriteTree(u8"scratch_vfs_readonly/Lamp", {u8"red.xasset"});

    NativeFileSystem sources(u8"scratch_vfs_readonly/Sources", DefaultAllocator());
    sources.Link(u8"Plugins/lamp", u8"scratch_vfs_readonly/Lamp", /*readOnly=*/true);
    CHECK(sources.IsReadOnly(u8"Plugins/lamp/red.xasset"));
    CHECK_FALSE(sources.IsReadOnly(u8"Models/a.bin"));
    CHECK(static_cast<bool>(sources.Open(u8"Plugins/lamp/red.xasset", FileMode::Read)));

    const byte two[] = {byte{2}, byte{2}};
    CHECK(sources.Save(u8"Plugins/lamp/red.xasset", Span<const byte>{two, 2}).Code() == ErrorCode::ReadOnly);
    CHECK(sources.Save(u8"Plugins/lamp/blue.xasset", Span<const byte>{two, 2}).Code() == ErrorCode::ReadOnly);
    CHECK(sources.Delete(u8"Plugins/lamp/red.xasset").Code() == ErrorCode::ReadOnly);
    CHECK(sources.Move(u8"Plugins/lamp/red.xasset", u8"Models/red.xasset").Code() == ErrorCode::ReadOnly);
    CHECK(sources.Move(u8"Models/a.bin", u8"Plugins/lamp/a.bin").Code() == ErrorCode::ReadOnly);
    CHECK(sources.CreateDirectory(u8"Plugins/lamp/More").Code() == ErrorCode::ReadOnly);
    CHECK_FALSE(FileExists(u8"scratch_vfs_readonly/Lamp/blue.xasset"));
    CHECK(FileExists(u8"scratch_vfs_readonly/Lamp/red.xasset"));
    CHECK(FileExists(u8"scratch_vfs_readonly/Sources/Models/a.bin"));

    // The rest of the mount writes as before.
    CHECK(sources.Save(u8"Models/b.bin", Span<const byte>{two, 2}).IsOk());

    (void)RemoveDirectoryRecursive(u8"scratch_vfs_readonly");
}
