// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites - the frames' and clips' serialization and reflection, the clip clock, the
// frame quad, the property list reader and the cocos2d sheet reader.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module foundation.sprites;

import foundation.core;
import foundation.json;
import foundation.xml;

using namespace foundation::core;
using foundation::json::JsonValue;

namespace foundation::sprites
{
    REFLECT_VALUE(SpriteFrame, "rtti::sprites")
    {
        builder.Property<&SpriteFrame::name>("name")
            .PropAttribute("displayName", String(u8"Name"))
            .Property<&SpriteFrame::x>("x")
            .PropAttribute("displayName", String(u8"X"))
            .Property<&SpriteFrame::y>("y")
            .PropAttribute("displayName", String(u8"Y"))
            .Property<&SpriteFrame::width>("width")
            .PropAttribute("displayName", String(u8"Width"))
            .Property<&SpriteFrame::height>("height")
            .PropAttribute("displayName", String(u8"Height"))
            .Property<&SpriteFrame::offset>("offset")
            .PropAttribute("displayName", String(u8"Trim Offset"))
            .Property<&SpriteFrame::sourceWidth>("sourceWidth")
            .PropAttribute("displayName", String(u8"Source Width"))
            .Property<&SpriteFrame::sourceHeight>("sourceHeight")
            .PropAttribute("displayName", String(u8"Source Height"))
            .Property<&SpriteFrame::rotated>("rotated")
            .PropAttribute("displayName", String(u8"Rotated"));
    }
    REFLECT_VALUE(SpriteClipEvent, "rtti::sprites")
    {
        builder.Property<&SpriteClipEvent::frame>("frame")
            .PropAttribute("displayName", String(u8"Frame"))
            .Property<&SpriteClipEvent::name>("name")
            .PropAttribute("displayName", String(u8"Name"));
    }
    REFLECT_VALUE(SpriteClip, "rtti::sprites")
    {
        builder.Property<&SpriteClip::name>("name")
            .PropAttribute("displayName", String(u8"Name"))
            .Property<&SpriteClip::frames>("frames")
            .PropAttribute("displayName", String(u8"Frames"))
            .Property<&SpriteClip::secondsPerFrame>("secondsPerFrame")
            .PropAttribute("displayName", String(u8"Seconds per Frame"))
            .Property<&SpriteClip::loop>("loop")
            .PropAttribute("displayName", String(u8"Loop"))
            .Property<&SpriteClip::events>("events")
            .PropAttribute("displayName", String(u8"Events"));
    }

    void RegisterSpriteTypes()
    {
        static const bool once = []()
        {
            RttiRegisterValue_SpriteFrame();
            RttiRegisterValue_SpriteClipEvent();
            RttiRegisterValue_SpriteClip();
            RegisterArrayType<SpriteFrame>();
            RegisterArrayType<SpriteClipEvent>();
            RegisterArrayType<SpriteClip>();
            return true;
        }();
        (void)once;
    }

    // === Serialization ===

    void Serialize(ISerializer& ar, SpriteFrame& frame)
    {
        ar.BeginObject();
        foundation::core::Serialize(ar, "name", frame.name);
        foundation::core::Serialize(ar, "x", frame.x);
        foundation::core::Serialize(ar, "y", frame.y);
        foundation::core::Serialize(ar, "width", frame.width);
        foundation::core::Serialize(ar, "height", frame.height);
        foundation::core::Serialize(ar, "offset", frame.offset);
        foundation::core::Serialize(ar, "sourceWidth", frame.sourceWidth);
        foundation::core::Serialize(ar, "sourceHeight", frame.sourceHeight);
        foundation::core::Serialize(ar, "rotated", frame.rotated);
        ar.EndObject();
    }

    void Serialize(ISerializer& ar, SpriteClipEvent& clipEvent)
    {
        ar.BeginObject();
        foundation::core::Serialize(ar, "frame", clipEvent.frame);
        foundation::core::Serialize(ar, "name", clipEvent.name);
        ar.EndObject();
    }

