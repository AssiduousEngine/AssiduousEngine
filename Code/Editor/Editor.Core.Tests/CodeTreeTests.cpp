// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The project's code folders as a tree (CodeTree): what is listed and in what order, and how it
// follows the files a sweep found changed.

#include <doctest/doctest.h>
#include <initializer_list>
#include "Core/Prelude.h"

import foundation.core;
import editor.project;

using namespace foundation::core;
using namespace editor;

namespace
{
    constexpr StringView kRoot = u8"scratch_editor_code_tree";

    void Write(StringView path)
    {
        const String full = PathJoin(kRoot, path);
        REQUIRE(CreateDirectories(PathParent(full.AsView())));
        const StringView text = u8"x";
        REQUIRE(WriteFile(full.AsView(), Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size())).IsOk());
    }

    Array<String> Names(const CodeEntry& folder)
    {
        Array<String> names;
        for (const UniquePtr<CodeEntry>& child : folder.children)
            names.PushBack(child->name);
        return names;
    }

    bool NamesAre(const CodeEntry& folder, std::initializer_list<StringView> expected)
    {
        const Array<String> names = Names(folder);
        if (names.Size() != expected.size())
            return false;
        usize i = 0;
        for (const StringView name : expected)
            if (names[i++].AsView() != name)
                return false;
        return true;
    }
}

// Code/ is listed folders first, each by name, without a language's build output or anything
// hidden; Plugins/ is no tree while the project has no such folder.
TEST_CASE("editor-project: the code tree lists Code folders first, without build output or hidden names")
{
    (void)RemoveDirectoryRecursive(kRoot);
    Write(u8"Code/Enemies/Boss.luau");
    Write(u8"Code/Enemies/Grunt.luau");
    Write(u8"Code/Enemies/obj/Generated.cs");
    Write(u8"Code/.vscode/settings.json");
    Write(u8"Code/.luaurc");
    Write(u8"Code/README.md");
    Write(u8"Code/aardvark.txt");
    const String obj(u8"obj");
    const Span<const String> buildOutput{&obj, 1};

    CodeTree tree(kRoot, DefaultAllocator());
    tree.Load(buildOutput);
    CHECK(tree.Root(u8"Plugins") == nullptr);
    const CodeEntry* code = tree.Root(u8"Code");
    REQUIRE(code != nullptr);
    CHECK(NamesAre(*code, {u8"Enemies", u8"aardvark.txt", u8"README.md"}));
    const CodeEntry* enemies = tree.Find(u8"Code/Enemies");
    REQUIRE(enemies != nullptr);
    CHECK(enemies->isFolder);
    CHECK(enemies->path.AsView() == StringView(u8"Code/Enemies"));
    CHECK(NamesAre(*enemies, {u8"Boss.luau", u8"Grunt.luau"}));
    CHECK(tree.Find(u8"Code/Enemies/Boss.luau")->parent == enemies);
    CHECK(tree.Find(u8"Code/Enemies/obj/Generated.cs") == nullptr);
    (void)RemoveDirectoryRecursive(kRoot);
}

