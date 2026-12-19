// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Fonts - foundation.fonts:scaled_views partition.
//
// Size views over a base font or atlas: everything screen-space (metrics, advances, kerning,
// glyph-quad geometry) scales by requestedPx / bakedPx while the atlas texels and UVs stay
// untouched. This lets one MSDF bake serve every UI size: the distance field resamples
// cleanly at any scale (the DF fragment shader anti-aliases in screen space), so a font
// service answers GetFont(family, 12) from a single 48px bake by handing out a scaled view
// instead of the raw 48px tables, which would draw glyphs at 48px geometry.
//
// Views borrow the base objects (the service owns the base entries and guarantees they
// outlive the views); a CachedFont may own the view wrappers themselves.

module;
#include "Core/Prelude.h"

export module foundation.fonts:scaled_views;

import foundation.core;
import :types;
import :interfaces;
import :text_util;

using namespace foundation::core;

export namespace foundation::fonts
{
    class ScaledFontView final : public IFont
    {
    public:
        ScaledFontView(const IFont& base, f32 pixelHeight)
            : m_base(&base), m_pixelHeight(pixelHeight),
              m_scale(base.PixelHeight() > 0.0f ? pixelHeight / base.PixelHeight() : 1.0f)
        {
        }

        [[nodiscard]] StringView FamilyName() const override { return m_base->FamilyName(); }
        [[nodiscard]] Span<const u8> SourceData() const override { return m_base->SourceData(); }
        [[nodiscard]] f32 PixelHeight() const override { return m_pixelHeight; }
        [[nodiscard]] f32 Scale() const { return m_scale; }

        [[nodiscard]] FontMetrics Metrics() const override
        {
            const FontMetrics base = m_base->Metrics();
            return FontMetrics(base.ascent * m_scale, base.descent * m_scale,
                               base.lineGap * m_scale, m_pixelHeight, base.scale * m_scale);
        }

        [[nodiscard]] GlyphInfo GetGlyphInfo(i32 codepoint) const override
        {
            GlyphInfo info = m_base->GetGlyphInfo(codepoint);
            info.advanceWidth *= m_scale;
            info.leftSideBearing *= m_scale;
            info.boundingBox.x *= m_scale;
            info.boundingBox.y *= m_scale;
            info.boundingBox.width *= m_scale;
            info.boundingBox.height *= m_scale;
            return info;
        }

        [[nodiscard]] f32 GetKerning(i32 first, i32 second) const override
        {
            return m_base->GetKerning(first, second) * m_scale;
        }

        [[nodiscard]] bool HasGlyph(i32 codepoint) const override
        {
            return m_base->HasGlyph(codepoint);
        }

        [[nodiscard]] f32 MeasureString(StringView text) const override
        {
            return m_base->MeasureString(text) * m_scale;
        }

        [[nodiscard]] f32 MeasureString(StringView text,
                                        Array<GlyphPosition>& outPositions) const override
        {
            // Positions come out in the view's space: advance and kerning walk with scaled infos.
            outPositions.Clear();
            f32 x = 0.0f;
            i32 previousCodepoint = 0;
            i32 index = 0;
            usize i = 0;
            while (i < text.Size())
            {
                const i32 codepoint = static_cast<i32>(DecodeCodepoint(text, i));
                const GlyphInfo info = GetGlyphInfo(codepoint);
                if (previousCodepoint != 0)
                {
                    x += GetKerning(previousCodepoint, codepoint);
                }
                outPositions.PushBack(
                    GlyphPosition(index, info.glyphIndex, x, 0, info.advanceWidth, info));
                x += info.advanceWidth;
                previousCodepoint = codepoint;
                ++index;
            }
            return x;
        }

    private:
        const IFont* m_base; // borrowed
        f32 m_pixelHeight;
        f32 m_scale;
    };

    class ScaledFontAtlasView final : public IFontAtlas
    {
    public:
        ScaledFontAtlasView(const IFontAtlas& base, f32 scale) : m_base(&base), m_scale(scale) {}

        // Texel-space facts pass through untouched (the texture is the base atlas).
        [[nodiscard]] u32 Width() const override { return m_base->Width(); }
        [[nodiscard]] u32 Height() const override { return m_base->Height(); }
        [[nodiscard]] Span<const u8> PixelData() const override { return m_base->PixelData(); }
        [[nodiscard]] Float2 WhitePixelUV() const override { return m_base->WhitePixelUV(); }
        [[nodiscard]] AtlasMode Mode() const override { return m_base->Mode(); }
        [[nodiscard]] f32 DistanceFieldRange() const override
        {
            return m_base->DistanceFieldRange();
        }
        [[nodiscard]] i32 GlyphFor(i32 codepoint) const override { return m_base->GlyphFor(codepoint); }
        [[nodiscard]] bool Contains(i32 codepoint) const override
        {
            return m_base->Contains(codepoint);
        }

        // Screen-space fields of the region scale; texel rect stays (it indexes the atlas).
        [[nodiscard]] bool TryGetRegion(i32 codepoint, AtlasRegion& region) const override
        {
            if (!m_base->TryGetRegion(codepoint, region))
            {
                return false;
            }
            region.offsetX *= m_scale;
            region.offsetY *= m_scale;
            region.advanceX *= m_scale;
            return true;
        }

        // The base's own quad and advance at its origin, scaled: what the base does to place a
        // glyph (a coverage bake's oversampling, a field's padding) is applied once, by the base.
        [[nodiscard]] bool GetGlyphQuad(i32 codepoint, f32& cursorX, f32 cursorY,
                                        GlyphQuad& quad) const override
        {
            f32 baseCursor = 0.0f;
            GlyphQuad baseQuad;
            const bool drawn = m_base->GetGlyphQuad(codepoint, baseCursor, 0.0f, baseQuad);
            quad = drawn ? Scaled(baseQuad, cursorX, cursorY) : GlyphQuad();
            cursorX += baseCursor * m_scale;
            return drawn;
        }

        [[nodiscard]] bool GetGlyphQuadAt(i32 codepoint, f32 x, f32 y,
                                          GlyphQuad& quad) const override
        {
            GlyphQuad baseQuad;
            if (!m_base->GetGlyphQuadAt(codepoint, 0.0f, 0.0f, baseQuad))
            {
                quad = GlyphQuad();
                return false;
            }
            quad = Scaled(baseQuad, x, y);
            return true;
        }

    private:
        // A quad the base placed at its origin, at this view's scale and placed at (x, y). The UVs
        // are the base's: the texture is the base atlas.
        [[nodiscard]] GlyphQuad Scaled(const GlyphQuad& baseQuad, f32 x, f32 y) const
        {
            return GlyphQuad(x + baseQuad.x0 * m_scale, y + baseQuad.y0 * m_scale,
                             x + baseQuad.x1 * m_scale, y + baseQuad.y1 * m_scale, baseQuad.u0,
                             baseQuad.v0, baseQuad.u1, baseQuad.v1);
        }

        const IFontAtlas* m_base; // borrowed
        f32 m_scale;
    };
}