    void Serialize(ISerializer& ar, SpriteClip& clip)
    {
        ar.BeginObject();
        foundation::core::Serialize(ar, "name", clip.name);
        foundation::core::Serialize(ar, "frames", clip.frames);
        foundation::core::Serialize(ar, "secondsPerFrame", clip.secondsPerFrame);
        foundation::core::Serialize(ar, "loop", clip.loop);
        foundation::core::Serialize(ar, "events", clip.events);
        ar.EndObject();
    }

    // === The frames' stored form ===

    namespace
    {
        // The word from `at` to the next space (or the end), and `at` past that space. A word is
        // never empty: two spaces in a row are not the form.
        [[nodiscard]] bool NextWord(StringView line, usize& at, StringView& outWord)
        {
            if (at >= line.Size())
                return false;
            const usize space = line.Find(u8' ', at);
            const usize end = space == StringView::kNotFound ? line.Size() : space;
            if (end == at)
                return false;
            outWord = line.SubStr(at, end - at);
            at = space == StringView::kNotFound ? line.Size() + 1 : space + 1;
            return true;
        }

        [[nodiscard]] bool NextInt(StringView line, usize& at, i32& outValue)
        {
            StringView word;
            if (!NextWord(line, at, word))
                return false;
            const Optional<i64> value = ParseInt(word);
            if (!value.HasValue())
                return false;
            outValue = static_cast<i32>(value.Value());
            return true;
        }

        [[nodiscard]] bool NextFloat(StringView line, usize& at, f32& outValue)
        {
            StringView word;
            if (!NextWord(line, at, word))
                return false;
            const Optional<f64> value = ParseFloat(word);
            if (!value.HasValue())
                return false;
            outValue = static_cast<f32>(value.Value());
            return true;
        }
    }

    bool SpriteFrameList::IsTrimmed(const SpriteFrame& frame) noexcept
    {
        return frame.offset.x != 0.0f || frame.offset.y != 0.0f || frame.sourceWidth != frame.width ||
               frame.sourceHeight != frame.height;
    }

    String SpriteFrameList::Format(const SpriteFrame& frame)
    {
        const bool trimmed = IsTrimmed(frame);
        const StringView flags = frame.rotated ? (trimmed ? StringView(u8"rt") : StringView(u8"r"))
                                               : (trimmed ? StringView(u8"t") : StringView(u8"-"));
        // An f32 formats as its shortest text that reads back the same: offsets may be fractional.
        if (trimmed)
            return foundation::core::Format(u8"{} {} {} {} {} {} {} {} {} {}", frame.x, frame.y, frame.width, frame.height, flags,
                                            frame.offset.x, frame.offset.y, frame.sourceWidth, frame.sourceHeight, frame.name);
        return foundation::core::Format(u8"{} {} {} {} {} {}", frame.x, frame.y, frame.width, frame.height, flags, frame.name);
    }

    bool SpriteFrameList::TryParse(StringView line, SpriteFrame& outFrame)
    {
        outFrame = SpriteFrame{};
        usize at = 0;
        StringView flags;
        if (!NextInt(line, at, outFrame.x) || !NextInt(line, at, outFrame.y) || !NextInt(line, at, outFrame.width) ||
            !NextInt(line, at, outFrame.height) || !NextWord(line, at, flags))
            return false;
        bool trimmed = false;
        if (flags == StringView(u8"r"))
            outFrame.rotated = true;
        else if (flags == StringView(u8"t"))
            trimmed = true;
        else if (flags == StringView(u8"rt"))
        {
            outFrame.rotated = true;
            trimmed = true;
        }
        else if (flags != StringView(u8"-"))
            return false;

        outFrame.sourceWidth = outFrame.width;
        outFrame.sourceHeight = outFrame.height;
        if (trimmed)
        {
            f32 offsetX = 0.0f;
            f32 offsetY = 0.0f;
            if (!NextFloat(line, at, offsetX) || !NextFloat(line, at, offsetY) || !NextInt(line, at, outFrame.sourceWidth) ||
                !NextInt(line, at, outFrame.sourceHeight))
                return false;
            outFrame.offset = Float2{offsetX, offsetY};
        }

        // The last word ended at a space or at the end; a line with no space there has no name.
        if (at > line.Size())
            return false;
        outFrame.name = String(line.SubStr(at, line.Size() - at));
        return true;
    }

