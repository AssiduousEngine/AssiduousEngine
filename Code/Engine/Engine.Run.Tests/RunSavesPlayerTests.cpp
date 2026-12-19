// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Each player's slots in a folder of their own, the global store shared by all: setting a player,
// what a switch lets go of, listing and deleting players, taking older slots into a player's, and
// the key's rule and length.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import engine.run;

using namespace foundation::core;
using engine::runtime::RunSaves;
using engine::runtime::SaveFile;
using engine::runtime::SaveStoreHandle;

namespace
{
    constexpr StringView kKeyA = u8"0f8fad5bd9cb469fa16570867728950e";
    constexpr StringView kKeyB = u8"7c9e6679742540de944be07fc1f90ae7";

    i64 PlayerClock() { return 1000; }

    String PlayerTestFolder(StringView name)
    {
        String folder = PathJoin(u8"scratch_saves_players", name);
        (void)RemoveDirectoryRecursive(folder.AsView());
        (void)CreateDirectories(folder.AsView());
        return folder;
    }

    void OpenPlayers(RunSaves& saves, const String& folder)
    {
        saves.SetClock(&PlayerClock);
        saves.Open(folder.AsView());
    }

    String Upper(StringView text)
    {
        String upper(text);
        for (usize i = 0; i < upper.Size(); ++i)
        {
            if (upper[i] >= u8'a' && upper[i] <= u8'z')
            {
                upper[i] = static_cast<char8_t>(upper[i] - u8'a' + u8'A');
            }
        }
        return upper;
    }
}

TEST_CASE("saves: a player's slots are their own, and the global store is shared")
{
    const String folder = PlayerTestFolder(u8"own");
    RunSaves saves(DefaultAllocator());
    OpenPlayers(saves, folder);
    const SaveStoreHandle global = saves.GlobalHandle();

    REQUIRE(saves.SetPlayer(Upper(kKeyA).AsView()));
    CHECK(saves.Player() == kKeyA);
    (void)saves.Resolve(saves.OpenSlot(u8"1"))->Values().SetInt(u8"level", 3);
    (void)saves.Global().Values().SetText(u8"lastPlayer", kKeyA);
    REQUIRE(saves.Flush());
    CHECK(FileExists(
        PathJoin(RunSaves::PlayerFolder(folder.AsView(), kKeyA, DefaultAllocator()).AsView(), u8"slot-1.save.xml")
            .AsView()));

    REQUIRE(saves.SetPlayer(kKeyB));
    CHECK_FALSE(saves.HasSlot(u8"1")); // the other player has no slot 1
    CHECK(saves.Slots().IsEmpty());
    CHECK(saves.GlobalHandle() == global);
    CHECK(saves.Resolve(global) != nullptr);
    CHECK(saves.Global().Values().GetText(u8"lastPlayer", u8"") == kKeyA);

    REQUIRE(saves.SetPlayer(kKeyA));
    SaveFile* read = saves.Resolve(saves.ReadSlot(u8"1"));
    REQUIRE(read != nullptr);
    CHECK(read->Values().GetInt(u8"level", 0) == 3);

    REQUIRE(saves.SetPlayer(u8""));
    CHECK(saves.Player().IsEmpty());
    CHECK_FALSE(saves.HasSlot(u8"1")); // the folder's own slots are apart from every player's
}

TEST_CASE("saves: a player switch writes the open slot and leaves no handle of the player before")
{
    const String folder = PlayerTestFolder(u8"switch");
    RunSaves saves(DefaultAllocator());
    OpenPlayers(saves, folder);
    REQUIRE(saves.SetPlayer(kKeyA));
    const SaveStoreHandle open = saves.OpenSlot(u8"1");
    (void)saves.Resolve(open)->Values().SetInt(u8"coins", 9);
    const SaveStoreHandle read = saves.ReadSlot(u8"1");
    CHECK(saves.Resolve(read) != nullptr);

    REQUIRE(saves.SetPlayer(kKeyB));
    CHECK(saves.Resolve(open) == nullptr);
    CHECK(saves.Resolve(read) == nullptr);
    CHECK(saves.OpenedSlotName().IsEmpty());

    REQUIRE(saves.SetPlayer(kKeyA));
    SaveFile* again = saves.Resolve(saves.ReadSlot(u8"1"));
    REQUIRE(again != nullptr);
    CHECK(again->Values().GetInt(u8"coins", 0) == 9);

    // The same player again lets nothing go.
    const SaveStoreHandle kept = saves.OpenSlot(u8"1");
    REQUIRE(saves.SetPlayer(kKeyA));
    CHECK(saves.Resolve(kept) != nullptr);
}

TEST_CASE("saves: players are listed and deleted, but not the one set")
{
    const String folder = PlayerTestFolder(u8"list");
    RunSaves saves(DefaultAllocator());
    OpenPlayers(saves, folder);
    REQUIRE(saves.SetPlayer(kKeyB));
    (void)saves.OpenSlot(u8"1");
    REQUIRE(saves.SetPlayer(kKeyA));
    (void)saves.OpenSlot(u8"1");

    Array<String> players = saves.Players();
    REQUIRE(players.Size() == 2u);
    CHECK(players[0] == kKeyA);
    CHECK(players[1] == kKeyB);

    CHECK_FALSE(saves.DeletePlayer(kKeyA)); // the player set now
    CHECK(saves.DeletePlayer(kKeyB));
    CHECK_FALSE(saves.DeletePlayer(kKeyB)); // none left
    players = saves.Players();
    REQUIRE(players.Size() == 1u);
    CHECK(players[0] == kKeyA);
}

TEST_CASE("saves: a slot from before players is copied into a player's")
{
    const String folder = PlayerTestFolder(u8"adopt");
    RunSaves saves(DefaultAllocator());
    OpenPlayers(saves, folder);
    (void)saves.Resolve(saves.OpenSlot(u8"old"))->Values().SetInt(u8"level", 5);
    saves.CloseSlot();

    REQUIRE(saves.SetPlayer(kKeyA));
    CHECK(saves.CopySlotFromPlayer(u8"", u8"old", u8"1"));
    SaveFile* copied = saves.Resolve(saves.ReadSlot(u8"1"));
    REQUIRE(copied != nullptr);
    CHECK(copied->Values().GetInt(u8"level", 0) == 5);
    CHECK_FALSE(saves.CopySlotFromPlayer(kKeyB, u8"1", u8"2")); // that player has no such slot
}

TEST_CASE("saves: a player's key breaking the rule, or too long for the system, is refused")
{
    const String folder = PlayerTestFolder(u8"refused");
    RunSaves saves(DefaultAllocator());
    OpenPlayers(saves, folder);
    CHECK_FALSE(saves.SetPlayer(u8"a/b"));
    CHECK_FALSE(saves.SetPlayer(u8"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")); // 33
    REQUIRE(saves.SetPlayer(kKeyA));

    // A system whose paths stop short of where this player's slot files would reach.
    saves.SetPathLimit(40);
    CHECK_FALSE(saves.SetPlayer(kKeyB));
    CHECK(saves.Player() == kKeyA);
}
