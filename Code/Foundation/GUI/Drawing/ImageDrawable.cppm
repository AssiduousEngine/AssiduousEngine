// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// GUI - :image_drawable partition
//
// ImageDrawable: draws an image, or a region of one (a sprite), stretched to fill the destination
// rect, with a tint. SpriteClipDrawable plays a sprite atlas's clip.
// Derived from eepp's Texture/TextureRegion drawing (a batched textured quad); maps to VG's
// DrawImage. The image is owned elsewhere (a theme, an atlas) and held by a non-owning pointer.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module foundation.gui:image_drawable;

import foundation.core;
import foundation.image;
import :rect;
import :draw_context;
import :drawable;
import :resource_provider; // SpriteImage, SpriteClipImage

using namespace foundation::core;
namespace core = foundation::core;
namespace image = foundation::image;

export namespace foundation::gui
{
    /// Draws `sprite` into `dest`, the whole frame stretched to it (a trimmed frame's region placed
    /// in it as it was cut), multiplied by `tint`.
    inline void DrawSprite(DrawContext& ctx, const SpriteImage& sprite, const Rect& dest, Color tint)
    {
        if (sprite.Sheet == nullptr)
            return;
        const Rectangle region = sprite.Region.width > 0.0f && sprite.Region.height > 0.0f
                                     ? sprite.Region
                                     : Rectangle{0.0f, 0.0f, static_cast<f32>(sprite.Sheet->Width()),
                                                 static_cast<f32>(sprite.Sheet->Height())};
        const Float2 frame = sprite.Size();
        if (frame.x <= 0.0f || frame.y <= 0.0f)
            return;
        const f32 sx = dest.width / frame.x, sy = dest.height / frame.y;
        const bool trimmed = sprite.FrameSize.x > 0.0f && sprite.FrameSize.y > 0.0f;
        const Rectangle at = trimmed ? Rectangle{dest.x + sprite.FrameOffset.x * sx, dest.y + sprite.FrameOffset.y * sy,
                                                 region.width * sx, region.height * sy}
                                     : dest.ToRectangle();
        ctx.VG().DrawImage(sprite.Sheet, at, region, tint);
    }

    class ImageDrawable : public Drawable
    {
        RTTI_OBJECT(ImageDrawable, Drawable)
    public:
        const image::ImageData* Image = nullptr;
        Color Tint = Color::White;
        /// The part of Image to draw, and the frame it sits in (a sprite); empty: all of Image.
        Rectangle Region{};
        Float2 FrameSize{};
        Float2 FrameOffset{};

        ImageDrawable() = default;
        explicit ImageDrawable(const image::ImageData* image, Color tint = Color::White) noexcept
            : Image(image), Tint(tint)
        {
        }
        explicit ImageDrawable(const SpriteImage& sprite) noexcept
            : Image(sprite.Sheet), Region(sprite.Region), FrameSize(sprite.FrameSize), FrameOffset(sprite.FrameOffset)
        {
        }

        void Draw(DrawContext& ctx, const Rect& dest) override { DrawSprite(ctx, Sprite(), dest, Tint); }
        void DrawTinted(DrawContext& ctx, const Rect& dest, Color tint) override
        {
            DrawSprite(ctx, Sprite(), dest, Color{Tint.r * tint.r, Tint.g * tint.g, Tint.b * tint.b, Tint.a * tint.a});
        }
        [[nodiscard]] Optional<Float2> IntrinsicSize() const override
        {
            if (Image == nullptr)
                return {};
            return Sprite().Size();
        }

    private:
        [[nodiscard]] SpriteImage Sprite() const noexcept { return SpriteImage{Image, Region, FrameSize, FrameOffset}; }
    };

    RTTI_DEFINE_OBJECT(ImageDrawable, "rtti::gui")

    /// A sprite atlas's clip, played on the GUI's clock: its frames in turn, each held its time,
    /// round and round or once, ending on the last. Advance moves it on; the widget that shows it
    /// calls that each frame while IsAnimated.
    class SpriteClipDrawable : public Drawable
    {
        RTTI_OBJECT(SpriteClipDrawable, Drawable)
    public:
        explicit SpriteClipDrawable(SpriteClipImage clip) noexcept : m_clip(core::Move(clip)) {}

        void Draw(DrawContext& ctx, const Rect& dest) override { DrawTinted(ctx, dest, Color::White); }
        void DrawTinted(DrawContext& ctx, const Rect& dest, Color tint) override
        {
            if (!m_clip.Frames.IsEmpty())
                DrawSprite(ctx, m_clip.Frames[m_frame], dest, tint);
        }
        /// The first frame's size: a clip whose frames differ in size keeps one box.
        [[nodiscard]] Optional<Float2> IntrinsicSize() const override
        {
            if (m_clip.Frames.IsEmpty())
                return {};
            return m_clip.Frames[0].Size();
        }
        [[nodiscard]] bool IsAnimated() const override { return m_clip.Frames.Size() > 1 && !m_finished; }
        bool Advance(core::Duration elapsed) override
        {
            if (!IsAnimated())
                return false;
            const f32 hold = Max(m_clip.SecondsPerFrame, 0.001f);
            m_time += static_cast<f32>(elapsed.AsSecondsF());
            const usize count = m_clip.Frames.Size();
            usize frame = static_cast<usize>(m_time / hold);
            if (frame >= count)
            {
                if (m_clip.Loop)
                {
                    const f32 length = hold * static_cast<f32>(count);
                    m_time -= length * Floor(m_time / length);
                    frame = Min(static_cast<usize>(m_time / hold), count - 1);
                }
                else
                {
                    frame = count - 1;
                    m_finished = true;
                }
            }
            const bool changed = frame != m_frame;
            m_frame = frame;
            return changed;
        }
        [[nodiscard]] usize CurrentFrame() const noexcept { return m_frame; }

    private:
        SpriteClipImage m_clip;
        f32 m_time = 0.0f;
        usize m_frame = 0;
        bool m_finished = false;
    };

    RTTI_DEFINE_OBJECT(SpriteClipDrawable, "rtti::gui")
}