    void Serialize(ISerializer& ar, SpriteFrameList& frames)
    {
        if (!ar.IsText())
        {
            foundation::core::Serialize(ar, frames.items);
            return;
        }

        const bool reading = ar.Mode() == SerializeMode::Read;
        u32 count = static_cast<u32>(frames.items.Size());
        ar.BeginArray(count);
        if (reading)
        {
            frames.items.Clear();
            if (!ar.IsPayloadOk())
                count = 0;
        }
        for (u32 i = 0; i < count; ++i)
        {
            String line = reading ? String() : SpriteFrameList::Format(frames.items[i]);
            ar.Text(line);
            if (!reading)
                continue;
            if (!ar.IsPayloadOk())
                break;
            SpriteFrame frame;
            if (!SpriteFrameList::TryParse(line.AsView(), frame))
            {
                ar.FailPayload(ErrorCode::InvalidArgument);
                break;
            }
            frames.items.PushBack(Move(frame));
        }
        ar.EndArray();
    }

    // === Clips ===

    f32 SpriteClip::Duration() const noexcept
    {
        return static_cast<f32>(frames.Size()) * Max(secondsPerFrame, 0.0f);
    }

    namespace
    {
        // The digits that end `rest` before its extension, minus one when there are none.
        [[nodiscard]] i64 TrailingNumber(StringView rest)
        {
            const usize dot = rest.FindLast(u8'.');
            const StringView stem = dot != StringView::kNotFound ? rest.SubStr(0, dot) : rest;
            usize start = stem.Size();
            while (start > 0 && IsDigit(stem[start - 1]))
                --start;
            if (start == stem.Size())
                return -1;
            const Optional<i64> number = ParseInt(stem.SubStr(start, stem.Size() - start));
            return number.HasValue() ? number.Value() : -1;
        }
    }

    void SpriteClip::FramesWithPrefix(Span<const String> frameNames, StringView prefix, Array<String>& outFrames)
    {
        struct Found
        {
            i64 number = 0;
            String name;
        };
        Array<Found> found;
        for (const String& name : frameNames)
        {
            const StringView view = name.AsView();
            if (view.StartsWith(prefix))
                found.PushBack(Found{TrailingNumber(view.SubStr(prefix.Size(), view.Size() - prefix.Size())), name});
        }
        found.Sort([](const Found& a, const Found& b)
                   { return a.number != b.number ? a.number < b.number : a.name.AsView().Compare(b.name.AsView()) < 0; });
        for (Found& entry : found)
            outFrames.PushBack(Move(entry.name));
    }

    i32 SpriteClipClock::FrameAt(const SpriteClip& clip, f32 time, bool& outEnded) noexcept
    {
        outEnded = false;
        const i32 count = static_cast<i32>(clip.frames.Size());
        if (count == 0)
        {
            outEnded = !clip.loop;
            return -1;
        }
        if (clip.secondsPerFrame <= 0.0f)
        {
            outEnded = !clip.loop;
            return clip.loop ? 0 : count - 1;
        }
        const i64 step = static_cast<i64>(Floor(Max(time, 0.0f) / clip.secondsPerFrame));
        if (clip.loop)
            return static_cast<i32>(step % count);
        if (step >= count)
        {
            outEnded = true;
            return count - 1;
        }
        return static_cast<i32>(step);
    }

