// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// msdfgen wrapper: the C++ TU that includes msdfgen headers.
// Builds msdfgen::Shape from stb_truetype glyph vertices, or from outline vertices, and generates
// MSDF bitmaps.

#include "msdfgen_impl.h"

#include <msdfgen.h>

#include <stb_truetype.h>

namespace foundation::fonts::df
{

    // One outline vertex onto `shape`: a Move starts a contour, the rest extend the current one
    // from `cursor`. Native (Y-up) font-unit coordinates. Do not negate Y: that reverses every
    // contour's winding, which msdfgen reads as inside and outside swapped, filling the whole
    // cell. The Y-up to top-down atlas mapping is done entirely in the projection (see the baker).
    static void AddVertex(const OutlineVertex& v, msdfgen::Shape& shape, msdfgen::Contour*& contour,
                          msdfgen::Point2& cursor)
    {
        const msdfgen::Point2 p(v.x, v.y);
        switch (v.kind)
        {
        case OutlineVertex::Kind::Move:
            contour = &shape.addContour();
            break;
        case OutlineVertex::Kind::Line:
            if (contour)
                contour->addEdge(msdfgen::EdgeHolder(cursor, p));
            break;
        case OutlineVertex::Kind::Quadratic:
            if (contour)
                contour->addEdge(msdfgen::EdgeHolder(cursor, msdfgen::Point2(v.cx, v.cy), p));
            break;
        case OutlineVertex::Kind::Cubic:
            if (contour)
                contour->addEdge(msdfgen::EdgeHolder(cursor, msdfgen::Point2(v.cx, v.cy),
                                                     msdfgen::Point2(v.cx1, v.cy1), p));
            break;
        }
        cursor = p;
    }

    // An msdfgen::Shape from outline vertices, in raw font units (Y up).
    static bool BuildShape(const OutlineVertex* outline, i32 count, msdfgen::Shape& shape)
    {
        msdfgen::Contour* contour = nullptr;
        msdfgen::Point2 cursor(0, 0);
        for (i32 i = 0; i < count; ++i)
            AddVertex(outline[i], shape, contour, cursor);
        return shape.contours.size() > 0;
    }

    // An msdfgen::Shape from the glyph's stb_truetype vertices.
    static bool BuildShapeFromStb(const stbtt_fontinfo* info, i32 glyphIndex, msdfgen::Shape& shape)
    {
        stbtt_vertex* vertices = nullptr;
        const int numVerts = stbtt_GetGlyphShape(info, glyphIndex, &vertices);
        if (numVerts <= 0 || !vertices)
            return false;

        msdfgen::Contour* contour = nullptr;
        msdfgen::Point2 cursor(0, 0);
        for (int i = 0; i < numVerts; ++i)
        {
            const stbtt_vertex& v = vertices[i];
            OutlineVertex o;
            o.kind = (v.type == STBTT_vmove)    ? OutlineVertex::Kind::Move
                     : (v.type == STBTT_vline)  ? OutlineVertex::Kind::Line
                     : (v.type == STBTT_vcurve) ? OutlineVertex::Kind::Quadratic
                                                : OutlineVertex::Kind::Cubic;
            o.x = v.x;
            o.y = v.y;
            o.cx = v.cx;
            o.cy = v.cy;
            o.cx1 = v.cx1;
            o.cy1 = v.cy1;
            AddVertex(o, shape, contour, cursor);
        }

        stbtt_FreeShape(info, vertices);
        return shape.contours.size() > 0;
    }

