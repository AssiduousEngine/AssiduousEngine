// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Dialogue.Engine: the plugin's settings, as the project's entry for the plugin holds them and as
// Project Settings shows them.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.settings; // the settings attributes (label, assetType, ...)
import foundation.runtime;
import engine.project;
import dialogue.foundation;

using namespace foundation::core;
namespace runtime = foundation::runtime;
using dialogue::DialogueSettings;

TEST_CASE("dialogue settings: an entry with none gives the defaults")
{
    DialogueSettings settings;
    REQUIRE(runtime::ReadPluginSettings(Span<const u8>(), settings, DefaultAllocator()).IsOk());
    CHECK(settings.cast == Guid{});
    CHECK(settings.assets == Guid{});
    CHECK(settings.commands.IsEmpty());
    CHECK(settings.providedFlags.IsEmpty());
    CHECK(settings.flagPrefix == StringView(u8"flag."));
    CHECK(settings.fadeSeconds == doctest::Approx(0.5f));
    CHECK(settings.fadeColor.w == doctest::Approx(1.0f));
    CHECK_FALSE(settings.stockBox);
    CHECK(settings.typingSpeed == doctest::Approx(40.0f));
    CHECK(settings.advanceAction == StringView(u8"Interact"));
    CHECK_FALSE(settings.portraitOnRight);
}

TEST_CASE("dialogue settings: they read back from the entry as they were written")
{
    DialogueSettings written;
    written.commands.PushBack(String(u8"move <who:entity> to <target:entity> [running] [and wait]"));
    written.commands.PushBack(String(u8"fight <foe:list(foes)> leaves"));
    written.providedFlags.PushBack(String(u8"seen_*"));
    written.flagPrefix = String(u8"story.");
    written.fadeSeconds = 1.25f;
    written.fadeColor = Float4{1.0f, 1.0f, 1.0f, 1.0f};
    written.stockBox = true;
    written.stockBoxDocument = Guid{0x11, 0x22};
    written.typingSpeed = 60.0f;
    written.advanceAction = String(u8"Confirm");
    written.portraitOnRight = true;
    Array<u8> entry;
    REQUIRE(runtime::WritePluginSettings(written, entry, DefaultAllocator()).IsOk());

    DialogueSettings read;
    REQUIRE(runtime::ReadPluginSettings(Span<const u8>(entry.Data(), entry.Size()), read, DefaultAllocator()).IsOk());
    REQUIRE(read.commands.Size() == 2u);
    CHECK(read.commands[0] == written.commands[0]);
    CHECK(read.commands[1] == written.commands[1]);
    REQUIRE(read.providedFlags.Size() == 1u);
    CHECK(read.providedFlags[0] == StringView(u8"seen_*"));
    CHECK(read.flagPrefix == StringView(u8"story."));
    CHECK(read.fadeSeconds == doctest::Approx(1.25f));
    CHECK(read.fadeColor.x == doctest::Approx(1.0f));
    CHECK(read.stockBox);
    CHECK(read.stockBoxDocument == written.stockBoxDocument);
    CHECK(read.typingSpeed == doctest::Approx(60.0f));
    CHECK(read.advanceAction == StringView(u8"Confirm"));
    CHECK(read.portraitOnRight);
}

// An entry written before the stock box took a document (version 1) reads, the document unset.
TEST_CASE("dialogue settings: a version 1 entry reads, with no stock box document")
{
    DialogueSettings written;
    written.stockBox = true;
    written.typingSpeed = 30.0f;
    Array<u8> entry;
    REQUIRE(runtime::WritePluginSettings(written, entry, DefaultAllocator()).IsOk());
    String text(StringView(reinterpret_cast<const utf8char*>(entry.Data()), entry.Size()));
    // As version 1 wrote it: that version, and no stockBoxDocument key.
    const StringView current = u8"<u32 name=\"version\">2</u32>";
    const usize version = text.AsView().Find(current);
    REQUIRE(version != StringView::kNotFound);
    String old(text.AsView().SubStr(0, version));
    old.Append(u8"<u32 name=\"version\">1</u32>");
    old.Append(text.AsView().SubStr(version + current.Size(), text.Size() - version - current.Size()));
    const usize key = old.AsView().Find(u8"<string name=\"stockBoxDocument\">");
    REQUIRE(key != StringView::kNotFound);
    const usize end = old.AsView().Find(u8"</string>", key);
    String v1(old.AsView().SubStr(0, key));
    v1.Append(old.AsView().SubStr(end + 9, old.Size() - end - 9));

    DialogueSettings read;
    REQUIRE(runtime::ReadPluginSettings(Span<const u8>(reinterpret_cast<const u8*>(v1.Data()), v1.Size()), read, DefaultAllocator()).IsOk());
    CHECK(read.stockBox);
    CHECK(read.typingSpeed == doctest::Approx(30.0f));
    CHECK(read.stockBoxDocument.IsNil());
}

TEST_CASE("dialogue settings: every setting has a label for Project Settings")
{
    const TypeInfo& type = DialogueSettings::StaticType();
    usize count = 0;
    for (const PropertyInfo& property : Properties(type))
    {
        ++count;
        const String* label = engine::project::SettingAttribute(property, foundation::settings::kSettingLabelAttribute);
        CHECK_MESSAGE(label != nullptr, property.name);
    }
    CHECK(count == 13u);
}
