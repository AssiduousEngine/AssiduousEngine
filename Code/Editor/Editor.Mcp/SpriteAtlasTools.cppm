// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Mcp - :sprite_atlas_tools partition
//
// sprite_atlas_read / sprite_atlas_edit: a sprite atlas for an agent. The read gives the atlas's
// texture, scale and sheet size, its frames, and its clips. The edit adds, replaces and
// removes clips and sets the scale, then writes the atlas once; a clip naming a frame the sheet
// does not have refuses the call and nothing is written.

module;
#include "Core/Prelude.h"

export module editor.mcp:sprite_atlas_tools;

import foundation.core;
import foundation.json;
import foundation.content;
import foundation.mcp;
import foundation.sprites;
import pipeline.core;
import sprites.pipeline;
import editor.project;
import :session;

using namespace foundation::core;
using foundation::json::JsonValue;
namespace content = foundation::content;
namespace sprites = foundation::sprites;

export namespace editor::mcp
{
    /// The sprite atlas tools, as static members: GCC cannot read back a partition whose
    /// namespace-scope inline function instantiates a template.
    struct SpriteAtlasTools
    {
        /// How many tools Register registers (part of kEngineToolCount).
        static constexpr usize kToolCount = 2;

        /// The atlas `guid` names, read, and its frames. An atlas saved before atlases held their
        /// frames takes them from its file here, so an edit writes them with it.
        struct Opened
        {
            content::Instance* instance = nullptr;
            RefPtr<pipeline::SpriteAtlasAsset> atlas;
            Array<sprites::SpriteFrame> frames;
        };

        [[nodiscard]] static Result<Opened, String> Open(const ProjectSession& session, const JsonValue& args)
        {
            if (session.project == nullptr)
                return Err(String(u8"no project is open (call project_open first)"));
            Guid id;
            if (!Guid::TryParse(args.Get(u8"guid").AsString().AsView(), id))
                return Err(String(u8"`guid` is not a valid guid"));
            Opened opened;
            opened.instance = session.project->SourceDb().GetInstance(id);
            if (opened.instance == nullptr)
                return Err(String(u8"no asset with that guid in the open project"));
            RefPtr<ISerializable> object = opened.instance->ReadObject();
            auto* atlas = Cast<pipeline::SpriteAtlasAsset>(object.Get());
            if (atlas == nullptr)
                return Err(Format(u8"'{}' is not a sprite atlas (asset_list's type SpriteAtlasAsset)", opened.instance->Name()));
            opened.atlas = RefPtr<pipeline::SpriteAtlasAsset>(atlas);
            if (!atlas->HasOwnFrames())
            {
                pipeline::AssetBuildContext context{session.project->Allocator()};
                context.sources = &session.project->SourcesMount();
                Result<pipeline::PropertyListSpriteSheet> sheet = pipeline::SpriteAtlasAssetBuilder::ReadSheet(*atlas, context);
                if (!sheet.HasValue())
                    return Err(Format(u8"could not read '{}''s sheet {} as a sprite sheet", opened.instance->Name(), atlas->fileName.View()));
                atlas->TakeSheet(Move(sheet.Value()));
            }
            opened.frames = atlas->frames.items;
            return opened;
        }

        /// A clip from its JSON, its frames checked against the sheet's; why when refused.
        [[nodiscard]] static Result<sprites::SpriteClip, String> ReadClip(const JsonValue& json, const Array<sprites::SpriteFrame>& frames)
        {
            const String name = json.Get(u8"name").AsString();
            if (name.IsEmpty())
                return Err(String(u8"a clip needs a `name`"));
            sprites::SpriteClip clip;
            clip.name = name;
            const JsonValue listed = json.Get(u8"frames");
            const String prefix = json.Get(u8"framePrefix").AsString();
            if (listed.IsArray())
            {
                for (i64 i = 0; i < listed.Count(); ++i)
                    clip.frames.PushBack(listed.At(i).AsString());
            }
            else if (!prefix.IsEmpty())
            {
                Array<String> names;
                for (const sprites::SpriteFrame& frame : frames)
                    names.PushBack(frame.name);
                sprites::SpriteClip::FramesWithPrefix(names.AsSpan(), prefix.AsView(), clip.frames);
                if (clip.frames.IsEmpty())
                    return Err(Format(u8"no frame of the sheet starts with '{}'", prefix.AsView()));
            }
            else
                return Err(Format(u8"clip '{}' needs `frames` or `framePrefix`", name.AsView()));

            for (const String& wanted : clip.frames)
            {
                bool found = false;
                for (const sprites::SpriteFrame& frame : frames)
                    found = found || frame.name == wanted;
                if (!found)
                    return Err(Format(u8"the sheet has no frame '{}' (sprite_atlas_read lists them)", wanted.AsView()));
            }

            const JsonValue seconds = json.Get(u8"secondsPerFrame");
            if (!seconds.IsNull())
            {
                if (!seconds.IsNumber() || seconds.AsNumber() <= 0.0)
                    return Err(String(u8"`secondsPerFrame` is a number above nought"));
                clip.secondsPerFrame = static_cast<f32>(seconds.AsNumber());
            }
            clip.loop = json.Get(u8"loop").AsBool(true);
            const JsonValue events = json.Get(u8"events");
            for (i64 i = 0; i < events.Count(); ++i)
            {
                const JsonValue entry = events.At(i);
                const i64 frame = entry.Get(u8"frame").IsNumber() ? entry.Get(u8"frame").AsInt(-1) : -1;
                const String eventName = entry.Get(u8"name").AsString();
                if (frame < 0 || frame >= static_cast<i64>(clip.frames.Size()) || eventName.IsEmpty())
                    return Err(Format(u8"event {} needs a `name` and a `frame` from 0 to {}", i, static_cast<i64>(clip.frames.Size()) - 1));
                clip.events.PushBack(sprites::SpriteClipEvent{static_cast<i32>(frame), eventName});
            }
            return clip;
        }

