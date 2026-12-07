// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics - the triangles of shapes, in no backend's terms.
//
// What a body collides with, as triangles: a primitive tessellated, a cooked shape's geometry, a
// heightfield's grid without its holes. The navigation bake reads level geometry this way, and
// the outline of a cooked shape is its geometry's triangles. Nothing here builds a backend's shape,
// so it reads the same whichever backend runs the worlds.

module;
#include "Core/Prelude.h"
#include <cmath>

module foundation.physics;

import foundation.core;

using namespace foundation::core;

namespace foundation::physics
{
    namespace
    {
        constexpr f32 kPi = 3.14159265358979f;
        constexpr u32 kRoundSlices = 16; // around a sphere or a capsule
        constexpr u32 kRoundStacks = 8;  // pole to pole (a capsule's two halves share them)

        // A triangle pushed facing away from `inside` (a point inside a convex shape).
        void PushOutward(Array<Float3>& out, Float3 a, Float3 b, Float3 c, Float3 inside)
        {
            const Float3 normal = Cross(b - a, c - a);
            if (Dot(normal, normal) <= 1.0e-20f)
            {
                return; // no area (a pole's sliver)
            }
            const Float3 centre = (a + b + c) * (1.0f / 3.0f);
            if (Dot(normal, centre - inside) < 0.0f)
            {
                Swap(b, c);
            }
            out.PushBack(a);
            out.PushBack(b);
            out.PushBack(c);
        }

        void BoxTriangles(Float3 half, Array<Float3>& out)
        {
            Float3 corner[8];
            for (u32 i = 0; i < 8; ++i)
            {
                corner[i] = Float3{(i & 1u) != 0 ? half.x : -half.x, (i & 2u) != 0 ? half.y : -half.y,
                                   (i & 4u) != 0 ? half.z : -half.z};
            }
            // Each face as a quad of corner indices, split in two.
            constexpr u32 faces[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
            const Float3 centre{0.0f, 0.0f, 0.0f};
            for (const auto& face : faces)
            {
                PushOutward(out, corner[face[0]], corner[face[1]], corner[face[2]], centre);
                PushOutward(out, corner[face[0]], corner[face[2]], corner[face[3]], centre);
            }
        }

        // A sphere (halfHeight 0) or a capsule along y: rings from the bottom pole to the top.
        void RoundTriangles(f32 radius, f32 halfHeight, Array<Float3>& out)
        {
            struct Ring
            {
                f32 y;
                f32 radius;
            };
            Array<Ring> rings;
            for (u32 i = 0; i <= kRoundStacks; ++i)
            {
                const f32 phi = -0.5f * kPi + kPi * static_cast<f32>(i) / static_cast<f32>(kRoundStacks);
                const f32 y = radius * std::sin(phi);
                const f32 r = radius * std::cos(phi);
                if (halfHeight > 0.0f && i == kRoundStacks / 2)
                {
                    // The capsule's cylinder: the equator twice, a half-height below and above.
                    rings.PushBack(Ring{y - halfHeight, r});
                    rings.PushBack(Ring{y + halfHeight, r});
                    continue;
                }
                rings.PushBack(Ring{phi < 0.0f ? y - halfHeight : y + halfHeight, r});
            }
            const auto at = [](const Ring& ring, u32 slice)
            {
                const f32 theta = 2.0f * kPi * static_cast<f32>(slice % kRoundSlices) / static_cast<f32>(kRoundSlices);
                return Float3{ring.radius * std::cos(theta), ring.y, ring.radius * std::sin(theta)};
            };
            for (usize i = 0; i + 1 < rings.Size(); ++i)
            {
                for (u32 j = 0; j < kRoundSlices; ++j)
                {
                    const Float3 a = at(rings[i], j);
                    const Float3 b = at(rings[i], j + 1);
                    const Float3 c = at(rings[i + 1], j + 1);
                    const Float3 d = at(rings[i + 1], j);
                    // Outward from the axis point level with the quad (a capsule is convex about it).
                    const f32 level = Clamp((a.y + c.y) * 0.5f, -halfHeight, halfHeight);
                    const Float3 axis{0.0f, level, 0.0f};
                    PushOutward(out, a, b, c, axis);
                    PushOutward(out, a, c, d, axis);
                }
            }
        }

        // A plane as a square `halfExtent` across, about its point nearest the shape origin.
        bool PlaneTriangles(const ShapeDesc& desc, Array<Float3>& out)
        {
            const f32 length = Length(desc.planeNormal);
            if (!(length > 0.0f) || !(desc.planeHalfExtent > 0.0f))
            {
                return false;
            }
            const Float3 normal = desc.planeNormal * (1.0f / length);
            const Float3 origin = normal * -desc.planeDistance;
            const Float3 helper = Abs(normal.y) < 0.9f ? Float3{0.0f, 1.0f, 0.0f} : Float3{1.0f, 0.0f, 0.0f};
            const Float3 u = Normalized(Cross(helper, normal)) * desc.planeHalfExtent;
            const Float3 v = Cross(normal, u);
            const Float3 a = origin - u - v;
            const Float3 b = origin + u - v;
            const Float3 c = origin + u + v;
            const Float3 d = origin - u + v;
            const Float3 below = origin - normal; // the solid side
            PushOutward(out, a, b, c, below);
            PushOutward(out, a, c, d, below);
            return true;
        }

        // A heightfield's cells, two triangles each, facing up; a triangle touching a sample with no
        // surface is left out (a hole).
        bool HeightfieldTriangles(const ShapeDesc& desc, Array<Float3>& out)
        {
            const u32 n = desc.heightSampleCount;
            if (n < 2 || desc.heightSamples.Size() < static_cast<usize>(n) * n)
            {
                return false;
            }
            const f32 sx = desc.heightWorldSize.x / static_cast<f32>(n - 1);
            const f32 sz = desc.heightWorldSize.y / static_cast<f32>(n - 1);
            const auto sample = [&](u32 x, u32 z, Float3& at) -> bool
            {
                const f32 h = desc.heightSamples[static_cast<usize>(z) * n + x];
                at = Float3{-desc.heightWorldSize.x * 0.5f + sx * static_cast<f32>(x), h,
                            -desc.heightWorldSize.y * 0.5f + sz * static_cast<f32>(z)};
                return h != kShapeDescNoCollisionHeight;
            };
            for (u32 z = 0; z + 1 < n; ++z)
            {
                for (u32 x = 0; x + 1 < n; ++x)
                {
                    Float3 a, b, c, d;
                    const bool ha = sample(x, z, a);
                    const bool hb = sample(x, z + 1, b);
                    const bool hc = sample(x + 1, z + 1, c);
                    const bool hd = sample(x + 1, z, d);
                    if (ha && hb && hc)
                    {
                        out.PushBack(a);
                        out.PushBack(b);
                        out.PushBack(c);
                    }
                    if (ha && hc && hd)
                    {
                        out.PushBack(a);
                        out.PushBack(c);
                        out.PushBack(d);
                    }
                }
            }
            return true;
        }

        // One shape's triangles in its own space, before its scale and placement; false when it
        // builds nothing (a box with a side of no length, a cooked shape with no geometry).
        bool LocalTriangles(const ShapeDesc& desc, Array<Float3>& out)
        {
            switch (desc.kind)
            {
            case ShapeKind::Box:
                if (!(Min(desc.halfExtents.x, Min(desc.halfExtents.y, desc.halfExtents.z)) > 0.0f))
                    return false;
                BoxTriangles(desc.halfExtents, out);
                return true;
            case ShapeKind::Sphere:
                if (!(desc.radius > 0.0f))
                    return false;
                RoundTriangles(desc.radius, 0.0f, out);
                return true;
            case ShapeKind::Capsule:
                if (!(desc.radius > 0.0f) || desc.halfHeight < 0.0f)
                    return false;
                RoundTriangles(desc.radius, desc.halfHeight, out);
                return true;
            case ShapeKind::Cooked:
            {
                const ShapeGeometryView& geometry = desc.geometry;
                if (geometry.indices.Size() < 3)
                    return false;
                for (usize i = 0; i + 2 < geometry.indices.Size(); i += 3)
                {
                    for (usize v = 0; v < 3; ++v)
                    {
                        const u32 index = geometry.indices[i + v];
                        if (index >= geometry.points.Size())
                            return false;
                        out.PushBack(geometry.points[index]);
                    }
                }
                return true;
            }
            case ShapeKind::Plane:
                return PlaneTriangles(desc, out);
            case ShapeKind::Heightfield:
                return HeightfieldTriangles(desc, out);
            }
            return false;
        }
    }