    void SpriteClipClock::EventsBetween(const SpriteClip& clip, f32 from, f32 to, Array<const SpriteClipEvent*>& outEvents)
    {
        const f32 frameTime = clip.secondsPerFrame;
        const i32 count = static_cast<i32>(clip.frames.Size());
        if (clip.events.IsEmpty() || count == 0 || frameTime <= 0.0f || to <= from)
            return;
        from = Max(from, 0.0f);
        const f32 duration = static_cast<f32>(count) * frameTime;
        const i64 firstPass = static_cast<i64>(Floor(from / duration));
        const i64 lastPass = clip.loop ? static_cast<i64>(Floor(to / duration)) : 0;
        for (i64 pass = firstPass; pass <= lastPass; ++pass)
            for (const SpriteClipEvent& clipEvent : clip.events)
            {
                if (clipEvent.frame < 0 || clipEvent.frame >= count)
                    continue;
                const f32 at = static_cast<f32>(pass) * duration + static_cast<f32>(clipEvent.frame) * frameTime;
                if (at >= from && at < to)
                    outEvents.PushBack(&clipEvent);
            }
    }

    // === The quad ===

    SpriteFrameQuad SpriteFrameQuad::Of(const SpriteFrame& frame, i32 sheetWidth, i32 sheetHeight, f32 pixelsPerUnit, Float2 pivot,
                                        Float2 scale) noexcept
    {
        const f32 unit = pixelsPerUnit > 0.0f ? 1.0f / pixelsPerUnit : 1.0f;
        const f32 sourceWidth = static_cast<f32>(frame.sourceWidth > 0 ? frame.sourceWidth : frame.width);
        const f32 sourceHeight = static_cast<f32>(frame.sourceHeight > 0 ? frame.sourceHeight : frame.height);

        // The kept rectangle's centre from the pivot, in pixels: from the picture's bottom left it
        // is half the picture and the trim offset.
        const f32 centreX = 0.5f * sourceWidth + frame.offset.x - pivot.x * sourceWidth;
        const f32 centreY = 0.5f * sourceHeight + frame.offset.y - pivot.y * sourceHeight;

        const f32 sheetSpanX = static_cast<f32>(frame.rotated ? frame.height : frame.width);
        const f32 sheetSpanY = static_cast<f32>(frame.rotated ? frame.width : frame.height);
        const f32 inverseWidth = sheetWidth > 0 ? 1.0f / static_cast<f32>(sheetWidth) : 0.0f;
        const f32 inverseHeight = sheetHeight > 0 ? 1.0f / static_cast<f32>(sheetHeight) : 0.0f;
        SpriteFrameQuad quad;
        quad.size = Float2{static_cast<f32>(frame.width) * unit * scale.x, static_cast<f32>(frame.height) * unit * scale.y};
        quad.offset = Float2{centreX * unit * scale.x, centreY * unit * scale.y};
        quad.uvRect = Float4{static_cast<f32>(frame.x) * inverseWidth, static_cast<f32>(frame.y) * inverseHeight,
                             sheetSpanX * inverseWidth, sheetSpanY * inverseHeight};
        quad.rotated = frame.rotated;
        return quad;
    }

    Float2 SpriteFrameQuad::PivotOffset(Float2 size, Float2 pivot) noexcept
    {
        return Float2{(0.5f - pivot.x) * size.x, (0.5f - pivot.y) * size.y};
    }

    // === The property list ===

    namespace
    {
        [[nodiscard]] String TextOf(const foundation::xml::XmlElement& element)
        {
            String text;
            element.GetTextContent(text);
            return text;
        }

        [[nodiscard]] bool ReadValue(const foundation::xml::XmlElement& element, JsonValue& out);

        // Keys and values alternate; a key without its value is malformed.
        [[nodiscard]] bool ReadDict(const foundation::xml::XmlElement& element, JsonValue& out)
        {
            out = JsonValue::MakeObject();
            for (const foundation::xml::XmlElement* key = element.FirstChildElement(); key != nullptr;)
            {
                const foundation::xml::XmlElement* value = key->NextSiblingElement();
                if (key->TagName() != StringView(u8"key") || value == nullptr)
                    return false;
                JsonValue read;
                if (!ReadValue(*value, read))
                    return false;
                out.Set(TextOf(*key), Move(read));
                key = value->NextSiblingElement();
            }
            return true;
        }

