// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - the sprite atlas asset, its builder and the cocos2d sheet importer.
//
// A sprite atlas asset's file is the cocos2d property list naming the sheet's frames, which the
// cook reads; what is authored on the asset is the texture the frames lie on, the scale they draw
// at and the clips that play them. So a reimported list changes the frames and keeps the clips.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module sprites.pipeline;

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

export namespace pipeline
{
    class SpriteAtlasAsset final : public pipeline::Asset
    {
        RTTI_OBJECT(SpriteAtlasAsset, pipeline::Asset)
    public:
        foundation::resource::Ref<foundation::texture::Texture> texture; // the sheet's texture asset
        f32 pixelsPerUnit = 100.0f; // how many of the sheet's pixels make one world unit
        Array<foundation::sprites::SpriteClip> clips;

        void Serialize(ISerializer& ar) override;
    };

    /// Cooks an atlas: the frames read from its sheet's property list, with the texture, the scale
    /// and the clips the asset carries.
    class SpriteAtlasAssetBuilder final : public pipeline::DefaultAssetBuilder
    {
    public:
        [[nodiscard]] bool ScanReadsOnlyTheAsset() const override { return true; }
        [[nodiscard]] const TypeInfo* AssetType() const override { return &SpriteAtlasAsset::StaticType(); }
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &foundation::sprites::SpriteAtlasSource::StaticType();
        }

        /// No texture, two clips of one name, or a clip with no frames: each cooks, and each is
        /// almost always a slip.
        void Warnings(const pipeline::Asset& asset, Array<String>& out) const override;
        /// The texture is a runtime reference, ordering the cook; the sheet's list is the asset's
        /// own file, read and hashed as such.
        void ScanDependencies(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx,
                              pipeline::AssetDependencies& out) override;
        [[nodiscard]] Status Build(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx) override;
    };

    /// Imports a cocos2d sprite sheet: its property list as a sprite atlas, and the texture the list
    /// names (its own stem's .png when it names none) as a sprite texture beside it, named for the
    /// texture with "_sheet" after. A re-import keeps the atlas's clips and scale. A property list
    /// that is not a sprite sheet (a particle system's) is refused with NotSupported, a sheet whose
    /// texture is missing with NotFound.
    class SpriteAtlasFileImporter final : public pipeline::IFileImporter
    {
    public:
        /// `allocator` parses the property list while describing an import, which has no context.
        explicit SpriteAtlasFileImporter(IAllocator& allocator) noexcept : m_allocator(&allocator) {}

        [[nodiscard]] StringView Label() const override { return u8"Sprite Atlas"; }
        [[nodiscard]] bool Accepts(StringView extension) const override { return extension == u8"plist"; }
        [[nodiscard]] StringView AssetTypeName(StringView) const override { return u8"SpriteAtlasAsset"; }

        /// The atlas, and its texture under the name it takes.
        [[nodiscard]] pipeline::ImportPlan DescribeImport(StringView sourcePath, const pipeline::ImportOptions*,
                                                          Object*) override;
        [[nodiscard]] pipeline::ImportPlan StoredSelection(content::Group& group, StringView sourcePath) override
        {
            return pipeline::SingleAssetStoredSelection(group, sourcePath, u8"SpriteAtlasAsset");
        }
        [[nodiscard]] Result<content::Instance*> Import(StringView sourcePath, const pipeline::ImportContext& context,
                                                        content::Group& group, const pipeline::ImportOptions* options,
                                                        Object*, Array<pipeline::DeferredImportWrite>*) override;

    private:
        IAllocator* m_allocator;
    };

    void RegisterSpriteAssets();
}
