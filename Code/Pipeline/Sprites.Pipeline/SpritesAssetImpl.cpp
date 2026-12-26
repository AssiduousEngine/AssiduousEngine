// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - the atlas asset's serialization and reflection, its builder and the sheet
// importer.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module sprites.pipeline;

import foundation.core;
import foundation.vfs;
import foundation.resource;
import foundation.content;
import foundation.sprites;
import foundation.sprites.resource;
import foundation.texture.resource;
import pipeline.core;
import pipeline.importer;
import texture.pipeline;

using namespace foundation::core;
namespace content = foundation::content;
namespace sprites = foundation::sprites;

namespace pipeline
{
    REFLECT_MEMBERS(SpriteAtlasAsset, "rtti::pipeline::sprites")
    {
        builder.Attribute("displayName", String(u8"Sprite Atlas"))
            .Attribute("category", String(u8"Rendering"))
            .Property<&SpriteAtlasAsset::texture>("texture")
            .PropAttribute("displayName", String(u8"Texture"))
            .Property<&SpriteAtlasAsset::pixelsPerUnit>("pixelsPerUnit")
            .PropAttribute("displayName", String(u8"Pixels per Unit"))
            .Property<&SpriteAtlasAsset::clips>("clips")
            .PropAttribute("displayName", String(u8"Clips"));
    }

    void SpriteAtlasAsset::Serialize(ISerializer& ar)
    {
        pipeline::Asset::Serialize(ar); // fileName: the sheet's property list
        foundation::core::Serialize(ar, "texture", texture);
        foundation::core::Serialize(ar, "pixelsPerUnit", pixelsPerUnit);
        foundation::core::Serialize(ar, "clips", clips);
    }

    void RegisterSpriteAssets()
    {
        static const bool once = []()
        {
            sprites::RegisterSpriteResources();
            GlobalTypeRegistry().Register(SpriteAtlasAsset::StaticType(), TypeDomain(u8"Pipeline"));
            RegisterSerializable<SpriteAtlasAsset>();
            return true;
        }();
        (void)once;
    }

    // === The builder ===

    void SpriteAtlasAssetBuilder::Warnings(const pipeline::Asset& asset, Array<String>& out) const
    {
        const SpriteAtlasAsset& atlas = static_cast<const SpriteAtlasAsset&>(asset);
        if (atlas.texture.id.IsNil())
            out.PushBack(String(u8"sprite atlas has no texture"));
        HashSet<String> names;
        for (const sprites::SpriteClip& clip : atlas.clips)
        {
            if (!names.Insert(clip.name))
                out.PushBack(Format(u8"sprite atlas has two clips named '{}'", clip.name));
            if (clip.frames.IsEmpty())
                out.PushBack(Format(u8"sprite clip '{}' has no frames", clip.name));
        }
    }

    void SpriteAtlasAssetBuilder::ScanDependencies(const pipeline::Asset& asset, pipeline::AssetBuildContext&,
                                                   pipeline::AssetDependencies& out)
    {
        const SpriteAtlasAsset& atlas = static_cast<const SpriteAtlasAsset&>(asset);
        if (!atlas.texture.id.IsNil())
            out.references.PushBack(atlas.texture.id);
    }

    Status SpriteAtlasAssetBuilder::Build(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx)
    {
        const SpriteAtlasAsset& atlas = static_cast<const SpriteAtlasAsset&>(asset);
        if (ctx.output == nullptr)
            return Status{ErrorCode::InvalidArgument};
        sprites::SpriteAtlasSource cooked;
        cooked.texture.SetId(atlas.texture.id);
        cooked.pixelsPerUnit = atlas.pixelsPerUnit > 0.0f ? atlas.pixelsPerUnit : 100.0f;
        cooked.clips = atlas.clips;
        if (!atlas.fileName.View().IsEmpty())
        {
            String text;
            const Status read = ReadSourceText(ctx, atlas.fileName.View(), text);
            if (!read.IsOk())
                return read;
            Result<sprites::CocosSpriteSheet> sheet = sprites::CocosSpriteSheet::Read(*ctx.allocator, text.AsView());
            if (!sheet.HasValue())
                return Status{sheet.Error()};
            cooked.sheetWidth = sheet.Value().width;
            cooked.sheetHeight = sheet.Value().height;
            cooked.frames = Move(sheet.Value().frames);
        }
        return ctx.output->WriteObject(cooked);
    }

    // === The importer ===

    namespace
    {
        [[nodiscard]] bool ReadText(StringView path, String& outText)
        {
            Result<Array<byte>> bytes = ReadFile(path);
            if (!bytes.HasValue() || bytes.Value().IsEmpty())
                return false;
            outText = String(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));
            return true;
        }