        bool ReadValue(const foundation::xml::XmlElement& element, JsonValue& out)
        {
            const StringView tag = element.TagName();
            if (tag == StringView(u8"dict"))
                return ReadDict(element, out);
            if (tag == StringView(u8"array"))
            {
                out = JsonValue::MakeArray();
                for (const foundation::xml::XmlElement* item = element.FirstChildElement(); item != nullptr;
                     item = item->NextSiblingElement())
                {
                    JsonValue read;
                    if (!ReadValue(*item, read))
                        return false;
                    out.Add(Move(read));
                }
                return true;
            }
            if (tag == StringView(u8"string") || tag == StringView(u8"date") || tag == StringView(u8"data"))
            {
                out = JsonValue::MakeString(TextOf(element));
                return true;
            }
            if (tag == StringView(u8"integer") || tag == StringView(u8"real"))
            {
                const Optional<f64> number = ParseFloat(TextOf(element).AsView());
                if (!number.HasValue())
                    return false;
                out = JsonValue::MakeNumber(number.Value());
                return true;
            }
            if (tag == StringView(u8"true") || tag == StringView(u8"false"))
            {
                out = JsonValue::MakeBool(tag == StringView(u8"true"));
                return true;
            }
            return false;
        }
    }

    bool ReadPropertyList(IAllocator& allocator, StringView text, JsonValue& outRoot)
    {
        foundation::xml::XmlDocument document(allocator);
        if (document.Parse(text) != foundation::xml::XmlResult::Ok)
            return false;
        const foundation::xml::XmlElement* root = document.RootElement();
        if (root == nullptr || root->TagName() != StringView(u8"plist"))
            return false;
        const foundation::xml::XmlElement* value = root->FirstChildElement();
        return value != nullptr && ReadValue(*value, outRoot);
    }

    // === The cocos2d sheet ===

    namespace
    {
        // The numbers of "{a,b}" or "{{a,b},{c,d}}", braces and spaces stepped over; false unless
        // there are exactly `count`.
        [[nodiscard]] bool ParseNumbers(StringView text, f32* out, usize count)
        {
            usize found = 0;
            usize start = 0;
            for (usize i = 0; i <= text.Size(); ++i)
            {
                const bool end = i == text.Size();
                const utf8char c = end ? u8',' : text[i];
                if (c != u8',' && c != u8'{' && c != u8'}')
                    continue;
                const StringView part = Trimmed(text.SubStr(start, i - start));
                start = i + 1;
                if (part.IsEmpty())
                    continue;
                const Optional<f64> number = ParseFloat(part);
                if (!number.HasValue() || found == count)
                    return false;
                out[found++] = static_cast<f32>(number.Value());
            }
            return found == count;
        }

        [[nodiscard]] bool Pair(const JsonValue& entry, StringView key, f32& a, f32& b)
        {
            const JsonValue value = entry.Get(String(key));
            f32 numbers[2] = {};
            if (!value.IsString() || !ParseNumbers(value.AsString().AsView(), numbers, 2))
                return false;
            a = numbers[0];
            b = numbers[1];
            return true;
        }

        [[nodiscard]] f64 Number(const JsonValue& entry, StringView key, f64 fallback)
        {
            const JsonValue value = entry.Get(String(key));
            if (value.IsNumber())
                return value.AsNumber();
            if (value.IsString())
            {
                const Optional<f64> parsed = ParseFloat(value.AsString().AsView());
                return parsed.HasValue() ? parsed.Value() : fallback;
            }
            return fallback;
        }