        /// The atlas as the read gives it; `frames` null leaves the frames out.
        [[nodiscard]] static JsonValue AtlasJson(const content::Instance& instance, const pipeline::SpriteAtlasAsset& atlas,
                                                 const Array<sprites::SpriteFrame>* frames, StringView prefix)
        {
            JsonValue out = JsonValue::MakeObject();
            out.Set(u8"guid", detail::GuidToJson(instance.Id()));
            out.Set(u8"name", JsonValue::MakeString(String(instance.Name())));
            out.Set(u8"sheet", JsonValue::MakeString(String(atlas.fileName.View())));
            out.Set(u8"texture", atlas.texture.id.IsNil() ? JsonValue::MakeNull() : detail::GuidToJson(atlas.texture.id));
            out.Set(u8"pixelsPerUnit", JsonValue::MakeNumber(atlas.pixelsPerUnit));
            out.Set(u8"sheetWidth", JsonValue::MakeNumber(atlas.sheetWidth));
            out.Set(u8"sheetHeight", JsonValue::MakeNumber(atlas.sheetHeight));
            if (frames != nullptr)
            {
                JsonValue list = JsonValue::MakeArray();
                for (const sprites::SpriteFrame& frame : *frames)
                {
                    if (!frame.name.AsView().StartsWith(prefix))
                        continue;
                    JsonValue entry = JsonValue::MakeObject();
                    entry.Set(u8"name", JsonValue::MakeString(frame.name));
                    entry.Set(u8"x", JsonValue::MakeNumber(frame.x));
                    entry.Set(u8"y", JsonValue::MakeNumber(frame.y));
                    entry.Set(u8"width", JsonValue::MakeNumber(frame.width));
                    entry.Set(u8"height", JsonValue::MakeNumber(frame.height));
                    entry.Set(u8"sourceWidth", JsonValue::MakeNumber(frame.sourceWidth));
                    entry.Set(u8"sourceHeight", JsonValue::MakeNumber(frame.sourceHeight));
                    JsonValue offset = JsonValue::MakeArray();
                    offset.Add(JsonValue::MakeNumber(frame.offset.x));
                    offset.Add(JsonValue::MakeNumber(frame.offset.y));
                    entry.Set(u8"offset", Move(offset));
                    entry.Set(u8"rotated", JsonValue::MakeBool(frame.rotated));
                    list.Add(Move(entry));
                }
                out.Set(u8"frames", Move(list));
            }
            JsonValue clips = JsonValue::MakeArray();
            for (const sprites::SpriteClip& clip : atlas.clips)
            {
                JsonValue entry = JsonValue::MakeObject();
                entry.Set(u8"name", JsonValue::MakeString(clip.name));
                JsonValue names = JsonValue::MakeArray();
                for (const String& frame : clip.frames)
                    names.Add(JsonValue::MakeString(frame));
                entry.Set(u8"frames", Move(names));
                entry.Set(u8"secondsPerFrame", JsonValue::MakeNumber(clip.secondsPerFrame));
                entry.Set(u8"loop", JsonValue::MakeBool(clip.loop));
                entry.Set(u8"duration", JsonValue::MakeNumber(clip.Duration()));
                JsonValue events = JsonValue::MakeArray();
                for (const sprites::SpriteClipEvent& clipEvent : clip.events)
                {
                    JsonValue e = JsonValue::MakeObject();
                    e.Set(u8"frame", JsonValue::MakeNumber(clipEvent.frame));
                    e.Set(u8"name", JsonValue::MakeString(clipEvent.name));
                    events.Add(Move(e));
                }
                entry.Set(u8"events", Move(events));
                clips.Add(Move(entry));
            }
            out.Set(u8"clips", Move(clips));
            return out;
        }