        // The texture a list names, beside the list; its own stem's .png when it names none.
        [[nodiscard]] String TexturePath(StringView sourcePath, StringView named)
        {
            const StringView folder = PathParent(sourcePath);
            const String file = !named.IsEmpty() ? String(named) : Format(u8"{}.png", FileStemOf(FileNameOf(sourcePath)));
            return folder.IsEmpty() ? file : PathJoin(folder, file.AsView());
        }

        [[nodiscard]] String SheetName(StringView texturePath)
        {
            return Format(u8"{}_sheet", FileStemOf(FileNameOf(texturePath)));
        }
    }

    pipeline::ImportPlan SpriteAtlasFileImporter::DescribeImport(StringView sourcePath, const pipeline::ImportOptions*, Object*)
    {
        pipeline::ImportPlan plan = pipeline::SingleAssetPlan(sourcePath);
        String named;
        String text;
        if (ReadText(sourcePath, text))
        {
            Result<sprites::CocosSpriteSheet> sheet = sprites::CocosSpriteSheet::Read(*m_allocator, text.AsView());
            if (sheet.HasValue())
                named = sheet.Value().textureFileName;
        }
        pipeline::ImportPlanEntry texture;
        texture.kind = pipeline::ImportResourceKind::Texture;
        texture.sourceName = SheetName(TexturePath(sourcePath, named.AsView()).AsView());
        texture.targetName = texture.sourceName;
        plan.entries.PushBack(Move(texture));
        return plan;
    }

    Result<content::Instance*> SpriteAtlasFileImporter::Import(StringView sourcePath, const pipeline::ImportContext& context,
                                                               content::Group& group, const pipeline::ImportOptions* options,
                                                               Object*, Array<pipeline::DeferredImportWrite>*)
    {
        String text;
        if (!ReadText(sourcePath, text))
            return Err(ErrorCode::NotFound);
        Result<sprites::CocosSpriteSheet> sheet = sprites::CocosSpriteSheet::Read(*context.allocator, text.AsView());
        if (!sheet.HasValue())
            return Err(sprites::CocosSpriteSheet::IsSpriteSheet(*context.allocator, text.AsView()) ? sheet.Error()
                                                                                                    : ErrorCode::NotSupported);
        const String texturePath = TexturePath(sourcePath, sheet.Value().textureFileName.AsView());
        if (!FileExists(texturePath.AsView()))
            return Err(ErrorCode::NotFound);

        // The texture first, so the atlas names it.
        String sheetName = SheetName(texturePath.AsView());
        if (options != nullptr)
            sheetName = String(options->SelectionName(pipeline::ImportResourceKind::Texture, sheetName.AsView()));
        pipeline::ImportOptions textureNaming;
        pipeline::ImportPlanEntry naming;
        naming.kind = pipeline::ImportResourceKind::Asset;
        naming.sourceName = String(FileStemOf(FileNameOf(texturePath.AsView())));
        naming.targetName = sheetName;
        textureNaming.selection.entries.PushBack(Move(naming));
        String textureFile;
        Result<content::Instance*> textureClaim = pipeline::ClaimSingleAsset(context, group, &textureNaming, texturePath.AsView(),
                                                                             TextureAsset::StaticType(), textureFile);
        if (!textureClaim.HasValue())
            return Err(textureClaim.Error());
        content::Instance* textureInstance = textureClaim.Value();
        RefPtr<ISerializable> textureObject = textureInstance->ReadObject();
        TextureAsset fresh;
        TextureAsset* existingTexture = Cast<TextureAsset>(textureObject.Get());
        TextureAsset& texture = existingTexture != nullptr ? *existingTexture : fresh;
        const bool freshTexture = texture.fileName.View().IsEmpty();
        texture.fileName = foundation::vfs::SourcePath(textureFile.AsView());
        if (freshTexture)
            texture.SetupForSprite();
        const Status textureWritten = textureInstance->WriteObject(texture);
        if (!textureWritten.IsOk())
            return Err(textureWritten.Code());

        String atlasFile;
        Result<content::Instance*> atlasClaim =
            pipeline::ClaimSingleAsset(context, group, options, sourcePath, SpriteAtlasAsset::StaticType(), atlasFile);
        if (!atlasClaim.HasValue())
            return Err(atlasClaim.Error());
        content::Instance* atlasInstance = atlasClaim.Value();

        // A re-import keeps what was authored on the atlas: its clips and its scale.
        RefPtr<ISerializable> atlasObject = atlasInstance->ReadObject();
        SpriteAtlasAsset freshAtlas;
        SpriteAtlasAsset* existingAtlas = Cast<SpriteAtlasAsset>(atlasObject.Get());
        SpriteAtlasAsset& atlas = existingAtlas != nullptr ? *existingAtlas : freshAtlas;
        atlas.fileName = foundation::vfs::SourcePath(atlasFile.AsView());
        atlas.texture.SetId(textureInstance->Id());
        const Status written = atlasInstance->WriteObject(atlas);
        if (!written.IsOk())
            return Err(written.Code());
        return atlasInstance;
    }
}
