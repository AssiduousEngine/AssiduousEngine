// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites.resource - the cooked atlas's serialization, the atlas's lookups and the
// registration.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module foundation.sprites.resource;

import foundation.core;
import foundation.resource;
import foundation.sprites;
import foundation.texture.resource;

using namespace foundation::core;

namespace foundation::sprites
{
    void SpriteAtlasSource::Serialize(ISerializer& ar)
    {
        foundation::core::Serialize(ar, "texture", texture);
        foundation::core::Serialize(ar, "sheetWidth", sheetWidth);
        foundation::core::Serialize(ar, "sheetHeight", sheetHeight);
        foundation::core::Serialize(ar, "pixelsPerUnit", pixelsPerUnit);
        foundation::core::Serialize(ar, "frames", frames);
        foundation::core::Serialize(ar, "clips", clips);
    }

    void SpriteAtlas::Adopt(SpriteAtlasSource& source)
    {
        m_texture = foundation::resource::Ref<foundation::texture::Texture>{};
        m_texture.SetId(source.texture.id);
        m_sheetWidth = source.sheetWidth;
        m_sheetHeight = source.sheetHeight;
        m_pixelsPerUnit = source.pixelsPerUnit > 0.0f ? source.pixelsPerUnit : 100.0f;
        m_frames = Move(source.frames);
        m_clips = Move(source.clips);
        m_frameIndex.Clear();
        m_clipIndex.Clear();
        for (usize i = 0; i < m_frames.Size(); ++i)
            if (m_frameIndex.Find(m_frames[i].name) == nullptr)
                m_frameIndex.InsertOrAssign(m_frames[i].name, i);
        for (usize i = 0; i < m_clips.Size(); ++i)
            if (m_clipIndex.Find(m_clips[i].name) == nullptr)
                m_clipIndex.InsertOrAssign(m_clips[i].name, i);
    }

    i32 SpriteAtlas::SheetWidth() const noexcept
    {
        if (m_sheetWidth > 0)
            return m_sheetWidth;
        const foundation::texture::Texture* texture = m_texture.Get();
        return texture != nullptr ? static_cast<i32>(texture->Width()) : 0;
    }

    i32 SpriteAtlas::SheetHeight() const noexcept
    {
        if (m_sheetHeight > 0)
            return m_sheetHeight;
        const foundation::texture::Texture* texture = m_texture.Get();
        return texture != nullptr ? static_cast<i32>(texture->Height()) : 0;
    }

    const SpriteFrame* SpriteAtlas::FindFrame(StringView name) const
    {
        const usize* index = m_frameIndex.Find(String(name));
        return index != nullptr ? &m_frames[*index] : nullptr;
    }

    const SpriteClip* SpriteAtlas::FindClip(StringView name) const
    {
        const usize* index = m_clipIndex.Find(String(name));
        return index != nullptr ? &m_clips[*index] : nullptr;
    }

    void RegisterSpriteResources()
    {
        static const bool once = []()
        {
            RegisterSpriteTypes();
            GlobalTypeRegistry().Register(SpriteAtlas::StaticType());
            GlobalTypeRegistry().Register(SpriteAtlasSource::StaticType());
            RegisterSerializable<SpriteAtlasSource>();
            return true;
        }();
        (void)once;
    }
}
