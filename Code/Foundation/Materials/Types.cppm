// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Materials - the `:types` partition.
///
/// Value-type vocabulary for the data-driven material model: property kinds (the
/// declared shape a material exposes to shaders), pipeline-state presets (blend /
/// depth / cull, orthogonal to shader variant flags), and the predefined vertex
/// layouts. A material is data: a list of MaterialPropertyDefs, a PipelineConfig
/// and a shader name. The MaterialSystem infers the GPU bind-group layout from the
/// declared properties, so a new material or shader needs no renderer changes.

module;
#include "Core/Prelude.h"

export module foundation.materials:types;

import foundation.core;

using namespace foundation::core;

export namespace foundation::materials
{

    // The kind of a declared material property. Scalars/vectors/matrices pack into a
    // uniform buffer; textures and samplers become bind-group entries.
    enum class MaterialPropertyType : u8
    {
        Float,
        Float2,
        Float3,
        Float4,
        Int,
        Int2,
        Int3,
        Int4,
        Matrix4x4,
        Texture2D,
        TextureCube,
        Sampler,
        // A colour as authored: sRGB, as a picker and a hex code show it (rgba, 16 bytes). The
        // GPU receives it decoded to linear (alpha as is), so a shader reads a linear float4.
        Color,
        // A colour that may be brighter than white: an sRGB colour in rgb and a linear intensity
        // in a (16 bytes). The GPU receives linear rgb times the intensity, and a = 1.
        ColorHdr,
    };

    // One declared property: its name, kind, and (for uniforms) its byte offset/size
    // in the material uniform buffer. `name` is a view into the owning Material's
    // stable name backing (see Material::AddProperty).
    struct MaterialPropertyDef
    {
        StringView name;
        MaterialPropertyType type = MaterialPropertyType::Float;
        u32 binding = 0; // ordinal in the material's binding space
        u32 offset = 0;  // byte offset in the uniform buffer (uniforms)
        u32 size = 0;    // byte size (uniforms)

        [[nodiscard]] bool IsTexture() const noexcept
        {
            return type == MaterialPropertyType::Texture2D ||
                   type == MaterialPropertyType::TextureCube;
        }
        [[nodiscard]] bool IsSampler() const noexcept
        {
            return type == MaterialPropertyType::Sampler;
        }
        [[nodiscard]] bool IsUniform() const noexcept { return !IsTexture() && !IsSampler(); }
        [[nodiscard]] bool IsColor() const noexcept
        {
            return type == MaterialPropertyType::Color || type == MaterialPropertyType::ColorHdr;
        }

        // Packed size of a uniform property kind (0 for textures/samplers).
        [[nodiscard]] static u32 SizeOf(MaterialPropertyType t) noexcept
        {
            switch (t)
            {
            case MaterialPropertyType::Float:
            case MaterialPropertyType::Int:
                return 4;
            case MaterialPropertyType::Float2:
            case MaterialPropertyType::Int2:
                return 8;
            case MaterialPropertyType::Float3:
            case MaterialPropertyType::Int3:
                return 12;
            case MaterialPropertyType::Float4:
            case MaterialPropertyType::Int4:
            case MaterialPropertyType::Color:
            case MaterialPropertyType::ColorHdr:
                return 16;
            case MaterialPropertyType::Matrix4x4:
                return 64;
            default:
                return 0; // textures / samplers carry no uniform data
            }
        }
    };

    // Blend preset, resolved to a concrete BlendState by the PSO builder.
    enum class BlendMode : u8
    {
        Opaque,
        Masked,
        AlphaBlend,
        Additive,
        Multiply,
        PremultipliedAlpha,
        // Draws no colour: it moves the picture behind it. Its shader must be a distortion surface
        // (`// surface: distortion`), which writes the offset; a material and shader that disagree
        // are refused.
        Distortion,
    };

    // Depth test/write preset.
    enum class DepthMode : u8
    {
        Disabled,
        ReadWrite,
        ReadOnly,
        WriteOnly,
    };

    // Face-culling preset (distinct from rhi::CullMode so the material layer stays
    // RHI-agnostic at the data level; mapped at PSO build time).
    enum class CullModeConfig : u8
    {
        None,
        Back,
        Front,
    };

    // Predefined vertex layouts: the byte formats meshes, sprites and the like supply.
    enum class VertexLayoutType : u8
    {
        None,            // procedural (no vertex input)
        PositionOnly,    // float3                              (skybox, shadow depth)
        PositionUVColor, // float3 + float2 + float4            (sprites, particles)
        MeshNoTangent,   // float3 + float3 + float2 (32 bytes)
        Mesh,            // + color(ubyte4) + tangent(float4) (52 bytes)
        SkinnedMesh,     // Mesh, plus a joints(uint2) + weights(float4) stream (24 bytes)
        Custom,
        // A mesh's depth-only stream: position (float3, location 0) + uv (float2, location 2), 20
        // bytes, which the shadow and depth prepass draws read instead of the full vertex. Last, so
        // the stored values of the others (a material's vertexLayout) keep their meaning.
        DepthStream,
    };

    // Where a distortion's offset comes from.
    enum class DistortionShape : u32
    {
        // The picture's own texture read as an offset map: red and green, a half centred, are the
        // direction, and alpha masks it. A normal map's red and green read the same way.
        Texture = 0,
        // Away from the centre, strongest on a ring at radius and falling to nothing width either
        // side of it: a shock wave, grown by growing the radius.
        Ring = 1,
        // Around the centre, strongest halfway out and falling to nothing at the centre and the
        // edge: a vortex. A negative strength turns it the other way.
        Swirl = 2,
    };

    // How a distorting draw moves the picture behind it: shared by every kind of draw that can
    // distort, which carries it into its instance data.
    struct Distortion
    {
        DistortionShape shape = DistortionShape::Texture;
        // How far the picture behind appears to move, in world units measured on the surface, at
        // the shape's strongest. A game animates it; negative pulls the other way.
        f32 strength = 0.1f;
        // Texture coordinates per second the offset map slides by, so a flow map flows.
        Float2 scroll = Float2{0.0f, 0.0f};
        // The ring's centre line, from the centre (0) to the edge (1) of the surface.
        f32 radius = 0.5f;
        // The ring's width either side of its centre line, in the same units.
        f32 width = 0.25f;

        // How far the offset map has slid after `seconds`, kept within one repeat so the
        // precision does not wear away as time grows.
        [[nodiscard]] Float2 SlidAt(f32 seconds) const noexcept
        {
            const f32 x = scroll.x * seconds;
            const f32 y = scroll.y * seconds;
            return Float2{x - Floor(x), y - Floor(y)};
        }
    };

    /// Reflects the render-state enums above (BlendMode/DepthMode/CullModeConfig/VertexLayoutType,
    /// and DistortionShape) so a reflected MaterialSource property of one of these types renders as a name dropdown.
    /// Idempotent; defined in TypesReflectionImpl.cpp. Call from a startup registrar.
    void RegisterMaterialsTypeReflection();

} // namespace foundation::materials
