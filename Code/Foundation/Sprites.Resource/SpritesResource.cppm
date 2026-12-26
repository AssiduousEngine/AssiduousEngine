// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites.resource - the cooked sprite atlas and the runtime atlas it loads as.
//
// A SpriteAtlasSource is what the pipeline cooks from a sheet: its texture by reference, its size
// and scale, its frames and its clips. The factory makes a SpriteAtlas of it, binding the texture
// through the manager, so the atlas draws whatever the texture's current product is and a reload
// of the texture reaches it; the texture loads on its own and is null until it has.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module foundation.sprites.resource;

import foundation.core;
import foundation.resource;
import foundation.content;
import foundation.sprites;
import foundation.texture.resource;

using namespace foundation::core;

export namespace foundation::sprites
{
    /// The cooked atlas: the sheet's texture by reference, its size and scale, its frames and its
    /// clips.
    class SpriteAtlasSource final : public ISerializable
    {
        RTTI_OBJECT(SpriteAtlasSource, ISerializable)
    public:
        foundation::resource::Ref<foundation::texture::Texture> texture;
        i32 sheetWidth = 0; // nought when unknown, which the atlas then takes from its texture
        i32 sheetHeight = 0;
        f32 pixelsPerUnit = 100.0f;
        Array<SpriteFrame> frames;
        Array<SpriteClip> clips;

        void Serialize(ISerializer& ar) override;
    };

    /// A sheet's texture with its named frames and clips, as a sprite draws and an animator plays
    /// them.
    class SpriteAtlas final : public Object
    {
        RTTI_OBJECT(SpriteAtlas, Object)
    public:
        /// Takes the source's frames and clips, and its texture reference unbound.
        void Adopt(SpriteAtlasSource& source);

        /// Null until the sheet's texture has loaded.
        [[nodiscard]] foundation::texture::Texture* Texture() const noexcept { return m_texture.Get(); }
        [[nodiscard]] const Guid& TextureId() const noexcept { return m_texture.id; }
        [[nodiscard]] foundation::resource::Ref<foundation::texture::Texture>& TextureRef() noexcept { return m_texture; }

        [[nodiscard]] f32 PixelsPerUnit() const noexcept { return m_pixelsPerUnit; }

        /// As cooked, else the texture's, else nought while it loads.
        [[nodiscard]] i32 SheetWidth() const noexcept;
        [[nodiscard]] i32 SheetHeight() const noexcept;

        [[nodiscard]] const Array<SpriteFrame>& Frames() const noexcept { return m_frames; }
        [[nodiscard]] const Array<SpriteClip>& Clips() const noexcept { return m_clips; }

        /// Null for a name the sheet does not have; the first of a repeated name.
        [[nodiscard]] const SpriteFrame* FindFrame(StringView name) const;
        [[nodiscard]] const SpriteClip* FindClip(StringView name) const;

    private:
        foundation::resource::Ref<foundation::texture::Texture> m_texture;
        i32 m_sheetWidth = 0;
        i32 m_sheetHeight = 0;
        f32 m_pixelsPerUnit = 100.0f;
        Array<SpriteFrame> m_frames;
        Array<SpriteClip> m_clips;
        HashMap<String, usize> m_frameIndex;
        HashMap<String, usize> m_clipIndex;
    };

    /// Builds a cooked atlas, binding its sheet's texture through the manager. Synchronous only:
    /// the bind records the atlas to texture edge, which belongs to the manager's thread.
    class SpriteAtlasFactory final : public foundation::resource::IResourceFactory
    {
    public:
        explicit SpriteAtlasFactory(IAllocator& allocator) : m_allocator(&allocator) {}

        [[nodiscard]] const TypeInfo* ProductType() const override { return &SpriteAtlas::StaticType(); }
        [[nodiscard]] const TypeInfo* CookedType() const override { return &SpriteAtlasSource::StaticType(); }
        [[nodiscard]] RefPtr<Object> Create(foundation::resource::ResourceManager& manager,
                                            foundation::content::Instance& instance) override
        {
            RefPtr<ISerializable> object = instance.ReadObject();
            SpriteAtlasSource* source = Cast<SpriteAtlasSource>(object.Get());
            if (source == nullptr)
            {
                return RefPtr<Object>{};
            }
            RefPtr<SpriteAtlas> atlas = MakeRef<SpriteAtlas>(*m_allocator);
            atlas->Adopt(*source);
            atlas->TextureRef().Bind(manager);
            return atlas;
        }

    private:
        IAllocator* m_allocator;
    };

    /// The atlas's types (the sheet's frame and clip types with them). Idempotent.
    void RegisterSpriteResources();

    RTTI_DEFINE_OBJECT(SpriteAtlasSource, "rtti::sprites")
    RTTI_DEFINE_OBJECT(SpriteAtlas, "rtti::sprites")
}

export namespace foundation::sprites
{
    inline constexpr foundation::resource::ResourceFactoryDesc kSpriteResourceFactories[] = {
        foundation::resource::FactoryWithAllocator<SpriteAtlas, SpriteAtlasSource, SpriteAtlasFactory>(),
    };
    inline constexpr foundation::resource::ResourceModule kSpriteResourceModule{
        u8"sprites", &RegisterSpriteResources, kSpriteResourceFactories,
        sizeof(kSpriteResourceFactories) / sizeof(kSpriteResourceFactories[0])};
}
