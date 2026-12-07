// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics.Resource - the `foundation.physics.resource` module.
//
// Cooked physics content, mirroring the mesh-resource split:
//   * CollisionShapeSource  - the cooked record: the shape's geometry in no backend's terms
//     (from CookConvexHull or CookTriangleMesh), and one backend's prepared form of it as a cache.
//   * CollisionShape        - the runtime product a component's Ref<> binds; hands the geometry,
//     and the cache when the world's backend made it, to PhysicsWorld as ShapeKind::Cooked. Its
//     outline (gizmos, the page, the thumbnail) is the geometry's triangles.
//   * PhysicalMaterialSource / PhysicalMaterial - surface properties a RigidBody can
//     reference instead of authoring friction and restitution inline.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module foundation.physics.resource;

import foundation.core;
import foundation.resource;
import foundation.content;
import foundation.physics;

using namespace foundation::core;
namespace resource = foundation::resource;

export namespace foundation::physics
{
    // Cooked collision shape: the geometry (the truth) and a backend's cache. Points are x,y,z
    // floats; indices are 3 per triangle (a hull's faces, or the mesh). Produced by the
    // CollisionShapeAssetBuilder.
    class CollisionShapeSource : public ISerializable
    {
        RTTI_OBJECT(CollisionShapeSource, ISerializable)
    public:
        bool convex = false;
        Array<f32> points;
        Array<u32> indices;
        Array<u32> triangleSlots; // a mesh's material slot per triangle (empty = all 0)
        String cacheBackend;      // the backend that made `cache` ("jolt"); empty = none
        Array<u8> cache;

        void Serialize(ISerializer& ar) override
        {
            foundation::core::Serialize(ar, "convex", convex);
            foundation::core::Serialize(ar, "points", points);
            foundation::core::Serialize(ar, "indices", indices);
            foundation::core::Serialize(ar, "triangleSlots", triangleSlots);
            foundation::core::Serialize(ar, "cacheBackend", cacheBackend);
            foundation::core::Serialize(ar, "cache", cache);
        }

        /// Takes a cook's result.
        void Assign(const CookedShape& cooked)
        {
            convex = cooked.geometry.convex;
            points.Clear();
            points.Reserve(cooked.geometry.points.Size() * 3);
            for (const Float3& p : cooked.geometry.points)
            {
                points.PushBack(p.x);
                points.PushBack(p.y);
                points.PushBack(p.z);
            }
            indices = cooked.geometry.indices;
            triangleSlots = cooked.geometry.triangleSlots;
            cacheBackend = cooked.cacheBackend;
            cache.Resize(cooked.cache.Size());
            if (!cooked.cache.IsEmpty())
            {
                MemCopy(cache.Data(), cooked.cache.Data(), cooked.cache.Size());
            }
        }
    };

    // Runtime product: what RigidBody and Collider components bind through Ref<CollisionShape>.
    class CollisionShape : public Object
    {
        RTTI_OBJECT(CollisionShape, Object)
    public:
        ShapeGeometry geometry;
        String cacheBackend;
        Array<byte> cache;
        Array<Float3> outline; // the geometry's triangles (3 vertices each)

        /// Takes a cook's result, its outline included (a shape cooked in place, with no content
        /// database).
        void Assign(const CookedShape& cooked)
        {
            geometry = cooked.geometry;
            cacheBackend = cooked.cacheBackend;
            cache = cooked.cache;
            outline.Clear();
            GeometryTriangles(geometry, outline);
        }

        /// The cache when `backend` made it, else empty (the world builds from the geometry).
        [[nodiscard]] Span<const byte> CacheFor(StringView backend) const noexcept
        {
            if (cache.IsEmpty() || cacheBackend.AsView() != backend)
            {
                return {};
            }
            return Span<const byte>(cache.Data(), cache.Size());
        }
    };

