// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// sprites.pipeline - the sprite atlas asset, its builder, and the importer of a sprite sheet's
// property list.
//
// A sprite atlas asset holds the sheet itself: the texture its frames lie on, the frames, the scale
// they draw at and the clips that play them, in our own format. An importer fills the frames from a
// foreign sheet (the asset's fileName names it); a reimport replaces them and keeps the rest. The
// cook reads the asset alone, except for an atlas saved before atlases held their frames, whose
// frames it reads from that file in memory.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module sprites.pipeline;

import foundation.core;
import foundation.vfs;
import foundation.resource;
import foundation.content;
import foundation.json;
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
    /// An XML property list read into JSON values: a dict an object (its keys in the document's
    /// order), an array an array, a string a string, an integer or a real a number, true and false
    /// a bool. A date reads as its text and data as its base64 text, which no reader here needs
    /// decoded. False for text that is not XML or not a property list. The binary property list is
    /// not read: the files this serves (sprite sheets) are XML. The document is parsed with
    /// `allocator`.
    [[nodiscard]] bool ReadPropertyList(IAllocator& allocator, StringView text, foundation::json::JsonValue& outRoot);

    /// A sprite sheet as a property list describes it: the texture file it names, the sheet's size,
    /// and its frames ordered by name, in the frame layouts 0 to 3 sprite sheet tools write. A
    /// foreign format, read only by the importer; an atlas asset stores the frames as its own.
    struct PropertyListSpriteSheet
    {
        String textureFileName; // as the list names it, relative to the list's folder; empty when none
        i32 width = 0;          // nought when the list does not say
        i32 height = 0;
        Array<foundation::sprites::SpriteFrame> frames;

        /// Whether `text` is a sprite sheet's property list: a dictionary with a frames dictionary,
        /// which a particle system's list does not have.
        [[nodiscard]] static bool IsSpriteSheet(IAllocator& allocator, StringView text);

        /// Reads a sheet's property list, in any of the four frame layouts (format nought to
        /// three). Fails with InvalidArgument for text that is not a sprite sheet, a frame without
        /// its rectangle, or a frame whose name is empty or holds a line break (an asset stores a
        /// frame a line), and NotSupported for a layout it does not know.
        [[nodiscard]] static Result<PropertyListSpriteSheet> Read(IAllocator& allocator, StringView text);
    };


    class SpriteAtlasAsset final : public pipeline::Asset
    {
        RTTI_OBJECT(SpriteAtlasAsset, pipeline::Asset)
    public:
        foundation::resource::Ref<foundation::texture::Texture> texture; // the sheet's texture asset
        f32 pixelsPerUnit = 100.0f; // how many of the sheet's pixels make one world unit
        Array<foundation::sprites::SpriteClip> clips;
        foundation::sprites::SpriteFrameList frames; // every frame, in order; not shown on the property page
        i32 sheetWidth = 0; // the sheet's size in pixels; nought when not known, the texture's then
        i32 sheetHeight = 0;

        /// False for an atlas saved before atlases held their frames: it names a file and has none.
        [[nodiscard]] bool HasOwnFrames() const noexcept { return !frames.items.IsEmpty() || fileName.View().IsEmpty(); }

        /// Takes a sheet's frames and size, keeping everything else.
        void TakeSheet(PropertyListSpriteSheet&& sheet);

        /// An atlas saved before atlases held their frames takes them, and the sheet's size, from
        /// the file it names; nothing else changes.
        [[nodiscard]] StringView UpgradeName() const override { return u8"sprite-atlas-frames"; }
        [[nodiscard]] bool NeedsUpgrade() const override { return !HasOwnFrames(); }
        [[nodiscard]] Status Upgrade(IAllocator& allocator, foundation::vfs::IFileSystem& sources) override;

        void Serialize(ISerializer& ar) override;
    };

    /// Cooks an atlas from the asset alone: its frames, texture, scale and clips. It reads no file,
    /// so a sheet made in the editor cooks as an imported one does. The one exception is an atlas
    /// saved before atlases held their frames, whose frames are read from the file it names, in
    /// memory: a cook never writes a source.
    class SpriteAtlasAssetBuilder final : public pipeline::DefaultAssetBuilder
    {
    public:
        [[nodiscard]] bool ScanReadsOnlyTheAsset() const override { return true; }
        [[nodiscard]] const TypeInfo* AssetType() const override { return &SpriteAtlasAsset::StaticType(); }
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &foundation::sprites::SpriteAtlasSource::StaticType();
        }

        /// No texture, two clips of one name, a clip with no frames, or a clip naming a frame the
        /// sheet lacks: each cooks, and each is almost always a slip.
        void Warnings(const pipeline::Asset& asset, Array<String>& out) const override;
        /// The texture is a runtime reference, ordering the cook; the sheet's list is the asset's
        /// own file, read and hashed as such.
        void ScanDependencies(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx,
                              pipeline::AssetDependencies& out) override;
        [[nodiscard]] Status Build(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx) override;

        /// The sheet the file an atlas names holds, read through the build's sources.
        [[nodiscard]] static Result<PropertyListSpriteSheet> ReadSheet(const SpriteAtlasAsset& atlas,
                                                                      pipeline::AssetBuildContext& ctx);
    };

    /// Imports a sprite sheet's property list as a sprite atlas holding its frames, and the texture
    /// the list names (its own stem's .png when it names none) as a sprite texture beside it, named
    /// for the texture with "_sheet" after. A re-import replaces the frames and keeps the atlas's
    /// clips and scale, and both guids. A property list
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
