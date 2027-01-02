// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - reading a sprite sheet's property list: the XML property list into JSON values,
// and the sheet it describes in any of the frame layouts 0 to 3. A foreign format, read only by the
// importer and, for an atlas saved before atlases held their frames, by the cook in memory.

module;
#include "Core/Prelude.h"

module sprites.pipeline;

import foundation.core;
import foundation.json;
import foundation.xml;
import foundation.sprites;

using namespace foundation::core;
using foundation::json::JsonValue;
using foundation::sprites::SpriteFrame;

namespace pipeline
{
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

    // === The sheet ===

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

    bool PropertyListSpriteSheet::IsSpriteSheet(IAllocator& allocator, StringView text)
    {
        JsonValue root;
        return ReadPropertyList(allocator, text, root) && root.IsObject() && root.Get(String(u8"frames")).IsObject();
    }

    Result<PropertyListSpriteSheet> PropertyListSpriteSheet::Read(IAllocator& allocator, StringView text)
    {
        JsonValue root;
        if (!ReadPropertyList(allocator, text, root) || !root.IsObject() || !root.Get(String(u8"frames")).IsObject())
            return Err(ErrorCode::InvalidArgument);
        const JsonValue frames = root.Get(String(u8"frames"));

        PropertyListSpriteSheet sheet;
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
            // An asset stores a frame a line, its name last: a name must be there and hold no break.
            if (name.IsEmpty() || name.AsView().Contains(StringView(u8"\n")) || name.AsView().Contains(StringView(u8"\r")))
                return Err(ErrorCode::InvalidArgument);
            SpriteFrame frame;
            frame.name = name;
            if (!entry.IsObject() || !ReadFrame(entry, format, frame))
                return Err(ErrorCode::InvalidArgument);
            sheet.frames.PushBack(Move(frame));
        }
        return sheet;
    }
}