    class CollisionShapeFactory final : public resource::IResourceFactory
    {
    public:
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &CollisionShape::StaticType();
        }
        [[nodiscard]] const TypeInfo* CookedType() const override
        {
            return &CollisionShapeSource::StaticType();
        }
        [[nodiscard]] RefPtr<Object> Create(resource::ResourceManager&,
                                            foundation::content::Instance& instance) override
        {
            RefPtr<ISerializable> object = instance.ReadObject();
            CollisionShapeSource* source = Cast<CollisionShapeSource>(object.Get());
            if (source == nullptr)
            {
                return RefPtr<Object>{};
            }
            RefPtr<CollisionShape> shape = MakeRef<CollisionShape>(DefaultAllocator());
            shape->geometry.convex = source->convex;
            const usize pointCount = source->points.Size() / 3;
            shape->geometry.points.Reserve(pointCount);
            for (usize v = 0; v < pointCount; ++v)
            {
                shape->geometry.points.PushBack(Float3{source->points[v * 3 + 0],
                                                       source->points[v * 3 + 1],
                                                       source->points[v * 3 + 2]});
            }
            shape->geometry.indices = source->indices;
            shape->geometry.triangleSlots = source->triangleSlots;
            shape->cacheBackend = source->cacheBackend;
            shape->cache.Resize(source->cache.Size());
            if (!source->cache.IsEmpty())
            {
                MemCopy(shape->cache.Data(), source->cache.Data(), source->cache.Size());
            }
            GeometryTriangles(shape->geometry, shape->outline);
            return shape;
        }
    };

    // Surface properties; referenced by RigidBodyComponents (overrides the inline fields).
    class PhysicalMaterialSource : public ISerializable
    {
        RTTI_OBJECT(PhysicalMaterialSource, ISerializable)
    public:
        f32 friction = 0.5f;
        f32 restitution = 0.0f;
        f32 density = 1000.0f; // kg/m^3

        void Serialize(ISerializer& ar) override
        {
            foundation::core::Serialize(ar, "friction", friction);
            foundation::core::Serialize(ar, "restitution", restitution);
            foundation::core::Serialize(ar, "density", density);
        }
    };

    class PhysicalMaterial : public Object
    {
        RTTI_OBJECT(PhysicalMaterial, Object)
    public:
        f32 friction = 0.5f;
        f32 restitution = 0.0f;
        f32 density = 1000.0f;
    };

    class PhysicalMaterialFactory final : public resource::IResourceFactory
    {
    public:
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &PhysicalMaterial::StaticType();
        }
        [[nodiscard]] const TypeInfo* CookedType() const override
        {
            return &PhysicalMaterialSource::StaticType();
        }
        [[nodiscard]] RefPtr<Object> Create(resource::ResourceManager&,
                                            foundation::content::Instance& instance) override
        {
            RefPtr<ISerializable> object = instance.ReadObject();
            PhysicalMaterialSource* source = Cast<PhysicalMaterialSource>(object.Get());
            if (source == nullptr)
            {
                return RefPtr<Object>{};
            }
            RefPtr<PhysicalMaterial> material = MakeRef<PhysicalMaterial>(DefaultAllocator());
            material->friction = source->friction;
            material->restitution = source->restitution;
            material->density = source->density;
            return material;
        }
    };

    // Registers the cooked record and product types (content-database construction by type name).
    inline void RegisterPhysicsResource()
    {
        GlobalTypeRegistry().Register(CollisionShapeSource::StaticType());
        RegisterSerializable<CollisionShapeSource>();
        GlobalTypeRegistry().Register(CollisionShape::StaticType());
        GlobalTypeRegistry().Register(PhysicalMaterialSource::StaticType());
        RegisterSerializable<PhysicalMaterialSource>();
        GlobalTypeRegistry().Register(PhysicalMaterial::StaticType());
    }

    RTTI_DEFINE_OBJECT(CollisionShapeSource, "rtti::physics")
    RTTI_DEFINE_OBJECT(CollisionShape, "rtti::physics")
    RTTI_DEFINE_OBJECT(PhysicalMaterialSource, "rtti::physics")
    RTTI_DEFINE_OBJECT(PhysicalMaterial, "rtti::physics")
}

export namespace foundation::physics
{
    /// The physics resource module: what the engine composition builds this library's
    /// factories from.
    inline constexpr foundation::resource::ResourceFactoryDesc kPhysicsResourceFactories[] = {
        foundation::resource::FactoryByDefault<CollisionShape, CollisionShapeSource, CollisionShapeFactory>(),
        foundation::resource::FactoryByDefault<PhysicalMaterial, PhysicalMaterialSource, PhysicalMaterialFactory>(),
    };
    inline constexpr foundation::resource::ResourceModule kPhysicsResourceModule{
        u8"physics", &RegisterPhysicsResource, kPhysicsResourceFactories,
        sizeof(kPhysicsResourceFactories) / sizeof(kPhysicsResourceFactories[0])};
}