    void GeometryTriangles(const ShapeGeometry& geometry, Array<Float3>& outTriangles)
    {
        for (usize i = 0; i + 2 < geometry.indices.Size(); i += 3)
        {
            for (usize v = 0; v < 3; ++v)
            {
                const u32 index = geometry.indices[i + v];
                outTriangles.PushBack(index < geometry.points.Size() ? geometry.points[index] : Float3{0, 0, 0});
            }
        }
    }

    usize AppendBodyTriangles(Span<const BodyDesc> bodies, const AABB& bounds, Array<Float3>& outTriangles)
    {
        usize failed = 0;
        Array<Float3> local;
        Array<Float3> world;
        for (const BodyDesc& body : bodies)
        {
            world.Clear();
            bool built = !body.shapes.IsEmpty();
            for (usize s = 0; built && s < body.shapes.Size(); ++s)
            {
                const ShapeDesc& shape = body.shapes[s];
                local.Clear();
                built = LocalTriangles(shape, local);
                // A mirroring scale turns the triangles inside out: their winding swaps back.
                const bool mirrored = shape.scale.x * shape.scale.y * shape.scale.z < 0.0f;
                for (usize i = 0; built && i + 2 < local.Size(); i += 3)
                {
                    Float3 corner[3];
                    for (usize v = 0; v < 3; ++v)
                    {
                        const Float3 scaled{local[i + v].x * shape.scale.x, local[i + v].y * shape.scale.y,
                                            local[i + v].z * shape.scale.z};
                        const Float3 placed = shape.localPosition + RotateVector(shape.localRotation, scaled);
                        corner[v] = body.position + RotateVector(body.rotation, placed);
                    }
                    if (mirrored)
                    {
                        Swap(corner[1], corner[2]);
                    }
                    world.PushBack(corner[0]);
                    world.PushBack(corner[1]);
                    world.PushBack(corner[2]);
                }
            }
            if (!built)
            {
                ++failed;
                continue;
            }
            // Whole triangles that touch the bounds; the bake clips to its own as it rasterizes.
            for (usize i = 0; i + 2 < world.Size(); i += 3)
            {
                AABB extent = AABB::Empty();
                extent.Expand(world[i]);
                extent.Expand(world[i + 1]);
                extent.Expand(world[i + 2]);
                if (!extent.Intersects(bounds))
                {
                    continue;
                }
                outTriangles.PushBack(world[i]);
                outTriangles.PushBack(world[i + 1]);
                outTriangles.PushBack(world[i + 2]);
            }
        }
        return failed;
    }
}
