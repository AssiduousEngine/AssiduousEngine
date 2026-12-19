// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// The editor's main window between runs: a first run's place, and the place the user left it in
// put back the next time.
#include "Core/Prelude.h"
#include <doctest/doctest.h>

import foundation.core;
import foundation.shell;
import foundation.shell.null;
import foundation.settings;
import foundation.vfs;
import editor.core;
import editor.app;

using namespace foundation::core;
using namespace foundation::shell;

namespace
{
    Screen OneScreen()
    {
        Screen screen;
        screen.id = 1;
        screen.width = 2560;
        screen.height = 1440;
        screen.usableWidth = 2560;
        screen.usableHeight = 1400;
        screen.primary = true;
        return screen;
    }

    NullWindow Window() { return NullWindow(1, WindowSettings{}); }
}

TEST_CASE("window place: a first run opens most of the screen, centred and maximized")
{
    editor::RegisterEditorSettingsTypes();
    foundation::settings::Settings store(DefaultAllocator());
    const Screen screens[] = {OneScreen()};
    NullWindow window = Window();
    editor::app::EditorWindowPlace place;
    place.Apply(window, editor::app::EditorWindowPlace::Initial(store, Span<const Screen>(screens, 1)), true);
    CHECK(window.Width() == 2048u);
    CHECK(window.Height() == 1120u);
    CHECK(window.X() == 256);
    CHECK(window.Y() == 140);
    CHECK(window.IsMaximized());
}

TEST_CASE("window place: the place the user leaves comes back the next run, through the settings file")
{
    editor::RegisterEditorSettingsTypes();
    foundation::settings::Settings store(DefaultAllocator());
    const Screen screens[] = {OneScreen()};
    NullWindow first = Window();
    editor::app::EditorWindowPlace place;
    place.Apply(first, editor::app::EditorWindowPlace::Initial(store, Span<const Screen>(screens, 1)), true);

    // Restored from maximized, moved and sized by the user, then maximized again: the size it
    // returns to is the one it had before.
    first.SetMaximized(false);
    first.SetSize(1200, 700);
    first.SetPosition(300, 200);
    place.Observe(&first, true);
    first.SetMaximized(true);
    first.SetSize(2560, 1400);
    first.SetPosition(0, 0);
    place.Observe(&first, true);
    // Minimized, it says nothing.
    first.SetMinimized(true);
    first.SetMaximized(false);
    place.Observe(&first, true);
    CHECK(place.Remember(store));
    CHECK_FALSE(place.Remember(store)); // the store holds it already

    // Through the settings file.
    const StringView dir = u8"scratch_window_place_test";
    (void)CreateDirectory(dir);
    foundation::vfs::NativeFileSystem fs(dir, DefaultAllocator());
    REQUIRE(editor::SaveEditorSettings(fs, store).IsOk());
    foundation::settings::Settings loaded(DefaultAllocator());
    REQUIRE(editor::LoadEditorSettings(fs, loaded).IsOk());
    (void)FileDelete(PathJoin(dir, editor::kEditorSettingsFile).AsView());
    (void)RemoveDirectory(dir);

    NullWindow next = Window();
    editor::app::EditorWindowPlace again;
    again.Apply(next, editor::app::EditorWindowPlace::Initial(loaded, Span<const Screen>(screens, 1)), true);
    CHECK(next.Width() == 1200u);
    CHECK(next.Height() == 700u);
    CHECK(next.X() == 300);
    CHECK(next.Y() == 200);
    CHECK(next.IsMaximized());
}

TEST_CASE("window place: where the system places windows only the size and the maximize come back")
{
    editor::RegisterEditorSettingsTypes();
    foundation::settings::Settings store(DefaultAllocator());
    editor::EditorWindowSettings& section = store.Section<editor::EditorWindowSettings>();
    section.x = 5000;
    section.y = 5000;
    section.width = 1000;
    section.height = 600;
    section.positioned = false;
    const Screen screens[] = {OneScreen()};
    const WindowPlacement placed = editor::app::EditorWindowPlace::Initial(store, Span<const Screen>(screens, 1));
    CHECK_FALSE(placed.positioned);
    CHECK(placed.width == 1000u);
    CHECK_FALSE(placed.maximized);

    NullWindow window = Window();
    window.SetPosition(10, 20);
    editor::app::EditorWindowPlace place;
    place.Apply(window, placed, false);
    CHECK(window.X() == 10); // not moved
    CHECK(window.Width() == 1000u);
}

TEST_CASE("window place: a window the editor did not place is not remembered")
{
    foundation::settings::Settings store(DefaultAllocator());
    NullWindow window = Window();
    editor::app::EditorWindowPlace place;
    place.Observe(&window, true);
    CHECK_FALSE(place.Remember(store));
    CHECK(store.Find<editor::EditorWindowSettings>() == nullptr);
}
