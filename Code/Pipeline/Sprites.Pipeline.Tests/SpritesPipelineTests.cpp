// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - a cocos2d sheet brought in with its texture, cooked, and brought in again; a
// particle system's list and a sheet without its texture refused.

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

TEST_CASE("sprites.pipeline: a sheet imports with its texture, cooks its frames and keeps its clips on reimport")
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

        content::Instance* sheetInstance = group.GetInstance(u8"hero_pages_sheet");
        REQUIRE(sheetInstance != nullptr);
        CHECK(atlas->texture.id == sheetInstance->Id());
        RefPtr<ISerializable> textureObject = sheetInstance->ReadObject();
        auto* texture = Cast<pipeline::TextureAsset>(textureObject.Get());
        REQUIRE(texture != nullptr);
        CHECK(texture->fileName == StringView(u8"hero_pages.png"));
        CHECK(texture->magFilter == foundation::texture::TextureFilter::Nearest);
        CHECK_FALSE(texture->generateMipmaps);

        // The cook reads the frames from the copied list.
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
        build.sources = &sourcesMount;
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

        // Brought in again over itself: the frames come from the file, the clips and scale stay.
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

        // A clip of no frames, twice: both said.
        sprites::SpriteClip empty;
        empty.name = String(u8"idle");
        kept->clips.PushBack(Move(empty));
        kept->texture = foundation::resource::Ref<foundation::texture::Texture>{};
        warnings.Clear();
        builder.Warnings(*kept, warnings);
        CHECK(warnings.Size() == 3u);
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
