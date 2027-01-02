// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Integration.Mcp - an agent brings in a sprite sheet's property list, reads the frames and sheet
// size the atlas holds, authors its clips with sprite_atlas_edit and cooks it.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.json;
import foundation.mcp;
import foundation.vfs;
import foundation.image;
import foundation.image.io;
import pipeline.core;
import pipeline.importer;
import pipeline.registration;
import engine.composition;
import editor.project;
import editor.mcp;

using namespace foundation::core;
using namespace foundation::mcp;
namespace json = foundation::json;
using foundation::json::JsonValue;

namespace
{
    struct SpriteAnswer
    {
        bool error = false;
        JsonValue value;
        String text;
    };

    SpriteAnswer SpriteCall(McpServer& server, StringView tool, StringView arguments)
    {
        JsonValue params = JsonValue::MakeObject();
        params.Set(u8"name", JsonValue::MakeString(String(tool)));
        params.Set(u8"arguments", JsonValue::Parse(String(arguments)));
        JsonValue request = JsonValue::MakeObject();
        request.Set(u8"jsonrpc", JsonValue::MakeString(u8"2.0"));
        request.Set(u8"id", JsonValue::MakeNumber(1));
        request.Set(u8"method", JsonValue::MakeString(u8"tools/call"));
        request.Set(u8"params", Move(params));
        LineOutcome line = server.HandleLine(request.ToString().AsView());
        REQUIRE(line.state == LineState::Answered);
        const JsonValue response = json::Parse(line.response.AsView()).value;
        REQUIRE(response.Has(u8"result"));
        SpriteAnswer answer;
        answer.error = response.Get(u8"result").Get(u8"isError").AsBool();
        answer.text = response.Get(u8"result").Get(u8"content").At(0).Get(u8"text").AsString();
        answer.value = JsonValue::Parse(answer.text);
        return answer;
    }

    constexpr StringView kHeroSheet =
        u8"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>frames</key><dict>"
        u8"<key>hero_run_1.png</key><dict><key>frame</key><string>{{0,0},{1,1}}</string>"
        u8"<key>offset</key><string>{0,0}</string><key>rotated</key><false/><key>sourceSize</key><string>{1,1}</string></dict>"
        u8"<key>hero_run_2.png</key><dict><key>frame</key><string>{{1,0},{1,1}}</string>"
        u8"<key>offset</key><string>{0,0}</string><key>rotated</key><false/><key>sourceSize</key><string>{1,1}</string></dict>"
        u8"<key>hero_run_10.png</key><dict><key>frame</key><string>{{0,1},{1,1}}</string>"
        u8"<key>offset</key><string>{0,0}</string><key>rotated</key><true/><key>sourceSize</key><string>{1,1}</string></dict>"
        u8"<key>hero_idle.png</key><dict><key>frame</key><string>{{1,1},{1,1}}</string>"
        u8"<key>offset</key><string>{0,0}</string><key>rotated</key><false/><key>sourceSize</key><string>{1,1}</string></dict>"
        u8"</dict><key>metadata</key><dict><key>format</key><integer>2</integer>"
        u8"<key>size</key><string>{2,2}</string><key>textureFileName</key><string>hero.png</string></dict></dict></plist>";
}

