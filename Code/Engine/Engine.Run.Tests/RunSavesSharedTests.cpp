// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Two copies of a game on one saves folder (two play-in-editor instances, or a game started twice):
// each copy's writes to the global store keep what the other wrote since, values and removals
// alike, and a copy that writes sees the other's values from then on.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.input;
import engine.run;

using namespace foundation::core;
using engine::runtime::RunSaves;
using engine::runtime::SaveFile;

namespace
{
    i64 g_sharedNow = 1000;
    i64 SharedClock() { return g_sharedNow; }

    String SharedFolder(StringView name)
    {
        String folder = PathJoin(u8"scratch_saves_shared", name);
        (void)RemoveDirectoryRecursive(folder.AsView());
        (void)CreateDirectories(folder.AsView());
        return folder;
    }

    void Open(RunSaves& saves, const String& folder)
    {
        saves.SetClock(&SharedClock);
        saves.Open(folder.AsView());
    }

    // The global store as the file holds it.
    void ReadGlobal(SaveFile& file, const String& folder)
    {
        REQUIRE(file.Read(PathJoin(folder.AsView(), u8"global.save.xml").AsView()));
    }
}

TEST_CASE("saves: both copies' values survive each other's writes to the global store")
{
    const String folder = SharedFolder(u8"both");
    RunSaves a(DefaultAllocator());
    RunSaves b(DefaultAllocator());
    Open(a, folder);
    Open(b, folder);

    (void)a.Global().Values().SetText(u8"profile.a.name", u8"Ann");
    (void)b.Global().Values().SetText(u8"profile.b.name", u8"Bo");
    g_sharedNow = 1001;
    REQUIRE(a.Flush());
    g_sharedNow = 1002;
    REQUIRE(b.Flush());

    {
        SaveFile onDisk(DefaultAllocator());
        ReadGlobal(onDisk, folder);
        CHECK(onDisk.Values().GetText(u8"profile.a.name", u8"") == StringView(u8"Ann"));
        CHECK(onDisk.Values().GetText(u8"profile.b.name", u8"") == StringView(u8"Bo"));
    }
    // The copy that wrote last took the other's in.
    CHECK(b.Global().Values().GetText(u8"profile.a.name", u8"") == StringView(u8"Ann"));

    // The first copy sees the other's at its next write, and its own change still wins.
    (void)a.Global().Values().SetText(u8"profile.b.name", u8"Bob");
    g_sharedNow = 1003;
    REQUIRE(a.Flush());
    SaveFile onDisk(DefaultAllocator());
    ReadGlobal(onDisk, folder);
    CHECK(onDisk.Values().GetText(u8"profile.b.name", u8"") == StringView(u8"Bob"));
    CHECK(a.Global().Values().GetText(u8"profile.a.name", u8"") == StringView(u8"Ann"));
}

TEST_CASE("saves: a removal in one copy is not undone by the other's write")
{
    const String folder = SharedFolder(u8"removal");
    {
        RunSaves first(DefaultAllocator());
        Open(first, folder);
        (void)first.Global().Values().SetInt(u8"kept", 1);
        (void)first.Global().Values().SetInt(u8"dropped", 2);
        REQUIRE(first.Flush());
    }
    RunSaves a(DefaultAllocator());
    RunSaves b(DefaultAllocator());
    Open(a, folder);
    Open(b, folder);
    (void)a.Global().Values().Remove(u8"dropped");
    REQUIRE(a.Flush());
    (void)b.Global().Values().SetInt(u8"kept", 3);
    REQUIRE(b.Flush());

    SaveFile onDisk(DefaultAllocator());
    ReadGlobal(onDisk, folder);
    CHECK_FALSE(onDisk.Values().Has(u8"dropped")); // b never touched it, so a's removal stands
    CHECK(onDisk.Values().GetInt(u8"kept", 0) == 3);
    CHECK_FALSE(b.Global().Values().Has(u8"dropped"));
}

TEST_CASE("saves: bindings are taken from the file unless this copy changed them")
{
    const String folder = SharedFolder(u8"bindings");
    RunSaves a(DefaultAllocator());
    RunSaves b(DefaultAllocator());
    Open(a, folder);
    Open(b, folder);

    foundation::input::InputBindingOverride jump;
    jump.setName = String(u8"Gameplay");
    jump.actionName = String(u8"Jump");
    a.Global().Bindings().overrides.PushBack(Move(jump));
    a.Global().MarkChanged();
    REQUIRE(a.Flush());

    // b changed a value only: its write keeps a's bindings, in the section the run holds.
    foundation::input::InputBindingOverrides* held = &b.Global().Bindings();
    (void)b.Global().Values().SetInt(u8"volume", 7);
    REQUIRE(b.Flush());
    CHECK(&b.Global().Bindings() == held);
    CHECK(held->overrides.Size() == 1u);
    {
        SaveFile onDisk(DefaultAllocator());
        ReadGlobal(onDisk, folder);
        CHECK(onDisk.Bindings().overrides.Size() == 1u);
    }

    // A copy that changed its bindings writes its own.
    b.Global().Bindings().overrides.Clear();
    b.Global().MarkChanged();
    REQUIRE(b.Flush());
    SaveFile onDisk(DefaultAllocator());
    ReadGlobal(onDisk, folder);
    CHECK(onDisk.Bindings().overrides.IsEmpty());
}

TEST_CASE("saves: a copy with nothing changed writes nothing")
{
    const String folder = SharedFolder(u8"unchanged");
    RunSaves a(DefaultAllocator());
    Open(a, folder);
    REQUIRE(a.Flush());
    CHECK_FALSE(FileExists(PathJoin(folder.AsView(), u8"global.save.xml").AsView()));
}
