// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - a sheet's property list brought in with its texture, cooked from the asset
// alone, and brought in again; an atlas saved before atlases held their frames; a particle system's
// list and a sheet without its texture refused.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.resource;
import foundation.texture;
import foundation.texture.resource;
import foundation.sprites;
import foundation.sprites.resource;
import pipeline.core;
import pipeline.importer;
import texture.pipeline;
import sprites.pipeline;
import foundation.xml;
import foundation.xml.serialization;

using namespace foundation::core;
namespace content = foundation::content;
namespace sprites = foundation::sprites;

namespace
{
    constexpr StringView kSheet =
        u8"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        u8"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        u8"\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">"
        u8"<dict><key>frames</key><dict>"
        u8"<key>hero_idle_000.png</key><dict>"
        u8"<key>frame</key><string>{{2,2},{32,48}}</string>"
        u8"<key>offset</key><string>{0,0}</string><key>rotated</key><false/>"
        u8"<key>sourceSize</key><string>{32,48}</string></dict>"
        u8"<key>hero_idle_001.png</key><dict>"
        u8"<key>frame</key><string>{{36,2},{32,48}}</string>"
        u8"<key>offset</key><string>{0,0}</string><key>rotated</key><true/>"
        u8"<key>sourceSize</key><string>{32,48}</string></dict>"
        u8"</dict><key>metadata</key><dict><key>format</key><integer>2</integer>"
        u8"<key>size</key><string>{128,64}</string>"
        u8"<key>textureFileName</key><string>hero_pages.png</string></dict></dict></plist>";

    bool WriteText(StringView path, StringView text)
    {
        return WriteFile(path, Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size())).IsOk();
    }

    void Register()
    {
        RegisterCoreTypes();
        pipeline::RegisterAssetReflection();
        pipeline::RegisterTextureAsset();
        pipeline::RegisterSpriteAssets();
    }
}

