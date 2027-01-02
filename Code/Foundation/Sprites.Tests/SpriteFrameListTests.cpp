// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites - a sheet's frames in their stored form: one line a frame in text, fields in
// binary.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.sprites;
import foundation.xml;
import foundation.xml.serialization;

using namespace foundation::core;
using namespace foundation::sprites;

namespace
{
    SpriteFrame Frame(StringView name, i32 x, i32 y, i32 width, i32 height)
    {
        SpriteFrame frame;
        frame.name = String(name);
        frame.x = x;
        frame.y = y;
        frame.width = width;
        frame.height = height;
        frame.sourceWidth = width;
        frame.sourceHeight = height;
        return frame;
    }

    // Frames whose names and numbers would trip a looser form: names that read like flags, names
    // with spaces at their ends, fractional and negative offsets, an offset on a frame of full
    // size, and an empty name.
    Array<SpriteFrame> Awkward()
    {
        Array<SpriteFrame> frames;
        frames.PushBack(Frame(u8"plain.png", 2, 2, 32, 48));
        frames.PushBack(Frame(u8"r 1.png", 0, 0, 1, 1));
        frames.PushBack(Frame(u8"trim 1 2 3 4 x", 0, 0, 1, 1));
        frames.PushBack(Frame(u8"  spaced both ends  ", 4, 4, 8, 8));
        frames.PushBack(Frame(u8"", 1, 1, 1, 1));
        SpriteFrame trimmed = Frame(u8"ray_004.png", 10, 20, 30, 40);
        trimmed.offset = Float2{-80.5f, 499.5f};
        trimmed.sourceWidth = 64;
        trimmed.sourceHeight = 48;
        frames.PushBack(trimmed);
        SpriteFrame turned = Frame(u8"r 1.png", 1, 2, 3, 4);
        turned.rotated = true;
        frames.PushBack(turned);
        SpriteFrame both = Frame(u8"trim 1 2 3 4 x", 5, 6, 7, 8);
        both.rotated = true;
        both.sourceWidth = 9;
        frames.PushBack(both);
        SpriteFrame offsetOnly = Frame(u8"shifted.png", 0, 0, 16, 16);
        offsetOnly.offset = Float2{0.1f, -3.0f};
        frames.PushBack(offsetOnly);
        return frames;
    }

    void CheckSame(const SpriteFrame& expected, const SpriteFrame& actual)
    {
        CHECK(actual.name.AsView() == expected.name.AsView());
        CHECK(actual.x == expected.x);
        CHECK(actual.y == expected.y);
        CHECK(actual.width == expected.width);
        CHECK(actual.height == expected.height);
        CHECK(actual.offset.x == expected.offset.x);
        CHECK(actual.offset.y == expected.offset.y);
        CHECK(actual.sourceWidth == expected.sourceWidth);
        CHECK(actual.sourceHeight == expected.sourceHeight);
        CHECK(actual.rotated == expected.rotated);
    }
}

TEST_CASE("sprite frame list: a plain frame is its rectangle, a dash and its name")
{
    CHECK(SpriteFrameList::Format(Frame(u8"plain.png", 2, 2, 32, 48)).AsView() == StringView(u8"2 2 32 48 - plain.png"));
}

TEST_CASE("sprite frame list: a trimmed frame carries its offset and source size after a t")
{
    SpriteFrame frame = Frame(u8"ray_004.png", 10, 20, 30, 40);
    frame.offset = Float2{-80.5f, 499.5f};
    frame.sourceWidth = 64;
    frame.sourceHeight = 48;
    frame.rotated = true;
    CHECK(SpriteFrameList::Format(frame).AsView() == StringView(u8"10 20 30 40 rt -80.5 499.5 64 48 ray_004.png"));
}

TEST_CASE("sprite frame list: an offset on a frame of full size is stored as a trim")
{
    SpriteFrame frame = Frame(u8"shifted.png", 0, 0, 16, 16);
    frame.offset = Float2{0.5f, 0.0f};
    CHECK(SpriteFrameList::IsTrimmed(frame));
    CHECK(SpriteFrameList::Format(frame).AsView() == StringView(u8"0 0 16 16 t 0.5 0 16 16 shifted.png"));
}

TEST_CASE("sprite frame list: every awkward frame reads back as it was written")
{
    for (const SpriteFrame& frame : Awkward())
    {
        SpriteFrame read;
        REQUIRE(SpriteFrameList::TryParse(SpriteFrameList::Format(frame).AsView(), read));
        CheckSame(frame, read);
    }
}

TEST_CASE("sprite frame list: a line out of the form is refused")
{
    const StringView lines[] = {u8"", u8"1 2 3 4", u8"1 2 3 4 -", u8"1 2 3 4 x name", u8"1 2 3 4 t 0 0 name",
                                u8"1  2 3 4 - name", u8"a 2 3 4 - name"};
    for (const StringView line : lines)
    {
        SpriteFrame read;
        CHECK_FALSE(SpriteFrameList::TryParse(line, read));
    }
}

TEST_CASE("sprite frame list: the list round-trips in text, one string a frame")
{
    SpriteFrameList list;
    list.items = Awkward();
    foundation::xml::XmlSerializer writer(DefaultAllocator());
    writer.BeginObject();
    Serialize(writer, "frames", list);
    writer.EndObject();
    String text;
    writer.GetOutput(text);
    CHECK(text.AsView().Contains(StringView(u8"<string>2 2 32 48 - plain.png</string>")));

    foundation::xml::XmlDocument doc(DefaultAllocator());
    REQUIRE(doc.Parse(text.AsView()) == foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(doc);
    SpriteFrameList read;
    reader.BeginObject();
    Serialize(reader, "frames", read);
    reader.EndObject();
    REQUIRE(reader.IsOk());
    REQUIRE(read.items.Size() == list.items.Size());
    for (usize i = 0; i < list.items.Size(); ++i)
        CheckSame(list.items[i], read.items[i]);
}

TEST_CASE("sprite frame list: the list round-trips in binary")
{
    SpriteFrameList list;
    list.items = Awkward();
    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        Serialize(writer, list);
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    SpriteFrameList read;
    BinarySerializer reader(stream, SerializeMode::Read);
    Serialize(reader, read);
    REQUIRE(reader.IsPayloadOk());
    REQUIRE(read.items.Size() == list.items.Size());
    for (usize i = 0; i < list.items.Size(); ++i)
        CheckSame(list.items[i], read.items[i]);
}

TEST_CASE("sprite frame list: a stored line out of the form fails the payload")
{
    foundation::xml::XmlDocument doc(DefaultAllocator());
    REQUIRE(doc.Parse(StringView(u8"<root><array name=\"frames\" count=\"1\"><string>1 2 3 4 ? name</string></array></root>")) ==
            foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(doc);
    SpriteFrameList read;
    reader.BeginObject();
    Serialize(reader, "frames", read);
    reader.EndObject();
    CHECK_FALSE(reader.IsPayloadOk());
}
