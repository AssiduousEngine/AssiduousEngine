// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Help > About: the box shows the engine's name (from CMake) and the build's identity, and Copy Version hands
// that line to the clipboard's caller; OK copies nothing.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.gui;
import engine.project; // kEngineProductName
import editor.app;

using namespace foundation::core;
namespace gui = foundation::gui;

TEST_CASE("about box: Copy Version hands over the engine's name and the build's identity; OK copies nothing")
{
    RefPtr<gui::SceneRoot> root = MakeRef<gui::SceneRoot>(DefaultAllocator(), MakeRef<gui::GUIContext>(DefaultAllocator()));
    root->SetSize(Float2{900.0f, 700.0f});
    constexpr StringView kIdentity = u8"0.1.0-beta (build 412, abc1234 @ 2026-11-04 15:03)";
    String copied;
    int copies = 0;
    const auto copy = [&](StringView line)
    {
        copied = String(line);
        ++copies;
    };
    CHECK(editor::app::AboutLine(kIdentity) == Format(u8"{} 0.1.0-beta (build 412, abc1234 @ 2026-11-04 15:03)",
                                                      engine::project::kEngineProductName));

    RefPtr<gui::MessageBox> about = editor::app::MakeAboutBox(DefaultAllocator(), kIdentity, {}, copy);
    about->OpenModal(*root);
    REQUIRE(about->ButtonCount() == 2u); // OK, then Copy Version
    CHECK(about->ButtonAt(1)->HandleActivate());
    CHECK(copies == 1);
    CHECK(copied == editor::app::AboutLine(kIdentity));
    CHECK_FALSE(about->IsOpen());

    RefPtr<gui::MessageBox> again = editor::app::MakeAboutBox(DefaultAllocator(), kIdentity, {}, copy);
    again->OpenModal(*root);
    CHECK(again->ButtonAt(0)->HandleActivate());
    CHECK(copies == 1);
}

TEST_CASE("about box: the build's configuration, API and adapter are shown on their own line and copied")
{
    // A report says whether it ran Debug, on which API and adapter.
    CHECK(editor::app::BuildLine(u8"Debug", u8"Vulkan", u8"NVIDIA GeForce RTX 2060") ==
          StringView(u8"Debug, Vulkan, NVIDIA GeForce RTX 2060"));
    CHECK(editor::app::BuildLine(u8"Release", {}, {}) == StringView(u8"Release"));

    RefPtr<gui::SceneRoot> root = MakeRef<gui::SceneRoot>(DefaultAllocator(), MakeRef<gui::GUIContext>(DefaultAllocator()));
    root->SetSize(Float2{900.0f, 700.0f});
    constexpr StringView kIdentity = u8"0.1.0-dev (local build, abc1234 @ 2026-12-18 10:00)";
    const String build = editor::app::BuildLine(u8"Debug", u8"Vulkan", u8"NVIDIA GeForce RTX 2060");
    String copied;
    RefPtr<gui::MessageBox> about = editor::app::MakeAboutBox(DefaultAllocator(), kIdentity, build.AsView(),
                                                              [&](StringView text) { copied = String(text); });
    CHECK(editor::app::AboutLine(kIdentity, build.AsView()) ==
          Format(u8"{} {}\nDebug, Vulkan, NVIDIA GeForce RTX 2060", engine::project::kEngineProductName, kIdentity));
    about->OpenModal(*root);
    CHECK(about->ButtonAt(1)->HandleActivate());
    CHECK(copied == editor::app::AboutLine(kIdentity, build.AsView()));
}