// What a sweep found is applied: a file in a new folder brings the folder, Plugins/ appears with its
// first file, a file gone goes, and a folder gone from disk goes with its files. A path passed by,
// outside the code folders, or none, changes nothing.
TEST_CASE("editor-project: the code tree follows what a sweep found")
{
    (void)RemoveDirectoryRecursive(kRoot);
    Write(u8"Code/Enemies/Boss.luau");
    Write(u8"Code/Enemies/Grunt.luau");
    Write(u8"Code/README.md");
    const String obj(u8"obj");
    const Span<const String> buildOutput{&obj, 1};
    CodeTree tree(kRoot, DefaultAllocator());
    tree.Load(buildOutput);
    u64 version = tree.Version();

    Write(u8"Code/Ui/Hud.luau");
    Write(u8"Plugins/Weather/Plugin.xml");
    REQUIRE(FileDelete(PathJoin(kRoot, u8"Code/README.md").AsView()));
    REQUIRE(RemoveDirectoryRecursive(PathJoin(kRoot, u8"Code/Enemies").AsView()));
    const String found[] = {String(u8"Code/Ui/Hud.luau"), String(u8"Plugins/Weather/Plugin.xml"), String(u8"Code/README.md"),
                            String(u8"Code/Enemies/Boss.luau"), String(u8"Code/Enemies/Grunt.luau")};
    CHECK(tree.Apply(Span<const String>{found, 5}, buildOutput));
    CHECK(tree.Version() > version);
    CHECK(NamesAre(*tree.Root(u8"Code"), {u8"Ui"}));
    CHECK(tree.Find(u8"Code/Ui/Hud.luau") != nullptr);
    REQUIRE(tree.Root(u8"Plugins") != nullptr);
    CHECK(NamesAre(*tree.Root(u8"Plugins"), {u8"Weather"}));

    // The last file of Plugins/ gone with the folder: no tree again.
    REQUIRE(RemoveDirectoryRecursive(PathJoin(kRoot, u8"Plugins").AsView()));
    const String gone(u8"Plugins/Weather/Plugin.xml");
    CHECK(tree.Apply(Span<const String>{&gone, 1}, buildOutput));
    CHECK(tree.Root(u8"Plugins") == nullptr);

    // A file emptied out of a folder still there keeps the folder.
    REQUIRE(FileDelete(PathJoin(kRoot, u8"Code/Ui/Hud.luau").AsView()));
    const String hud(u8"Code/Ui/Hud.luau");
    CHECK(tree.Apply(Span<const String>{&hud, 1}, buildOutput));
    REQUIRE(tree.Find(u8"Code/Ui") != nullptr);
    CHECK(tree.Find(u8"Code/Ui")->children.IsEmpty());

    version = tree.Version();
    Write(u8"Code/obj/Generated.cs");
    const String ignored[] = {String(u8"Code/obj/Generated.cs"), String(u8"Sources/Level.xasset"), String(u8"Code")};
    CHECK_FALSE(tree.Apply(Span<const String>{ignored, 3}, buildOutput));
    CHECK_FALSE(tree.Apply(Span<const String>{}, buildOutput));
    CHECK(tree.Version() == version);
    (void)RemoveDirectoryRecursive(kRoot);
}

// CodeFolders: the tree loads on the watch lane; a Code/ change the cook's sweep found is applied,
// a path outside Code/ is not; Plugins/ is swept by its own watch, which passes by a hidden folder.
TEST_CASE("editor-project: the code folders follow the cook's sweep for Code and their own for Plugins")
{
    (void)RemoveDirectoryRecursive(kRoot);
    Write(u8"Code/Player.luau");
    TaskPool tasks(DefaultAllocator(), 1);
    const TaskLane lane = tasks.CreateLane(u8"Watch");
    CodeFolders folders(kRoot, DefaultAllocator());
    CHECK(folders.Tree() == nullptr);
    folders.Start(tasks, lane);
    tasks.Finish();
    REQUIRE(folders.Tree() != nullptr);
    CHECK(folders.Tree()->Find(u8"Code/Player.luau") != nullptr);
    CHECK(folders.Tree()->Root(u8"Plugins") == nullptr);

    Write(u8"Code/Ui/Hud.luau");
    Write(u8"Sources/Level.xasset");
    const String found[] = {String(u8"Code/Ui/Hud.luau"), String(u8"Level.xasset")};
    folders.TakeSourceChanges(Span<const String>{found, 2});
    CHECK(folders.Tree()->Find(u8"Code/Ui/Hud.luau") != nullptr);

    Write(u8"Plugins/Weather/Plugin.xml");
    Write(u8"Plugins/Weather/.vs/state.json");
    bool seen = false;
    for (u32 i = 0; i < 400 && !seen; ++i)
    {
        folders.Update();
        tasks.Finish();
        seen = folders.Tree()->Find(u8"Plugins/Weather/Plugin.xml") != nullptr;
        SleepMilliseconds(10);
    }
    CHECK(seen);
    CHECK(folders.Tree()->Find(u8"Plugins/Weather/.vs") == nullptr);
    (void)RemoveDirectoryRecursive(kRoot);
}
