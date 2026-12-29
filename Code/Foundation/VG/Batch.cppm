// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::VG - :batch partition.
//
// The batched output an external renderer consumes: VGCommand (a run of indices
// sharing state), VGBatch (vertices, indices, commands and textures), and the
// ClipPathManager (stencil-based clip stack that emits into a batch).

module;
#include "Core/Prelude.h"

export module foundation.vg:batch;

import foundation.core;
import foundation.image;
import :enums;
import :vertex;
import :path;
import :tessellation;

using namespace foundation::core;

export namespace foundation::vg
{
    namespace image = foundation::image;

    /// A single draw command: a run of geometry sharing render state.
    struct VGCommand
    {
        i32 startIndex = 0;    ///< Starting index in the index buffer.
        i32 indexCount = 0;    ///< Number of indices to draw.
        i32 textureIndex = -1; ///< Index into the texture list (-1 for none).
        Rectangle clipRect;    ///< Clip rectangle in screen coordinates.
        VGClipMode clipMode = VGClipMode::None;
        /// Stencil-clipped and confined to clipRect (a rectangle clip inside a path clip); empty
        /// clipRect hides the draw. Scissor-mode commands are always confined to clipRect.
        bool scissored = false;
        VGBlendMode blendMode = VGBlendMode::Normal;
        i32 stencilRef = 0; ///< Stencil reference value (for stencil clipping).
        VGDrawMode drawMode = VGDrawMode::Default; ///< Straight sampling or MSDF decode.
        VGFillPhase fillPhase = VGFillPhase::Direct; ///< Stencil-then-cover phase (see enum).
        FillRule fillRule = FillRule::NonZero; ///< Winding rule for StencilWrite/Cover phases.
        VGGradientSpread gradientSpread =
            VGGradientSpread::Pad; ///< LUT sampler address mode for this draw.
        /// The layer whose offscreen target this command draws into (VGBatch::layers), -1 for the
        /// target itself.
        i32 layer = -1;
        /// A Layer-mode composite: the layer whose target the quad samples.
        i32 compositeLayer = -1;
        /// A Layer-mode composite that samples the layer's blurred copy (VGLayer::backdropBlur): a
        /// backdrop blur's shape (VGContext::DrawBackdropBlur).
        bool backdrop = false;
        /// A Layer-mode composite that samples the layer's drop shadow (VGLayer::shadow), drawn at
        /// the shadow's offset under the layer's own.
        bool shadow = false;
    };

    /// A colour filter on a layer: each colour channel becomes a weighted sum of the three plus an
    /// offset, `rows[c] = {r, g, b, offset}`, on the colour before premultiplication. Every colour
    /// function of CSS's `filter` is one (Filter Effects 1 defines them as feColorMatrix and
    /// feComponentTransfer); opacity() is not, being the layer's opacity. A chain is one matrix,
    /// the product of its steps: the value a step pushes past 0 or 1 is clamped only at the end,
    /// where a browser clamps after each step.
    struct VGColorMatrix
    {
        f32 rows[3][4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}};

        [[nodiscard]] bool operator==(const VGColorMatrix& o) const noexcept
        {
            for (i32 r = 0; r < 3; ++r)
                for (i32 c = 0; c < 4; ++c)
                    if (rows[r][c] != o.rows[r][c])
                        return false;
            return true;
        }

        [[nodiscard]] bool IsIdentity() const noexcept { return *this == VGColorMatrix{}; }

        /// `color` through the matrix, clamped, as vg_color.ps does to an unpremultiplied pixel.
        [[nodiscard]] Color Apply(Color color) const noexcept
        {
            const auto row = [&](i32 r)
            {
                const f32 v = rows[r][0] * color.r + rows[r][1] * color.g + rows[r][2] * color.b + rows[r][3];
                return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
            };
            return Color{row(0), row(1), row(2), color.a};
        }

        /// This step, then `next`: next's matrix times this one.
        [[nodiscard]] VGColorMatrix Then(const VGColorMatrix& next) const noexcept
        {
            VGColorMatrix out;
            for (i32 r = 0; r < 3; ++r)
            {
                for (i32 c = 0; c < 3; ++c)
                    out.rows[r][c] = next.rows[r][0] * rows[0][c] + next.rows[r][1] * rows[1][c] +
                                     next.rows[r][2] * rows[2][c];
                out.rows[r][3] = next.rows[r][0] * rows[0][3] + next.rows[r][1] * rows[1][3] +
                                 next.rows[r][2] * rows[2][3] + next.rows[r][3];
            }
            return out;
        }

