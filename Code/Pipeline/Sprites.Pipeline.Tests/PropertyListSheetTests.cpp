// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - reading a sprite sheet's property list: the frame layouts, the lists that are
// not sheets, the names a stored line cannot hold, and real sheets (Data/Tests/SpriteSheets, CC0
// from OpenDuelyst) whose every frame survives the stored form.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.json;
import foundation.vfs;
import foundation.sprites;
import sprites.pipeline;

using namespace foundation::core;
using foundation::sprites::SpriteFrame;
using foundation::sprites::SpriteFrameList;
using pipeline::PropertyListSpriteSheet;

namespace
{
    constexpr StringView kHead = u8"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                 u8"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                                 u8"\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">";

    String Sheet(StringView body)
    {
        String text(kHead);
        text.Append(body);
        text.Append(u8"</plist>");
        return text;
    }

    // Format two, as TexturePacker writes it: one plain frame, one trimmed, one turned.
    String FormatTwo()
    {
        return Sheet(u8"<dict><key>frames</key><dict>"
                     u8"<key>hero_idle_001.png</key><dict>"
                     u8"<key>frame</key><string>{{2,2},{32,48}}</string>"
                     u8"<key>offset</key><string>{0,0}</string>"
                     u8"<key>rotated</key><false/>"
                     u8"<key>sourceColorRect</key><string>{{0,0},{32,48}}</string>"
                     u8"<key>sourceSize</key><string>{32,48}</string></dict>"
                     u8"<key>hero_idle_000.png</key><dict>"
                     u8"<key>frame</key><string>{{36,2},{20,30}}</string>"
                     u8"<key>offset</key><string>{1,-4}</string>"
                     u8"<key>rotated</key><false/>"
                     u8"<key>sourceSize</key><string>{32,48}</string></dict>"
                     u8"<key>hero_idle_002.png</key><dict>"
                     u8"<key>frame</key><string>{{58,2},{32,48}}</string>"
                     u8"<key>offset</key><string>{0,0}</string>"
                     u8"<key>rotated</key><true/>"
                     u8"<key>sourceSize</key><string>{32,48}</string></dict>"
                     u8"</dict><key>metadata</key><dict>"
                     u8"<key>format</key><integer>2</integer>"
                     u8"<key>realTextureFileName</key><string>hero.png</string>"
                     u8"<key>size</key><string>{128,64}</string>"
                     u8"<key>textureFileName</key><string>hero.png</string>"
                     u8"</dict></dict>");
    }

    PropertyListSpriteSheet Fixture(StringView name)
    {
        String path = foundation::vfs::FindDataRoot();
        REQUIRE_FALSE(path.IsEmpty());
        path.Append(Format(u8"/Tests/SpriteSheets/{}.plist", name).AsView());
        Result<Array<byte>> bytes = ReadFile(path.AsView());
        REQUIRE(bytes.HasValue());
        const String text(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));
        Result<PropertyListSpriteSheet> sheet = PropertyListSpriteSheet::Read(DefaultAllocator(), text.AsView());
        REQUIRE(sheet.HasValue());
        return Move(sheet.Value());
    }

    const SpriteFrame* Named(const PropertyListSpriteSheet& sheet, StringView name)
    {
        for (const SpriteFrame& frame : sheet.frames)
            if (frame.name.AsView() == name)
                return &frame;
        return nullptr;
    }
}