TEST_CASE("sprites.pipeline: a sheet imports its frames into the atlas, cooks from it, and a reimport replaces only frames")
{
    Register();
    const StringView root = u8"scratch_sprite_atlas_import";
    (void)RemoveDirectoryRecursive(root);
    const String drop = PathJoin(root, u8"drop");
    const String sources = PathJoin(root, u8"sources");
    const String db = PathJoin(root, u8"db");
    const String out = PathJoin(root, u8"out");
    const String* const dirs[] = {&drop, &sources, &db, &out};
    for (const String* dir : dirs)
        REQUIRE(CreateDirectories(dir->AsView()));
    const String plist = PathJoin(drop.AsView(), u8"hero.plist");
    REQUIRE(WriteText(plist.AsView(), kSheet));
    REQUIRE(WriteText(PathJoin(drop.AsView(), u8"hero_pages.png").AsView(), u8"PNG1234"));

    {
        foundation::vfs::NativeFileSystem sourcesMount(sources.AsView(), DefaultAllocator());
        foundation::vfs::NativeFileSystem dbMount(db.AsView(), DefaultAllocator());
        content::ContentDatabase database(DefaultAllocator(), dbMount, BinarySerializerFactory(), u8".xasset");
        content::Group& group = *database.RootGroup();
        pipeline::ImportContext context{DefaultAllocator(), sourcesMount};
        context.ledgerPath = pipeline::ImportLedgerPath(PathJoin(root, u8".cache").AsView());
        pipeline::SpriteAtlasFileImporter importer(DefaultAllocator());
        CHECK(importer.Accepts(u8"plist"));

        const pipeline::ImportPlan plan = importer.DescribeImport(plist.AsView(), nullptr, nullptr);
        CHECK(plan.Find(pipeline::ImportResourceKind::Texture, u8"hero_pages_sheet") != nullptr);

        Result<content::Instance*> made = importer.Import(plist.AsView(), context, group, nullptr, nullptr, nullptr);
        REQUIRE(made.HasValue());
        content::Instance* atlasInstance = made.Value();
        CHECK(atlasInstance->Name() == StringView(u8"hero"));
        RefPtr<ISerializable> atlasObject = atlasInstance->ReadObject();
        auto* atlas = Cast<pipeline::SpriteAtlasAsset>(atlasObject.Get());
        REQUIRE(atlas != nullptr);
        CHECK(atlas->fileName == StringView(u8"hero.plist"));
        CHECK(atlas->HasOwnFrames());
        REQUIRE(atlas->frames.items.Size() == 2u);
        CHECK(atlas->frames.items[0].name.AsView() == StringView(u8"hero_idle_000.png"));
        CHECK(atlas->frames.items[1].rotated);
        CHECK(atlas->sheetWidth == 128);
        CHECK(atlas->sheetHeight == 64);

        content::Instance* sheetInstance = group.GetInstance(u8"hero_pages_sheet");
        REQUIRE(sheetInstance != nullptr);
        CHECK(atlas->texture.id == sheetInstance->Id());
        RefPtr<ISerializable> textureObject = sheetInstance->ReadObject();
        auto* texture = Cast<pipeline::TextureAsset>(textureObject.Get());
        REQUIRE(texture != nullptr);
        CHECK(texture->fileName == StringView(u8"hero_pages.png"));
        CHECK(texture->magFilter == foundation::texture::TextureFilter::Nearest);
        CHECK_FALSE(texture->generateMipmaps);

        // The cook reads the asset alone: no sources to read from.
        atlas->pixelsPerUnit = 32.0f;
        sprites::SpriteClip idle;
        idle.name = String(u8"idle");
        idle.frames.PushBack(String(u8"hero_idle_000.png"));
        idle.frames.PushBack(String(u8"hero_idle_001.png"));
        atlas->clips.PushBack(Move(idle));
        REQUIRE(atlasInstance->WriteObject(*atlas).IsOk());

        foundation::vfs::NativeFileSystem outMount(out.AsView(), DefaultAllocator());
        content::ContentDatabase cooked(DefaultAllocator(), outMount, BinarySerializerFactory(), u8".rasset");
        content::Instance* output = cooked.RootGroup()->CreateInstance(u8"hero", sprites::SpriteAtlasSource::StaticType());
        REQUIRE(output != nullptr);
        pipeline::AssetBuildContext build{DefaultAllocator()};
        build.output = output;
        pipeline::SpriteAtlasAssetBuilder builder;
        Array<String> warnings;
        builder.Warnings(*atlas, warnings);
        CHECK(warnings.IsEmpty());
        REQUIRE(builder.Build(*atlas, build).IsOk());
        RefPtr<ISerializable> productObject = output->ReadObject();
        auto* product = Cast<sprites::SpriteAtlasSource>(productObject.Get());
        REQUIRE(product != nullptr);
        CHECK(product->texture.id == sheetInstance->Id());
        CHECK(product->sheetWidth == 128);
        CHECK(product->sheetHeight == 64);
        CHECK(product->pixelsPerUnit == doctest::Approx(32.0f));
        REQUIRE(product->frames.Size() == 2u);
        CHECK(product->frames[1].rotated);
        REQUIRE(product->clips.Size() == 1u);
        CHECK(product->clips[0].name.AsView() == StringView(u8"idle"));

        // Brought in again from a changed list: the frames are replaced, the clips, scale and guids
        // stay.
        const StringView sheet(kSheet);
        const usize at = sheet.Find(StringView(u8"hero_idle_001.png"));
        REQUIRE(at != StringView::kNotFound);
        String changed(sheet.SubStr(0, at));
        changed.Append(u8"hero_idle_009.png");
        changed.Append(sheet.SubStr(at + StringView(u8"hero_idle_001.png").Size(), sheet.Size() - at - StringView(u8"hero_idle_001.png").Size()));
        REQUIRE(WriteText(plist.AsView(), changed.AsView()));
        context.onConflict = pipeline::ImportConflictChoice::Replace;
        Result<content::Instance*> again = importer.Import(plist.AsView(), context, group, nullptr, nullptr, nullptr);
        REQUIRE(again.HasValue());
        CHECK(again.Value()->Id() == atlasInstance->Id());
        RefPtr<ISerializable> keptObject = again.Value()->ReadObject();
        auto* kept = Cast<pipeline::SpriteAtlasAsset>(keptObject.Get());
        REQUIRE(kept != nullptr);
        REQUIRE(kept->clips.Size() == 1u);
        CHECK(kept->clips[0].name.AsView() == StringView(u8"idle"));
        CHECK(kept->pixelsPerUnit == doctest::Approx(32.0f));
        CHECK(kept->texture.id == sheetInstance->Id());
        REQUIRE(kept->frames.items.Size() == 2u);
        CHECK(kept->frames.items[1].name.AsView() == StringView(u8"hero_idle_009.png"));

        // A clip naming a frame the sheet no longer has, a clip of no frames, twice, and no
        // texture: each said.
        sprites::SpriteClip empty;
        empty.name = String(u8"idle");
        kept->clips.PushBack(Move(empty));
        kept->texture = foundation::resource::Ref<foundation::texture::Texture>{};
        warnings.Clear();
        builder.Warnings(*kept, warnings);
        CHECK(warnings.Size() == 4u);
        bool lacked = false;
        for (const String& warning : warnings)
            lacked = lacked || warning.AsView() == StringView(u8"sprite clip 'idle' names frame 'hero_idle_001.png', which the sheet lacks");
        CHECK(lacked);
    }
    (void)RemoveDirectoryRecursive(root);
}

