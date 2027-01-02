// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites - the frames' and clips' serialization and reflection, the frames' stored form,
// the clip clock and the frame quad.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module foundation.sprites;

import foundation.core;

using namespace foundation::core;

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
}