        /// The edit's changes to `atlas`, in order: removals, then clips, then the scale. Why when
        /// refused, nothing written by the caller then.
        [[nodiscard]] static Result<bool, String> Apply(pipeline::SpriteAtlasAsset& atlas, const Array<sprites::SpriteFrame>& frames,
                                                       const JsonValue& args)
        {
            const JsonValue removals = args.Get(u8"removeClips");
            for (i64 i = 0; i < removals.Count(); ++i)
            {
                const String name = removals.At(i).AsString();
                bool removed = false;
                for (usize at = atlas.clips.Size(); at > 0; --at)
                    if (atlas.clips[at - 1].name == name)
                    {
                        atlas.clips.RemoveAt(at - 1);
                        removed = true;
                    }
                if (!removed)
                    return Err(Format(u8"no clip '{}' to remove", name.AsView()));
            }

            const JsonValue clips = args.Get(u8"clips");
            for (i64 i = 0; i < clips.Count(); ++i)
            {
                Result<sprites::SpriteClip, String> clip = ReadClip(clips.At(i), frames);
                if (!clip.HasValue())
                    return Err(Format(u8"clip {} refused - {}", i, clip.Error().AsView()));
                bool replaced = false;
                for (sprites::SpriteClip& existing : atlas.clips)
                    if (!replaced && existing.name == clip.Value().name)
                    {
                        existing = clip.Value();
                        replaced = true;
                    }
                if (!replaced)
                    atlas.clips.PushBack(Move(clip.Value()));
            }

            const JsonValue scale = args.Get(u8"pixelsPerUnit");
            if (!scale.IsNull())
            {
                if (!scale.IsNumber() || scale.AsNumber() <= 0.0)
                    return Err(String(u8"`pixelsPerUnit` is a number above nought"));
                atlas.pixelsPerUnit = static_cast<f32>(scale.AsNumber());
            }
            return true;
        }

        static void Register(foundation::mcp::McpServer& server, ProjectSession& session)
        {
            using foundation::mcp::SchemaBuilder;
            using foundation::mcp::ToolResult;
            ProjectSession* s = &session;

            server.RegisterTool(
                u8"sprite_atlas_read",
                u8"A sprite atlas (a sprite sheet, such as one imported from a property list .plist): its texture, its "
                u8"pixels per unit, the sheet's size (sheetWidth, sheetHeight; 0 when not known), its frames (name, rectangle on the sheet, untrimmed size, trim offset, rotated), and its clips (name, frames "
                u8"in order, secondsPerFrame, loop, duration, events at a frame). `framePrefix` lists only the frames "
                u8"starting with it.",
                SchemaBuilder()
                    .Str(u8"guid", u8"the atlas's guid (asset_list: type SpriteAtlasAsset)", true)
                    .Str(u8"framePrefix", u8"only the frames whose names start with this")
                    .Build(),
                foundation::mcp::ToolAnnotations::ReadOnly(),
                [s](const JsonValue& args) -> ToolResult
                {
                    Result<Opened, String> opened = Open(*s, args);
                    if (!opened.HasValue())
                        return Err(Move(opened.Error()));
                    const String prefix = args.Get(u8"framePrefix").AsString();
                    return AtlasJson(*opened.Value().instance, *opened.Value().atlas, &opened.Value().frames, prefix.AsView());
                });

            server.RegisterTool(
                u8"sprite_atlas_edit",
                u8"Edit a sprite atlas's clips and scale, written once; a refused clip refuses the call and nothing is "
                u8"written. `clips` is a list of {name, frames? (frame names in order) or framePrefix? (every frame "
                u8"starting with it, ordered by the number its name ends in), secondsPerFrame? (default 0.1), loop? "
                u8"(default true), events? ([{frame (the clip's frame from 0), name}])}; a clip of an existing name "
                u8"replaces it. `removeClips` names clips to remove. `pixelsPerUnit` sets the scale. A sprite draws a "
                u8"frame by its SpriteComponent's atlas and frame; a SpriteAnimatorComponent plays a clip by name (clip, "
                u8"or its manager's Play), raising spriteEvent at its events and spriteFinished when a clip played once "
                u8"ends. Returns the atlas as sprite_atlas_read gives it, without its frames. asset_cook before a game "
                u8"plays it.",
                SchemaBuilder()
                    .Str(u8"guid", u8"the atlas's guid", true)
                    .Arr(u8"clips", u8"object", u8"clips to add, or to replace by name")
                    .Arr(u8"removeClips", u8"string", u8"names of clips to remove")
                    .Number(u8"pixelsPerUnit", u8"how many sheet pixels make one world unit")
                    .Build(),
                foundation::mcp::ToolAnnotations::Overwrites(),
                [s](const JsonValue& args) -> ToolResult
                {
                    Result<Opened, String> opened = Open(*s, args);
                    if (!opened.HasValue())
                        return Err(Move(opened.Error()));
                    Opened& atlas = opened.Value();
                    Result<bool, String> applied = Apply(*atlas.atlas, atlas.frames, args);
                    if (!applied.HasValue())
                        return Err(Format(u8"{}. Nothing was written.", applied.Error().AsView()));
                    if (!atlas.instance->WriteObject(*atlas.atlas).IsOk())
                        return Err(Format(u8"could not write '{}'", atlas.instance->Name()));
                    if (s->onAssetWritten)
                        s->onAssetWritten(atlas.instance->Id());
                    return AtlasJson(*atlas.instance, *atlas.atlas, nullptr, {});
                });
        }
    };
}
