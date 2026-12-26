// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites.resource - a cooked atlas written to a database and bound through the manager.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.resource;
import foundation.sprites;
import foundation.sprites.resource;

using namespace foundation::core;
using namespace foundation::sprites;

TEST_CASE("sprite atlas: a bound atlas finds its frames and clips by name and names its sheet")
{
    RegisterCoreTypes();
    RegisterSpriteResources();
    using namespace foundation::vfs;
    using namespace foundation::resource;

    FileDelete(u8"scratch_sprite_atlas_db/hero.rasset");
    RemoveDirectory(u8"scratch_sprite_atlas_db");
    NativeFileSystem mount(u8"scratch_sprite_atlas_db", DefaultAllocator());

    const Guid sheet = Guid::FromName(Guid{}, StringView(u8"hero.png"));
    Guid atlasId;
    {
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
        auto* instance = db.RootGroup()->CreateInstance(u8"hero", SpriteAtlasSource::StaticType());
        REQUIRE(instance != nullptr);
        atlasId = instance->Id();

        SpriteAtlasSource source;
        source.texture.SetId(sheet);
        source.sheetWidth = 128;
        source.sheetHeight = 64;
        source.pixelsPerUnit = 32.0f;
        source.frames.PushBack(SpriteFrame{String(u8"idle_0.png"), 0, 0, 32, 32, Float2{0.0f, 0.0f}, 32, 32, false});
        source.frames.PushBack(SpriteFrame{String(u8"idle_1.png"), 32, 0, 32, 32, Float2{0.0f, 0.0f}, 32, 32, true});
        SpriteClip idle;
        idle.name = String(u8"idle");
        idle.frames.PushBack(String(u8"idle_0.png"));
        idle.frames.PushBack(String(u8"idle_1.png"));
        idle.loop = false;
        idle.events.PushBack(SpriteClipEvent{1, String(u8"blink")});
        source.clips.PushBack(Move(idle));
        REQUIRE(instance->WriteObject(source).IsOk());
    }

    {
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
        SpriteAtlasFactory factory(DefaultAllocator());
        ResourceManager manager(DefaultAllocator(), db);
        manager.AddFactory(&factory);

        Proxy<SpriteAtlas> bound = manager.Bind<SpriteAtlas>(atlasId);
        REQUIRE(bound);
        const SpriteAtlas& atlas = *bound.Get();
        CHECK(atlas.TextureId() == sheet);
        CHECK(atlas.Texture() == nullptr); // nothing here makes textures
        CHECK(atlas.SheetWidth() == 128);
        CHECK(atlas.SheetHeight() == 64);
        CHECK(atlas.PixelsPerUnit() == doctest::Approx(32.0f));
        REQUIRE(atlas.FindFrame(u8"idle_1.png") != nullptr);
        CHECK(atlas.FindFrame(u8"idle_1.png")->rotated);
        CHECK(atlas.FindFrame(u8"missing") == nullptr);
        const SpriteClip* clip = atlas.FindClip(u8"idle");
        REQUIRE(clip != nullptr);
        CHECK_FALSE(clip->loop);
        REQUIRE(clip->events.Size() == 1u);
        CHECK(clip->events[0].name.AsView() == StringView(u8"blink"));
        CHECK(atlas.FindClip(u8"walk") == nullptr);
    }

    FileDelete(u8"scratch_sprite_atlas_db/hero.rasset");
    RemoveDirectory(u8"scratch_sprite_atlas_db");
}
