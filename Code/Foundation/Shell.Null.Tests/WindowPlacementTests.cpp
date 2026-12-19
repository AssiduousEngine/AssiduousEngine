// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Where a main window goes: a first run's share of the primary screen, centred and maximized, and
// a remembered place brought back onto the screens there are.
#include "Core/Prelude.h"
#include <doctest/doctest.h>

import foundation.core;
import foundation.shell;

using namespace foundation::core;
using namespace foundation::shell;

namespace
{
    Screen Make(i32 x, i32 y, u32 width, u32 height, u32 taskbar, bool primary)
    {
        Screen screen;
        screen.id = 1;
        screen.x = x;
        screen.y = y;
        screen.width = width;
        screen.height = height;
        screen.usableX = x;
        screen.usableY = y;
        screen.usableWidth = width;
        screen.usableHeight = height - taskbar;
        screen.primary = primary;
        return screen;
    }

    WindowPlacement Saved(i32 x, i32 y, u32 width, u32 height, bool maximized)
    {
        WindowPlacement place;
        place.x = x;
        place.y = y;
        place.width = width;
        place.height = height;
        place.positioned = true;
        place.maximized = maximized;
        return place;
    }
}

TEST_CASE("window placement: a first run takes most of the primary screen's usable room, centred and maximized")
{
    const Screen screens[] = {Make(-1920, 0, 1920, 1080, 0, false), Make(0, 0, 2560, 1440, 40, true)};
    const WindowPlacement place = WindowPlacement::FirstRun(Span<const Screen>(screens, 2), 1600, 900);
    CHECK(place.width == 2048u);  // 80% of 2560
    CHECK(place.height == 1120u); // 80% of the 1400 the taskbar leaves
    CHECK(place.x == 256);
    CHECK(place.y == 140);
    CHECK(place.positioned);
    CHECK(place.maximized);
}

TEST_CASE("window placement: with no screens a first run takes the fallback size where the system puts it")
{
    const WindowPlacement place = WindowPlacement::FirstRun(Span<const Screen>(), 1600, 900);
    CHECK(place.width == 1600u);
    CHECK(place.height == 900u);
    CHECK_FALSE(place.positioned);
    CHECK(place.maximized);
}

TEST_CASE("window placement: a saved place on a screen comes back as it was")
{
    const Screen screens[] = {Make(0, 0, 2560, 1440, 40, true), Make(2560, 0, 1920, 1080, 0, false)};
    const WindowPlacement saved = Saved(2700, 100, 1200, 800, false);
    const WindowPlacement placed = WindowPlacement::OntoScreens(saved, Span<const Screen>(screens, 2));
    CHECK(placed.x == saved.x);
    CHECK(placed.y == saved.y);
    CHECK(placed.width == saved.width);
    CHECK(placed.height == saved.height);
    CHECK_FALSE(placed.maximized);
}

TEST_CASE("window placement: a saved place partly off its screen is moved and shrunk inside it")
{
    const Screen screens[] = {Make(0, 0, 1920, 1080, 40, true)};
    const WindowPlacement placed =
        WindowPlacement::OntoScreens(Saved(1500, -50, 2400, 900, false), Span<const Screen>(screens, 1));
    CHECK(placed.width == 1920u);
    CHECK(placed.height == 900u);
    CHECK(placed.x == 0);
    CHECK(placed.y == 0);
}

TEST_CASE("window placement: a saved place on a screen no longer there takes the first run's place and keeps its maximize")
{
    const Screen screens[] = {Make(0, 0, 1920, 1080, 0, true)};
    const WindowPlacement placed =
        WindowPlacement::OntoScreens(Saved(3000, 200, 1200, 800, false), Span<const Screen>(screens, 1));
    CHECK(placed.width == 1536u);
    CHECK(placed.height == 864u);
    CHECK(placed.x == 192);
    CHECK(placed.y == 108);
    CHECK_FALSE(placed.maximized);
}
