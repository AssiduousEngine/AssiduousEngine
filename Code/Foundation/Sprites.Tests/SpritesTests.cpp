// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites - the clip clock and its events, the frames a prefix names, and the quad a
// frame draws as.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.sprites;

using namespace foundation::core;
using namespace foundation::sprites;

namespace
{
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