        [[nodiscard]] bool ReadFrame(const JsonValue& entry, i32 format, SpriteFrame& frame)
        {
            if (format == 0)
            {
                frame.x = static_cast<i32>(Number(entry, u8"x", 0.0));
                frame.y = static_cast<i32>(Number(entry, u8"y", 0.0));
                frame.width = static_cast<i32>(Number(entry, u8"width", 0.0));
                frame.height = static_cast<i32>(Number(entry, u8"height", 0.0));
                frame.offset = Float2{static_cast<f32>(Number(entry, u8"offsetX", 0.0)), static_cast<f32>(Number(entry, u8"offsetY", 0.0))};
                frame.sourceWidth = static_cast<i32>(Number(entry, u8"originalWidth", frame.width));
                frame.sourceHeight = static_cast<i32>(Number(entry, u8"originalHeight", frame.height));
                return frame.width > 0 && frame.height > 0;
            }

            // One and two name the rectangle "frame", three "textureRect"; three's offset, source
            // size and turn have their own names too. Only two and three can turn a frame.
            const bool three = format == 3;
            const JsonValue rect = entry.Get(String(three ? u8"textureRect" : u8"frame"));
            f32 numbers[4] = {};
            if (!rect.IsString() || !ParseNumbers(rect.AsString().AsView(), numbers, 4))
                return false;
            frame.x = static_cast<i32>(numbers[0]);
            frame.y = static_cast<i32>(numbers[1]);
            frame.width = static_cast<i32>(numbers[2]);
            frame.height = static_cast<i32>(numbers[3]);
            frame.sourceWidth = frame.width;
            frame.sourceHeight = frame.height;
            f32 a = 0.0f;
            f32 b = 0.0f;
            if (Pair(entry, three ? u8"spriteOffset" : u8"offset", a, b))
                frame.offset = Float2{a, b};
            if (Pair(entry, three ? u8"spriteSourceSize" : u8"sourceSize", a, b))
            {
                frame.sourceWidth = static_cast<i32>(a);
                frame.sourceHeight = static_cast<i32>(b);
            }
            const JsonValue rotated = entry.Get(String(three ? u8"textureRotated" : u8"rotated"));
            if (format >= 2 && rotated.IsBool())
                frame.rotated = rotated.AsBool();
            return frame.width > 0 && frame.height > 0;
        }
    }

    bool CocosSpriteSheet::IsSpriteSheet(IAllocator& allocator, StringView text)
    {
        JsonValue root;
        return ReadPropertyList(allocator, text, root) && root.IsObject() && root.Get(String(u8"frames")).IsObject();
    }

    Result<CocosSpriteSheet> CocosSpriteSheet::Read(IAllocator& allocator, StringView text)
    {
        JsonValue root;
        if (!ReadPropertyList(allocator, text, root) || !root.IsObject() || !root.Get(String(u8"frames")).IsObject())
            return Err(ErrorCode::InvalidArgument);
        const JsonValue frames = root.Get(String(u8"frames"));

        CocosSpriteSheet sheet;
        i32 format = 0;
        const JsonValue metadata = root.Get(String(u8"metadata"));
        if (metadata.IsObject())
        {
            format = static_cast<i32>(Number(metadata, u8"format", 0.0));
            const JsonValue real = metadata.Get(String(u8"realTextureFileName"));
            const JsonValue named = metadata.Get(String(u8"textureFileName"));
            sheet.textureFileName = real.IsString() ? real.AsString() : named.AsString();
            f32 width = 0.0f;
            f32 height = 0.0f;
            if (Pair(metadata, u8"size", width, height))
            {
                sheet.width = static_cast<i32>(width);
                sheet.height = static_cast<i32>(height);
            }
        }
        if (format < 0 || format > 3)
            return Err(ErrorCode::NotSupported);

        Array<String> names;
        for (const String& name : frames.Keys())
            names.PushBack(name);
        names.Sort([](const String& a, const String& b) { return a.AsView().Compare(b.AsView()) < 0; });
        for (const String& name : names)
        {
            const JsonValue entry = frames.Get(name);
            SpriteFrame frame;
            frame.name = name;
            if (!entry.IsObject() || !ReadFrame(entry, format, frame))
                return Err(ErrorCode::InvalidArgument);
            sheet.frames.PushBack(Move(frame));
        }
        return sheet;
    }
}