        /// The colour at the channel weights below, one of three rows, as the filters build them.
        [[nodiscard]] static VGColorMatrix FromRows(const f32 (&m)[3][3], f32 offset = 0.0f) noexcept
        {
            VGColorMatrix out;
            for (i32 r = 0; r < 3; ++r)
            {
                for (i32 c = 0; c < 3; ++c)
                    out.rows[r][c] = m[r][c];
                out.rows[r][3] = offset;
            }
            return out;
        }

        /// The same slope and offset on every channel (feComponentTransfer's linear function).
        [[nodiscard]] static VGColorMatrix Linear(f32 slope, f32 offset) noexcept
        {
            const f32 m[3][3] = {{slope, 0.0f, 0.0f}, {0.0f, slope, 0.0f}, {0.0f, 0.0f, slope}};
            return FromRows(m, offset);
        }

        /// saturate(): 0 grey, 1 unchanged, above 1 more vivid.
        [[nodiscard]] static VGColorMatrix Saturate(f32 s) noexcept
        {
            const f32 m[3][3] = {{0.213f + 0.787f * s, 0.715f - 0.715f * s, 0.072f - 0.072f * s},
                                 {0.213f - 0.213f * s, 0.715f + 0.285f * s, 0.072f - 0.072f * s},
                                 {0.213f - 0.213f * s, 0.715f - 0.715f * s, 0.072f + 0.928f * s}};
            return FromRows(m);
        }

        /// grayscale(): 0 unchanged, 1 grey.
        [[nodiscard]] static VGColorMatrix Grayscale(f32 amount) noexcept
        {
            const f32 a = 1.0f - Clamp(amount, 0.0f, 1.0f);
            const f32 m[3][3] = {{0.2126f + 0.7874f * a, 0.7152f - 0.7152f * a, 0.0722f - 0.0722f * a},
                                 {0.2126f - 0.2126f * a, 0.7152f + 0.2848f * a, 0.0722f - 0.0722f * a},
                                 {0.2126f - 0.2126f * a, 0.7152f - 0.7152f * a, 0.0722f + 0.9278f * a}};
            return FromRows(m);
        }

        /// sepia(): 0 unchanged, 1 sepia.
        [[nodiscard]] static VGColorMatrix Sepia(f32 amount) noexcept
        {
            const f32 a = 1.0f - Clamp(amount, 0.0f, 1.0f);
            const f32 m[3][3] = {{0.393f + 0.607f * a, 0.769f - 0.769f * a, 0.189f - 0.189f * a},
                                 {0.349f - 0.349f * a, 0.686f + 0.314f * a, 0.168f - 0.168f * a},
                                 {0.272f - 0.272f * a, 0.534f - 0.534f * a, 0.131f + 0.869f * a}};
            return FromRows(m);
        }

        /// hue-rotate(), in degrees.
        [[nodiscard]] static VGColorMatrix HueRotate(f32 degrees) noexcept
        {
            const f32 radians = degrees * (kPi / 180.0f);
            const f32 c = Cos(radians);
            const f32 s = Sin(radians);
            const f32 m[3][3] = {
                {0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f, 0.072f - c * 0.072f + s * 0.928f},
                {0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f, 0.072f - c * 0.072f - s * 0.283f},
                {0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f, 0.072f + c * 0.928f + s * 0.072f}};
            return FromRows(m);
        }

        /// invert(): 0 unchanged, 1 inverted.
        [[nodiscard]] static VGColorMatrix Invert(f32 amount) noexcept
        {
            const f32 a = Clamp(amount, 0.0f, 1.0f);
            return Linear(1.0f - 2.0f * a, a);
        }

        /// brightness(): a factor on the colour.
        [[nodiscard]] static VGColorMatrix Brightness(f32 amount) noexcept { return Linear(Max(0.0f, amount), 0.0f); }

