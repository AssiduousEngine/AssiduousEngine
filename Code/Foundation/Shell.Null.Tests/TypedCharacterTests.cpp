// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Which key presses type a character, from the DOM's `key` for them: what a browser shell sends a
// text field as text input. A character types; a key's name, a control character and a shortcut
// do not; Ctrl with Alt is AltGr and types.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.shell;

using namespace foundation::core;
using foundation::shell::KeyModifiers;
using foundation::shell::TypedCharacterLength;

TEST_CASE("shell: a key's one character is typed, its name and a shortcut are not")
{
    CHECK(TypedCharacterLength(u8"a", KeyModifiers::None) == 1u);
    CHECK(TypedCharacterLength(u8"A", KeyModifiers::Shift) == 1u);
    CHECK(TypedCharacterLength(u8"\u00e9", KeyModifiers::None) == 2u);
    CHECK(TypedCharacterLength(u8"\u20ac", KeyModifiers::None) == 3u);
    CHECK(TypedCharacterLength(u8"@", KeyModifiers::Ctrl | KeyModifiers::Alt) == 1u); // AltGr

    CHECK(TypedCharacterLength(u8"Backspace", KeyModifiers::None) == 0u);
    CHECK(TypedCharacterLength(u8"Dead", KeyModifiers::None) == 0u);
    CHECK(TypedCharacterLength(u8"\t", KeyModifiers::None) == 0u);
    CHECK(TypedCharacterLength(u8"", KeyModifiers::None) == 0u);
    CHECK(TypedCharacterLength(u8"c", KeyModifiers::Ctrl) == 0u);
    CHECK(TypedCharacterLength(u8"v", KeyModifiers::Gui) == 0u);
    const char8_t malformed[] = {static_cast<char8_t>(0xC3), 0};
    CHECK(TypedCharacterLength(StringView(malformed), KeyModifiers::None) == 0u);
}