TEST_CASE("sprites.pipeline: a particle system's list, or a sheet without its texture, is refused")
{
    Register();
    const StringView root = u8"scratch_sprite_atlas_refused";
    (void)RemoveDirectoryRecursive(root);
    const String drop = PathJoin(root, u8"drop");
    const String db = PathJoin(root, u8"db");
    const String src = PathJoin(root, u8"src");
    const String* const dirs[] = {&drop, &db, &src};
    for (const String* dir : dirs)
        REQUIRE(CreateDirectories(dir->AsView()));
    const String particles = PathJoin(drop.AsView(), u8"spark.plist");
    REQUIRE(WriteText(particles.AsView(), u8"<plist><dict><key>maxParticles</key><integer>50</integer></dict></plist>"));
    const String lonely = PathJoin(drop.AsView(), u8"lonely.plist");
    REQUIRE(WriteText(lonely.AsView(), kSheet));

    {
        foundation::vfs::NativeFileSystem dbMount(db.AsView(), DefaultAllocator());
        foundation::vfs::NativeFileSystem srcMount(src.AsView(), DefaultAllocator());
        content::ContentDatabase database(DefaultAllocator(), dbMount, BinarySerializerFactory(), u8".xasset");
        pipeline::ImportContext context{DefaultAllocator(), srcMount};
        pipeline::SpriteAtlasFileImporter importer(DefaultAllocator());
        CHECK(importer.Import(particles.AsView(), context, *database.RootGroup(), nullptr, nullptr, nullptr).Error() ==
              ErrorCode::NotSupported);
        CHECK(importer.Import(lonely.AsView(), context, *database.RootGroup(), nullptr, nullptr, nullptr).Error() ==
              ErrorCode::NotFound);
        CHECK(database.RootGroup()->Instances().IsEmpty());
    }
    (void)RemoveDirectoryRecursive(root);
}

namespace
{
    String AtlasText(pipeline::SpriteAtlasAsset& atlas)
    {
        foundation::xml::XmlSerializer writer(DefaultAllocator());
        atlas.Serialize(writer);
        String text;
        writer.GetOutput(text);
        return text;
    }

    bool ReadAtlas(StringView text, pipeline::SpriteAtlasAsset& out)
    {
        foundation::xml::XmlDocument doc(DefaultAllocator());
        if (doc.Parse(text) != foundation::xml::XmlResult::Ok)
            return false;
        foundation::xml::XmlSerializer reader(doc);
        out.Serialize(reader);
        return reader.IsOk();
    }
}

TEST_CASE("sprites.pipeline: the atlas writes its frames one line each and reads them back")
{
    Register();
    pipeline::SpriteAtlasAsset atlas;
    atlas.fileName = foundation::vfs::SourcePath(u8"hero.plist");
    sprites::SpriteFrame frame;
    frame.name = String(u8"hero idle 0.png");
    frame.x = 2;
    frame.y = 2;
    frame.width = 32;
    frame.height = 48;
    frame.sourceWidth = 32;
    frame.sourceHeight = 48;
    atlas.frames.items.PushBack(frame);
    atlas.sheetWidth = 128;
    const String text = AtlasText(atlas);
    CHECK(text.AsView().Contains(StringView(u8"<string>2 2 32 48 - hero idle 0.png</string>")));

    pipeline::SpriteAtlasAsset read;
    REQUIRE(ReadAtlas(text.AsView(), read));
    REQUIRE(read.frames.items.Size() == 1u);
    CHECK(read.frames.items[0].name.AsView() == StringView(u8"hero idle 0.png"));
    CHECK(read.sheetWidth == 128);
}