        /// contrast(): 0 mid grey, 1 unchanged.
        [[nodiscard]] static VGColorMatrix Contrast(f32 amount) noexcept
        {
            const f32 c = Max(0.0f, amount);
            return Linear(c, 0.5f - 0.5f * c);
        }
    };

    /// A layer's drop shadow (CSS's `drop-shadow()`): a copy of what the layer drew, blurred by a
    /// Gaussian of `blur` (a sigma, device pixels), every pixel `color` at the layer's alpha, and
    /// drawn `offset` away (device pixels) under the layer. None when the colour is transparent.
    struct VGDropShadow
    {
        Float2 offset{};
        f32 blur = 0.0f;
        Color color{0.0f, 0.0f, 0.0f, 0.0f};

        [[nodiscard]] bool IsNone() const noexcept { return color.a <= 0.0f; }
        [[nodiscard]] bool operator==(const VGDropShadow& o) const noexcept
        {
            return offset == o.offset && blur == o.blur && color == o.color;
        }
    };

    /// One offscreen layer (VGContext::PushLayer): drawn into a target of its own and composited
    /// into its parent once, so a group fades as one.
    struct VGLayer
    {
        i32 parent = -1;     ///< The enclosing layer, -1 for the target itself.
        Rectangle bounds{};  ///< Its content's device bounds, on whole pixels (empty: nothing drawn).
        f32 opacity = 1.0f;  ///< Applied once, at the composite.
        VGBlendMode blendMode = VGBlendMode::Normal; ///< How the composite blends into the parent.
        f32 blur = 0.0f; ///< A Gaussian blur's sigma in device pixels, 0 for none (bounds carry 3 sigma).
        /// A blurred copy to draw for backdrop composites, its sigma (the layer itself stays sharp).
        f32 backdropBlur = 0.0f;
        /// The colour filter, applied to the drawn (and blurred) layer before its composite.
        VGColorMatrix color{};
        /// Drawn under the layer from its filtered target; the bounds carry the shadow's blur.
        VGDropShadow shadow{};
    };

    namespace detail
    {
        /// Process-wide batch revisions (VGImpl.cpp: one counter per process, as the path ids).
        u64 NextBatchRevision() noexcept;
    }

    /// Batched vector-graphics geometry and draw commands. The output of
    /// VGContext that an external renderer consumes. Fields are public for the
    /// tessellation and clip code that writes into them.
    class VGBatch
    {
    public:
        Array<VGVertex> vertices;  ///< Vertex data for all geometry.
        Array<u32> indices;        ///< Index data for all geometry.
        Array<VGCommand> commands; ///< Draw commands (batched by state).
        /// Analytic boxes' vertices, six to a box, for Box-mode commands (no indices).
        Array<VGBoxVertex> boxVertices;
        /// Offscreen layers, in the order they were pushed (a child after its parent).
        Array<VGLayer> layers;
        // Textures referenced by commands (by textureIndex). Not owned by the
        // batch; VGContext manages lifetime. By convention index 0 is a 1x1
        // white texture for solid-color draws.
        Array<const image::ImageData*> textures;
        // Sources whose renderer-side GPU cache entries must be dropped before this
        // batch's textures are considered: the invalidation half of the renderer's
        // identity-keyed texture cache (e.g. evicted gradient LUTs). Identity keys
        // only: the renderer compares pointers, never dereferences them.
        Array<const image::ImageData*> evictedTextures;
        // Distance-field parameters for DistanceField-mode commands: the MSDF spread (texels) and
        // the atlas dimensions the DF fragment shader needs for its screen-space AA.
        f32 distanceFieldPixelRange = 4.0f;
        f32 distanceFieldAtlasWidth = 512.0f;
        f32 distanceFieldAtlasHeight = 512.0f;

        /// Which content this is: unique among every batch, and new at each Clear. With the same
        /// revision and the same counts a batch holds the same geometry, so a renderer that
        /// uploaded it need not upload it again (a window whose GUI did not change draws its last
        /// batch again). Appending changes the counts; a writer that edits geometry in place
        /// after it was drawn calls MarkChanged.
        [[nodiscard]] u64 Revision() const noexcept { return m_revision; }

        /// Says the geometry is no longer what was uploaded: an edit that leaves the counts alone.
        void MarkChanged() noexcept { m_revision = detail::NextBatchRevision(); }

        /// Vertex data as a span for GPU upload.
        [[nodiscard]] Span<VGVertex> GetVertexData()
        {
            return Span<VGVertex>(vertices.Data(), vertices.Size());
        }
        /// Index data as a span for GPU upload.
        [[nodiscard]] Span<u32> GetIndexData() { return Span<u32>(indices.Data(), indices.Size()); }

        [[nodiscard]] usize CommandCount() const { return commands.Size(); }
        [[nodiscard]] VGCommand GetCommand(usize index) const { return commands[index]; }

        /// The texture for a command (null if the command has no valid texture).
        [[nodiscard]] const image::ImageData* GetTextureForCommand(usize index) const
        {
            const VGCommand cmd = commands[index];
            if (cmd.textureIndex >= 0 && static_cast<usize>(cmd.textureIndex) < textures.Size())
                return textures[static_cast<usize>(cmd.textureIndex)];
            return nullptr;
        }

        [[nodiscard]] usize VertexCount() const { return vertices.Size(); }
        [[nodiscard]] usize IndexCount() const { return indices.Size(); }

        /// Clear all data for reuse. Also clears the texture list; the caller
        /// re-adds required textures (e.g. the white fallback at index 0).
        void Clear()
        {
            MarkChanged();
            vertices.Clear();
            indices.Clear();
            commands.Clear();
            boxVertices.Clear();
            layers.Clear();
            textures.Clear();
            evictedTextures.Clear();
        }

        /// Reserve capacity for expected geometry.
        void Reserve(usize vertexCount, usize indexCount, usize commandCount)
        {
            if (vertexCount > vertices.Capacity())
                vertices.Reserve(vertexCount);
            if (indexCount > indices.Capacity())
                indices.Reserve(indexCount);
            if (commandCount > commands.Capacity())
                commands.Reserve(commandCount);
        }

        [[nodiscard]] bool IsEmpty() const
        {
            return commands.IsEmpty() || ((vertices.IsEmpty() || indices.IsEmpty()) && boxVertices.IsEmpty());
        }

    private:
        u64 m_revision = detail::NextBatchRevision();
    };

    /// Manages a stencil-based clip path stack, emitting stencil-write geometry.
    class ClipPathManager
    {
    public:
        /// Current stencil reference value.
        [[nodiscard]] i32 CurrentStencilRef() const { return m_currentStencilRef; }

        /// Push a clip path: emits stencil-write geometry into the batch and
        /// increments the stencil reference value.
        void PushClipPath(const Path& path, FillRule fillRule, VGBatch& batch,
                          f32 tolerance = 0.25f)
        {
            m_stencilRefStack.PushBack(m_currentStencilRef);
            ++m_currentStencilRef;

            // Tessellate the clip path; the renderer draws this to write the stencil buffer.
            const i32 startIndex = static_cast<i32>(batch.indices.Size());
            FillTessellator::Tessellate(path, fillRule, Color::White, false, batch.vertices,
                                        batch.indices, tolerance);
            const i32 indexCount = static_cast<i32>(batch.indices.Size()) - startIndex;

            if (indexCount > 0)
            {
                VGCommand cmd;
                cmd.startIndex = startIndex;
                cmd.indexCount = indexCount;
                cmd.clipMode = VGClipMode::Stencil;
                cmd.stencilRef = m_currentStencilRef;
                batch.commands.PushBack(cmd);
            }
        }

        /// Pop the current clip path, decrementing the stencil reference.
        void PopClip()
        {
            if (!m_stencilRefStack.IsEmpty())
            {
                m_currentStencilRef = m_stencilRefStack.Back();
                m_stencilRefStack.PopBack();
            }
            else
            {
                m_currentStencilRef = 0;
            }
        }

        /// Reset the clip path stack.
        void Clear()
        {
            m_stencilRefStack.Clear();
            m_currentStencilRef = 0;
        }

        /// Current clip stack depth.
        [[nodiscard]] usize Depth() const { return m_stencilRefStack.Size(); }

    private:
        Array<i32> m_stencilRefStack;
        i32 m_currentStencilRef = 0;
    };
}
