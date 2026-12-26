// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites - reading a cocos2d sheet's property list, the clip clock and its events, the
// frames a prefix names, and the quad a frame draws as.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.json;
import foundation.sprites;

using namespace foundation::core;
using namespace foundation::sprites;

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

    // Format two, as TexturePacker writes it for cocos2d: one plain frame, one trimmed, one turned.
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

    SpriteClip Walk(bool loop)
    {
        SpriteClip clip;
        clip.name = String(u8"walk");
        const StringView frames[] = {u8"w0", u8"w1", u8"w2", u8"w3"};
        for (const StringView frame : frames)
            clip.frames.PushBack(String(frame));
        clip.secondsPerFrame = 0.25f;
        clip.loop = loop;
        clip.events.PushBack(SpriteClipEvent{0, String(u8"start")});
        clip.events.PushBack(SpriteClipEvent{2, String(u8"step")});
        return clip;
    }

    String Names(const Array<const SpriteClipEvent*>& events)
    {
        String names;
        for (const SpriteClipEvent* clipEvent : events)
        {
            if (!names.IsEmpty())
                names.Append(u8",");
            names.Append(clipEvent->name.AsView());
        }
        return names;
    }

    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-5f; }
}

TEST_CASE("sprites: a format two sheet reads its texture, size and frames by name")
{
    const String text = FormatTwo();
    CHECK(CocosSpriteSheet::IsSpriteSheet(DefaultAllocator(), text.AsView()));
    Result<CocosSpriteSheet> read = CocosSpriteSheet::Read(DefaultAllocator(), text.AsView());
    REQUIRE(read.HasValue());
    const CocosSpriteSheet& sheet = read.Value();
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

TEST_CASE("sprites: a format three sheet reads its own keys")
{
    const String text = Sheet(u8"<dict><key>frames</key><dict><key>a.png</key><dict>"
                              u8"<key>textureRect</key><string>{{4,6},{10,12}}</string>"
                              u8"<key>spriteOffset</key><string>{2,3}</string>"
                              u8"<key>spriteSourceSize</key><string>{16,20}</string>"
                              u8"<key>textureRotated</key><true/></dict></dict>"
                              u8"<key>metadata</key><dict><key>format</key><integer>3</integer>"
                              u8"<key>textureFileName</key><string>a_sheet.png</string></dict></dict>");
    Result<CocosSpriteSheet> read = CocosSpriteSheet::Read(DefaultAllocator(), text.AsView());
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

TEST_CASE("sprites: a particle system's list is not a sprite sheet")
{
    const String particles = Sheet(u8"<dict><key>maxParticles</key><integer>50</integer>"
                                   u8"<key>textureFileName</key><string>spark.png</string></dict>");
    CHECK_FALSE(CocosSpriteSheet::IsSpriteSheet(DefaultAllocator(), particles.AsView()));
    CHECK(CocosSpriteSheet::Read(DefaultAllocator(), particles.AsView()).Error() == ErrorCode::InvalidArgument);
    CHECK_FALSE(CocosSpriteSheet::IsSpriteSheet(DefaultAllocator(), u8"not xml"));

    const String unknown = Sheet(u8"<dict><key>frames</key><dict/><key>metadata</key><dict>"
                                 u8"<key>format</key><integer>7</integer></dict></dict>");
    CHECK(CocosSpriteSheet::Read(DefaultAllocator(), unknown.AsView()).Error() == ErrorCode::NotSupported);

    const String noRect = Sheet(u8"<dict><key>frames</key><dict><key>a</key><dict/></dict>"
                                u8"<key>metadata</key><dict><key>format</key><integer>2</integer></dict></dict>");
    CHECK(CocosSpriteSheet::Read(DefaultAllocator(), noRect.AsView()).Error() == ErrorCode::InvalidArgument);
}

TEST_CASE("sprites: a property list reads into JSON values")
{
    foundation::json::JsonValue root;
    REQUIRE(ReadPropertyList(DefaultAllocator(),
                             Sheet(u8"<dict><key>n</key><integer>3</integer><key>r</key><real>0.5</real>"
                                   u8"<key>list</key><array><string>a</string><true/></array></dict>")
                                 .AsView(),
                             root));
    CHECK(root.Get(String(u8"n")).AsNumber() == doctest::Approx(3.0));
    CHECK(root.Get(String(u8"r")).AsNumber() == doctest::Approx(0.5));
    CHECK(root.Get(String(u8"list")).At(0).AsString() == StringView(u8"a"));
    CHECK(root.Get(String(u8"list")).At(1).AsBool());
    // A key with no value is malformed.
    CHECK_FALSE(ReadPropertyList(DefaultAllocator(), Sheet(u8"<dict><key>n</key></dict>").AsView(), root));
}

TEST_CASE("sprites: a looping clip goes round, and a clip played once holds its last frame and ends")
{
    bool ended = false;
    const SpriteClip loop = Walk(true);
    CHECK(SpriteClipClock::FrameAt(loop, 0.0f, ended) == 0);
    CHECK_FALSE(ended);
    CHECK(SpriteClipClock::FrameAt(loop, 0.6f, ended) == 2);
    CHECK(SpriteClipClock::FrameAt(loop, 1.3f, ended) == 1);
    CHECK_FALSE(ended);

    const SpriteClip once = Walk(false);
    CHECK(SpriteClipClock::FrameAt(once, 0.9f, ended) == 3);
    CHECK_FALSE(ended);
    CHECK(SpriteClipClock::FrameAt(once, 1.0f, ended) == 3);
    CHECK(ended);
    CHECK(SpriteClipClock::FrameAt(once, 5.0f, ended) == 3);
    CHECK(ended);

    CHECK(SpriteClipClock::FrameAt(SpriteClip{}, 1.0f, ended) == -1);
}

TEST_CASE("sprites: a stretch of play raises the events of the frames it brings on, each pass")
{
    Array<const SpriteClipEvent*> events;
    const SpriteClip loop = Walk(true);
    SpriteClipClock::EventsBetween(loop, 0.0f, 0.1f, events);
    CHECK(Names(events) == StringView(u8"start"));

    events.Clear();
    SpriteClipClock::EventsBetween(loop, 0.1f, 0.5f, events);
    CHECK(events.IsEmpty()); // frame two comes on at 0.5, which the next stretch has

    SpriteClipClock::EventsBetween(loop, 0.5f, 2.2f, events);
    CHECK(Names(events) == StringView(u8"step,start,step,start"));

    events.Clear();
    const SpriteClip once = Walk(false);
    SpriteClipClock::EventsBetween(once, 0.4f, 9.0f, events);
    CHECK(Names(events) == StringView(u8"step"));
}

TEST_CASE("sprites: a prefix names its frames in the order of their numbers")
{
    Array<String> names;
    const StringView given[] = {u8"run_10.png", u8"run_2.png", u8"idle_0.png", u8"run_1.png", u8"run_extra.png"};
    for (const StringView name : given)
        names.PushBack(String(name));
    Array<String> frames;
    SpriteClip::FramesWithPrefix(names.AsSpan(), u8"run_", frames);
    REQUIRE(frames.Size() == 4u);
    CHECK(frames[0].AsView() == StringView(u8"run_extra.png"));
    CHECK(frames[1].AsView() == StringView(u8"run_1.png"));
    CHECK(frames[2].AsView() == StringView(u8"run_2.png"));
    CHECK(frames[3].AsView() == StringView(u8"run_10.png"));
}

TEST_CASE("sprites: a trimmed frame draws where it lay in its picture, from the pivot")
{
    // A 32 by 48 picture trimmed to 20 by 30, its kept part 1 right and 4 down of centre.
    SpriteFrame frame{String(u8"a"), 36, 2, 20, 30, Float2{1.0f, -4.0f}, 32, 48, false};
    SpriteFrameQuad quad = SpriteFrameQuad::Of(frame, 128, 64, 16.0f, Float2{0.5f, 0.0f}, Float2{1.0f, 1.0f});
    CHECK(Near(quad.size.x, 20.0f / 16.0f));
    CHECK(Near(quad.size.y, 30.0f / 16.0f));

    // From the bottom centre: across by the offset, up by half the picture less four.
    CHECK(Near(quad.offset.x, 1.0f / 16.0f));
    CHECK(Near(quad.offset.y, 20.0f / 16.0f));
    CHECK(Near(quad.uvRect.x, 36.0f / 128.0f));
    CHECK(Near(quad.uvRect.y, 2.0f / 64.0f));
    CHECK(Near(quad.uvRect.z, 20.0f / 128.0f));
    CHECK(Near(quad.uvRect.w, 30.0f / 64.0f));

    // A turned frame covers height by width on the sheet.
    frame.rotated = true;
    quad = SpriteFrameQuad::Of(frame, 128, 64, 16.0f, Float2{0.5f, 0.5f}, Float2{2.0f, 2.0f});
    CHECK(quad.rotated);
    CHECK(Near(quad.uvRect.z, 30.0f / 128.0f));
    CHECK(Near(quad.uvRect.w, 20.0f / 64.0f));
    CHECK(Near(quad.size.x, 40.0f / 16.0f));
    CHECK(Near(quad.size.y, 60.0f / 16.0f));
    CHECK(Near(quad.offset.x, 2.0f / 16.0f));
    CHECK(Near(quad.offset.y, -8.0f / 16.0f));

    const Float2 pivot = SpriteFrameQuad::PivotOffset(Float2{2.0f, 3.0f}, Float2{0.5f, 0.0f});
    CHECK(Near(pivot.x, 0.0f));
    CHECK(Near(pivot.y, 1.5f));
}