TEST_CASE("integration.mcp: an agent brings in a sprite sheet, authors its clips and cooks it")
{
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    pipeline::ImporterRegistry importers{DefaultAllocator()};
    pipeline::RegisterPipelineTypes();
    pipeline::RegisterAllBuilders(builders, foundation::vfs::FindDataRoot());
    pipeline::RegisterAllImporters(importers);
    engine::RegisterAllSceneComponentReflection();
    pipeline::AssetCreatorRegistry creators{DefaultAllocator()};
    (void)pipeline::RegisterAllCreators(creators);
    editor::EditorLogBuffer logBuffer{DefaultAllocator()};
    editor::mcp::ProjectSession session;
    editor::mcp::ProjectOwner owner;
    McpServer server;
    server.Paths().AddFolder(GetCurrentDirectory().AsView());
    editor::mcp::InlineProjectOperations operations(session, builders, String(), String());
    editor::mcp::RegisterEngineTools(server, session, builders, importers, creators, logBuffer, editor::mcp::EngineToolPaths{}, operations);
    editor::mcp::RegisterProjectOpenTools(server, session, owner);

    (void)RemoveDirectoryRecursive(u8"mcp_sprites");
    (void)RemoveDirectoryRecursive(u8"mcp_sprites_drop");
    REQUIRE(CreateDirectories(u8"mcp_sprites_drop"));
    REQUIRE(WriteFile(u8"mcp_sprites_drop/hero.plist",
                      Span<const byte>(reinterpret_cast<const byte*>(kHeroSheet.Data()), kHeroSheet.Size()))
                .IsOk());
    foundation::image::Image picture(2, 2, foundation::image::PixelFormat::RGBA8);
    for (u8& value : picture.PixelDataMut())
        value = 255;
    REQUIRE(foundation::image::io::SaveImage(picture, u8"mcp_sprites_drop/hero.png", foundation::image::io::ImageFileFormat::PNG).IsOk());

    REQUIRE_FALSE(SpriteCall(server, u8"project_create", u8"{\"directory\":\"mcp_sprites\",\"name\":\"Sheets\"}").error);
    REQUIRE_FALSE(SpriteCall(server, u8"project_open", u8"{\"directory\":\"mcp_sprites\"}").error);
    const String source = PathJoin(GetCurrentDirectory().AsView(), u8"mcp_sprites_drop/hero.plist");
    // Built as a value, so the path is escaped: a Windows path's backslashes pasted into JSON text
    // make it invalid.
    JsonValue importArguments = JsonValue::MakeObject();
    importArguments.Set(u8"source", JsonValue::MakeString(source));
    const SpriteAnswer imported = SpriteCall(server, u8"asset_import", importArguments.ToString().AsView());
    REQUIRE_MESSAGE(!imported.error, imported.text);
    const String guid = imported.value.Get(u8"guid").AsString();
    REQUIRE_FALSE(guid.IsEmpty());

    // The read: the sheet's frames, narrowed by a prefix, and no clips yet.
    const SpriteAnswer read =
        SpriteCall(server, u8"sprite_atlas_read", Format(u8"{{\"guid\":\"{}\",\"framePrefix\":\"hero_run\"}}", guid.AsView()).AsView());
    REQUIRE_MESSAGE(!read.error, read.text);
    CHECK(read.value.Get(u8"frames").Count() == 3);
    CHECK_FALSE(read.value.Get(u8"texture").IsNull());
    CHECK(read.value.Get(u8"clips").Count() == 0);
    CHECK(read.value.Get(u8"sheetWidth").AsNumber() == doctest::Approx(2.0));
    CHECK(read.value.Get(u8"sheetHeight").AsNumber() == doctest::Approx(2.0));

    // Clips by prefix (ordered by their numbers) and by name, with an event, and the scale.
    const SpriteAnswer edited = SpriteCall(
        server, u8"sprite_atlas_edit",
        Format(u8"{{\"guid\":\"{}\",\"pixelsPerUnit\":16,\"clips\":[{{\"name\":\"run\",\"framePrefix\":\"hero_run_\","
               u8"\"secondsPerFrame\":0.05,\"events\":[{{\"frame\":1,\"name\":\"step\"}}]}},"
               u8"{{\"name\":\"idle\",\"frames\":[\"hero_idle.png\"],\"loop\":false}}]}}",
               guid.AsView())
            .AsView());
    REQUIRE_MESSAGE(!edited.error, edited.text);
    CHECK(edited.value.Get(u8"pixelsPerUnit").AsNumber() == doctest::Approx(16.0));
    const JsonValue run = edited.value.Get(u8"clips").At(0);
    CHECK(run.Get(u8"frames").At(0).AsString() == StringView(u8"hero_run_1.png"));
    CHECK(run.Get(u8"frames").At(2).AsString() == StringView(u8"hero_run_10.png"));
    CHECK(run.Get(u8"events").At(0).Get(u8"name").AsString() == StringView(u8"step"));
    CHECK_FALSE(edited.value.Get(u8"clips").At(1).Get(u8"loop").AsBool(true));
    CHECK(edited.value.Get(u8"frames").IsNull()); // the edit's answer leaves the frames out

    // A clip naming a frame the sheet does not have refuses the call, and nothing is written.
    const SpriteAnswer refused = SpriteCall(
        server, u8"sprite_atlas_edit",
        Format(u8"{{\"guid\":\"{}\",\"removeClips\":[\"idle\"],\"clips\":[{{\"name\":\"jump\",\"frames\":[\"hero_jump.png\"]}}]}}",
               guid.AsView())
            .AsView());
    CHECK(refused.error);
    CHECK(refused.text.AsView().Find(StringView(u8"Nothing was written")) != StringView::kNotFound);
    const SpriteAnswer after = SpriteCall(server, u8"sprite_atlas_read", Format(u8"{{\"guid\":\"{}\"}}", guid.AsView()).AsView());
    CHECK(after.value.Get(u8"clips").Count() == 2);

    // Removed by name, then the project cooks.
    const SpriteAnswer removed =
        SpriteCall(server, u8"sprite_atlas_edit", Format(u8"{{\"guid\":\"{}\",\"removeClips\":[\"idle\"]}}", guid.AsView()).AsView());
    REQUIRE_MESSAGE(!removed.error, removed.text);
    CHECK(removed.value.Get(u8"clips").Count() == 1);
    const SpriteAnswer cooked = SpriteCall(server, u8"asset_cook", u8"{}");
    REQUIRE_MESSAGE(!cooked.error, cooked.text);
    CHECK(cooked.value.Get(u8"failed").AsNumber() == doctest::Approx(0.0));
    CHECK(cooked.value.Get(u8"cooked").AsNumber() >= 2.0); // the atlas and its texture

    (void)RemoveDirectoryRecursive(u8"mcp_sprites");
    (void)RemoveDirectoryRecursive(u8"mcp_sprites_drop");
}