TEST_CASE("property list sheet: a format two sheet reads its texture, size and frames by name")
{
    const String text = FormatTwo();
    CHECK(PropertyListSpriteSheet::IsSpriteSheet(DefaultAllocator(), text.AsView()));
    Result<PropertyListSpriteSheet> read = PropertyListSpriteSheet::Read(DefaultAllocator(), text.AsView());
    REQUIRE(read.HasValue());
    const PropertyListSpriteSheet& sheet = read.Value();
    CHECK(sheet.textureFileName.AsView() == StringView(u8"hero.png"));
    CHECK(sheet.width == 128);
    CHECK(sheet.height == 64);
    REQUIRE(sheet.frames.Size() == 3u);
    CHECK(sheet.frames[0].name.AsView() == StringView(u8"hero_idle_000.png"));
    CHECK(sheet.frames[1].name.AsView() == StringView(u8"hero_idle_001.png"));
    CHECK(sheet.frames[2].name.AsView() == StringView(u8"hero_idle_002.png"));

    const SpriteFrame& trimmed = sheet.frames[0];
    CHECK(trimmed.x == 36);
    CHECK(trimmed.y == 2);
    CHECK(trimmed.width == 20);
    CHECK(trimmed.height == 30);
    CHECK(trimmed.offset.x == doctest::Approx(1.0f));
    CHECK(trimmed.offset.y == doctest::Approx(-4.0f));
    CHECK(trimmed.sourceWidth == 32);
    CHECK(trimmed.sourceHeight == 48);
    CHECK_FALSE(trimmed.rotated);
    CHECK(sheet.frames[2].rotated);
}

TEST_CASE("property list sheet: a format three sheet reads its own keys")
{
    const String text = Sheet(u8"<dict><key>frames</key><dict><key>a.png</key><dict>"
                              u8"<key>textureRect</key><string>{{4,6},{10,12}}</string>"
                              u8"<key>spriteOffset</key><string>{2,3}</string>"
                              u8"<key>spriteSourceSize</key><string>{16,20}</string>"
                              u8"<key>textureRotated</key><true/></dict></dict>"
                              u8"<key>metadata</key><dict><key>format</key><integer>3</integer>"
                              u8"<key>textureFileName</key><string>a_sheet.png</string></dict></dict>");
    Result<PropertyListSpriteSheet> read = PropertyListSpriteSheet::Read(DefaultAllocator(), text.AsView());
    REQUIRE(read.HasValue());
    REQUIRE(read.Value().frames.Size() == 1u);
    const SpriteFrame& frame = read.Value().frames[0];
    CHECK(frame.x == 4);
    CHECK(frame.y == 6);
    CHECK(frame.width == 10);
    CHECK(frame.height == 12);
    CHECK(frame.offset.x == doctest::Approx(2.0f));
    CHECK(frame.offset.y == doctest::Approx(3.0f));
    CHECK(frame.sourceWidth == 16);
    CHECK(frame.sourceHeight == 20);
    CHECK(frame.rotated);
    CHECK(read.Value().textureFileName.AsView() == StringView(u8"a_sheet.png"));
    CHECK(read.Value().width == 0); // the list did not say
}

TEST_CASE("property list sheet: a particle system's list is not a sprite sheet")
{
    const String particles = Sheet(u8"<dict><key>maxParticles</key><integer>50</integer>"
                                   u8"<key>textureFileName</key><string>spark.png</string></dict>");
    CHECK_FALSE(PropertyListSpriteSheet::IsSpriteSheet(DefaultAllocator(), particles.AsView()));
    CHECK(PropertyListSpriteSheet::Read(DefaultAllocator(), particles.AsView()).Error() == ErrorCode::InvalidArgument);
    CHECK_FALSE(PropertyListSpriteSheet::IsSpriteSheet(DefaultAllocator(), u8"not xml"));

    const String unknown = Sheet(u8"<dict><key>frames</key><dict/><key>metadata</key><dict>"
                                 u8"<key>format</key><integer>7</integer></dict></dict>");
    CHECK(PropertyListSpriteSheet::Read(DefaultAllocator(), unknown.AsView()).Error() == ErrorCode::NotSupported);

    const String noRect = Sheet(u8"<dict><key>frames</key><dict><key>a</key><dict/></dict>"
                                u8"<key>metadata</key><dict><key>format</key><integer>2</integer></dict></dict>");
    CHECK(PropertyListSpriteSheet::Read(DefaultAllocator(), noRect.AsView()).Error() == ErrorCode::InvalidArgument);
}