TEST_CASE("sprites.pipeline: an atlas saved before it held its frames cooks them in memory, and its upgrade takes them")
{
    Register();
    const StringView root = u8"scratch_sprite_atlas_unmoved";
    (void)RemoveDirectoryRecursive(root);
    const String sources = PathJoin(root, u8"sources");
    const String out = PathJoin(root, u8"out");
    REQUIRE(CreateDirectories(sources.AsView()));
    REQUIRE(CreateDirectories(out.AsView()));
    REQUIRE(WriteText(PathJoin(sources.AsView(), u8"hero.plist").AsView(), kSheet));

    // The text an atlas was saved as before it held frames: the appended keys taken out.
    pipeline::SpriteAtlasAsset saved;
    saved.fileName = foundation::vfs::SourcePath(u8"hero.plist");
    saved.pixelsPerUnit = 47.5f;
    const String current = AtlasText(saved);
    String older;
    for (StringView rest = current.AsView(); !rest.IsEmpty();)
    {
        const usize end = rest.Find(u8'\n');
        const StringView line = end == StringView::kNotFound ? rest : rest.SubStr(0, end + 1);
        rest = end == StringView::kNotFound ? StringView() : rest.SubStr(end + 1, rest.Size() - end - 1);
        if (line.Contains(StringView(u8"\"frames\"")) || line.Contains(StringView(u8"\"sheetWidth\"")) ||
            line.Contains(StringView(u8"\"sheetHeight\"")))
            continue;
        older.Append(line);
    }
    pipeline::SpriteAtlasAsset atlas;
    REQUIRE(ReadAtlas(older.AsView(), atlas));
    CHECK_FALSE(atlas.HasOwnFrames());
    CHECK(atlas.pixelsPerUnit == doctest::Approx(47.5f));

    {
        foundation::vfs::NativeFileSystem sourcesMount(sources.AsView(), DefaultAllocator());
        foundation::vfs::NativeFileSystem outMount(out.AsView(), DefaultAllocator());
        content::ContentDatabase cooked(DefaultAllocator(), outMount, BinarySerializerFactory(), u8".rasset");
        content::Instance* output = cooked.RootGroup()->CreateInstance(u8"hero", sprites::SpriteAtlasSource::StaticType());
        REQUIRE(output != nullptr);
        pipeline::AssetBuildContext build{DefaultAllocator()};
        build.sources = &sourcesMount;
        build.output = output;
        REQUIRE(pipeline::SpriteAtlasAssetBuilder().Build(atlas, build).IsOk());
        RefPtr<ISerializable> productObject = output->ReadObject();
        auto* product = Cast<sprites::SpriteAtlasSource>(productObject.Get());
        REQUIRE(product != nullptr);
        CHECK(product->frames.Size() == 2u);
        CHECK(product->sheetWidth == 128);

        // Read in memory: the asset is as it was.
        CHECK(atlas.frames.items.IsEmpty());
        CHECK_FALSE(atlas.HasOwnFrames());

        // Its upgrade, which the editor runs on opening the project: the frames and the sheet's
        // size from the file, everything else kept.
        CHECK(atlas.UpgradeName() == StringView(u8"sprite-atlas-frames"));
        REQUIRE(atlas.NeedsUpgrade());
        REQUIRE(atlas.Upgrade(DefaultAllocator(), sourcesMount).IsOk());
        CHECK_FALSE(atlas.NeedsUpgrade());
        CHECK(atlas.frames.items.Size() == 2u);
        CHECK(atlas.sheetWidth == 128);
        CHECK(atlas.sheetHeight == 64);
        CHECK(atlas.pixelsPerUnit == doctest::Approx(47.5f));

        // One whose file is gone fails, and stays as it was.
        pipeline::SpriteAtlasAsset lost;
        lost.fileName = foundation::vfs::SourcePath(u8"gone.plist");
        CHECK(lost.Upgrade(DefaultAllocator(), sourcesMount).Code() == ErrorCode::NotFound);
        CHECK(lost.NeedsUpgrade());
    }
    (void)RemoveDirectoryRecursive(root);
}