    // The field of `shape` into rgbaOut (see GenerateGlyphMTSDF).
    static bool Generate(msdfgen::Shape& shape, i32 width, i32 height, f64 pxRange, f64 scaleX,
                         f64 scaleY, f64 translateX, f64 translateY, u8* rgbaOut)
    {
        shape.inverseYAxis = false; // native Y-up shape, native winding.
        shape.normalize();
        msdfgen::edgeColoringByDistance(shape, 3.0);

        msdfgen::Bitmap<float, 4> msdf(width, height);

        // SDFTransformation: Projection maps shape coords (font units) to pixel coords.
        // DistanceMapping (Range) converts shape-unit distances to [0,1].
        // Range must be in font units: pxRange pixels = pxRange/scale font units.
        const double shapeRange = pxRange / scaleX;
        msdfgen::SDFTransformation transform(
            msdfgen::Projection(msdfgen::Vector2(scaleX, scaleY),
                                msdfgen::Vector2(translateX, translateY)),
            msdfgen::Range(shapeRange));
        // msdfgen's own order for a shape it has not resolved: its overlap handling covers
        // separate contours only, so a contour that crosses itself (a font's r or n can) leaves
        // specks of the wrong sign. The field is generated with no error correction, a scanline
        // pass then sets each pixel's sign from the outline's nonzero fill, as the coverage bake
        // fills it, and error correction runs last, over the corrected field.
        msdfgen::MSDFGeneratorConfig generate;
        generate.errorCorrection.mode = msdfgen::ErrorCorrectionConfig::DISABLED;
        msdfgen::generateMTSDF(msdf, shape, transform, generate);
        msdfgen::distanceSignCorrection(msdf, shape, transform, msdfgen::FILL_NONZERO);
        msdfgen::MSDFGeneratorConfig correct;
        correct.errorCorrection.distanceCheckMode =
            msdfgen::ErrorCorrectionConfig::DO_NOT_CHECK_DISTANCE;
        msdfgen::msdfErrorCorrection(msdf, shape, transform, correct);

        // Convert float RGBA to RGBA8 (A = the true distance). msdfgen's bitmap is Y-up (row 0 = bottom); flip
        // vertically to the top-down atlas convention (row 0 = glyph top) the coverage atlas and
        // draw path expect. This also lands descenders (low font Y, so low msdfgen row) near the
        // cell's bottom after the flip, instead of clipping them.
        for (i32 y = 0; y < height; ++y)
        {
            for (i32 x = 0; x < width; ++x)
            {
                const float* pixel = msdf(x, height - 1 - y);
                const i32 idx = (y * width + x) * 4;
                auto clampByte = [](float v) -> u8
                { return static_cast<u8>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v)); };
                rgbaOut[idx + 0] = clampByte(pixel[0] * 255.0f);
                rgbaOut[idx + 1] = clampByte(pixel[1] * 255.0f);
                rgbaOut[idx + 2] = clampByte(pixel[2] * 255.0f);
                rgbaOut[idx + 3] = clampByte(pixel[3] * 255.0f);
            }
        }

        return true;
    }


    bool GenerateGlyphMTSDF(const u8* fontData, i32 fontDataSize, i32 glyphIndex, i32 width,
                            i32 height, f64 pxRange, f64 scaleX, f64 scaleY, f64 translateX,
                            f64 translateY, u8* rgbaOut)
    {
        (void)fontDataSize;

        stbtt_fontinfo info;
        if (!stbtt_InitFont(&info, fontData, stbtt_GetFontOffsetForIndex(fontData, 0)))
            return false;

        if (glyphIndex <= 0 || glyphIndex >= info.numGlyphs)
            return false;

        msdfgen::Shape shape;
        if (!BuildShapeFromStb(&info, glyphIndex, shape))
            return false;

        return Generate(shape, width, height, pxRange, scaleX, scaleY, translateX, translateY,
                        rgbaOut);
    }

    bool GenerateOutlineMTSDF(const OutlineVertex* outline, i32 count, i32 width, i32 height,
                              f64 pxRange, f64 scaleX, f64 scaleY, f64 translateX,
                              f64 translateY, u8* rgbaOut)
    {
        msdfgen::Shape shape;
        if ((outline == nullptr) || !BuildShape(outline, count, shape))
            return false;

        return Generate(shape, width, height, pxRange, scaleX, scaleY, translateX, translateY,
                        rgbaOut);
    }

} // namespace foundation::fonts::df