TEST_CASE("property list sheet: a frame name a stored line cannot hold is refused")
{
    const StringView names[] = {u8"", u8"two\nlines.png", u8"return\r.png"};
    for (const StringView name : names)
    {
        String body(u8"<dict><key>frames</key><dict><key>");
        body.Append(name);
        body.Append(u8"</key><dict><key>frame</key><string>{{0,0},{4,4}}</string></dict></dict>"
                    u8"<key>metadata</key><dict><key>format</key><integer>2</integer></dict></dict>");
        CHECK(PropertyListSpriteSheet::Read(DefaultAllocator(), Sheet(body.AsView()).AsView()).Error() == ErrorCode::InvalidArgument);
    }
}

TEST_CASE("property list sheet: a property list reads into JSON values")
{
    foundation::json::JsonValue root;
    REQUIRE(pipeline::ReadPropertyList(DefaultAllocator(),
                                       Sheet(u8"<dict><key>n</key><integer>3</integer><key>r</key><real>0.5</real>"
                                             u8"<key>list</key><array><string>a</string><true/></array></dict>")
                                           .AsView(),
                                       root));
    CHECK(root.Get(String(u8"n")).AsNumber() == doctest::Approx(3.0));
    CHECK(root.Get(String(u8"r")).AsNumber() == doctest::Approx(0.5));
    CHECK(root.Get(String(u8"list")).At(0).AsString() == StringView(u8"a"));
    CHECK(root.Get(String(u8"list")).At(1).AsBool());
    // A key with no value is malformed.
    CHECK_FALSE(pipeline::ReadPropertyList(DefaultAllocator(), Sheet(u8"<dict><key>n</key></dict>").AsView(), root));
}

TEST_CASE("property list sheet: every frame of a real sheet survives the stored form")
{
    struct Expected
    {
        StringView name;
        usize frames;
        usize rotated;
    };
    const Expected sheets[] = {{u8"fx_distortion_hex_shield", 10, 7}, {u8"tiles_board", 23, 2}, {u8"tiles_action", 9, 1}, {u8"rays", 6, 2}};
    for (const Expected& expected : sheets)
    {
        const PropertyListSpriteSheet sheet = Fixture(expected.name);
        CHECK(sheet.frames.Size() == expected.frames);
        usize rotated = 0;
        for (const SpriteFrame& frame : sheet.frames)
        {
            rotated += frame.rotated ? 1u : 0u;
            SpriteFrame read;
            REQUIRE(SpriteFrameList::TryParse(SpriteFrameList::Format(frame).AsView(), read));
            CHECK(read.name.AsView() == frame.name.AsView());
            CHECK((read.x == frame.x && read.y == frame.y && read.width == frame.width && read.height == frame.height));
            CHECK((read.offset.x == frame.offset.x && read.offset.y == frame.offset.y));
            CHECK((read.sourceWidth == frame.sourceWidth && read.sourceHeight == frame.sourceHeight && read.rotated == frame.rotated));
        }
        CHECK(rotated == expected.rotated);
    }
}

TEST_CASE("property list sheet: a real sheet's trim, rotation and fractional offset read as its list gives them")
{
    const PropertyListSpriteSheet sheet = Fixture(u8"rays");
    CHECK(sheet.width == 1024);
    CHECK(sheet.height == 1024);

    const SpriteFrame* far = Named(sheet, u8"ray_004.png");
    REQUIRE(far != nullptr);
    CHECK((far->x == 2 && far->y == 1006 && far->width == 1 && far->height == 1));
    CHECK(far->offset.x == -80.5f);
    CHECK(far->offset.y == 499.5f);
    CHECK((far->sourceWidth == 162 && far->sourceHeight == 1000));
    CHECK_FALSE(far->rotated);
    CHECK(SpriteFrameList::Format(*far).AsView() == StringView(u8"2 1006 1 1 t -80.5 499.5 162 1000 ray_004.png"));

    const SpriteFrame* turned = Named(sheet, u8"ray_002.png");
    REQUIRE(turned != nullptr);
    CHECK(turned->rotated);
    CHECK((turned->width == 192 && turned->height == 698 && turned->sourceWidth == 192 && turned->sourceHeight == 826));
    CHECK(turned->offset.y == -64.0f);
}
