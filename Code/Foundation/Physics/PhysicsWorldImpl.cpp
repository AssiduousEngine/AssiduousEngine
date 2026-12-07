// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics - PhysicsWorld implementation (a module implementation unit).
//
// All Jolt code lives here. The interface stays JPH-free, both to keep the API clean and because
// GCC's module serializer cannot digest Jolt's headers in an interface unit's global fragment.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/TransformedShape.h> // AppendBodyTriangles
#include <Jolt/Core/StreamIn.h>
#include <Jolt/Core/StreamOut.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/CollideShape.h> // CollideShape* (ShapeOverlap)
#include <Jolt/Physics/Collision/ShapeCast.h>    // RShapeCast, ShapeCast* (ShapeCast)
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>

#include <atomic>
#include <cmath>
#include <cstring>

module foundation.physics;

import foundation.core;

using namespace foundation::core;

namespace foundation::physics
{
    // ---- layers ----
    // ObjectLayer encoding: (semantic << 8) | designer group. Semantics keep the fixed
    // hard-coded rules (static-static never, trigger sensing); groups add the designer
    // matrix on top.
    namespace layers
    {
        constexpr JPH::ObjectLayer kStatic = 0;
        constexpr JPH::ObjectLayer kTrigger = 3;
        // A character's inner body (not a PhysicsLayer a body is authored on): queries and moving
        // bodies meet it; statics, triggers and other characters do not (the character itself
        // stands on statics, senses triggers and meets other characters directly).
        constexpr JPH::ObjectLayer kCharacter = 5;

        constexpr JPH::BroadPhaseLayer kBpStatic{0};
        constexpr JPH::BroadPhaseLayer kBpMoving{1};
        constexpr JPH::uint kBpCount = 2;

        [[nodiscard]] inline JPH::ObjectLayer From(PhysicsLayer layer, u8 group)
        {
            return static_cast<JPH::ObjectLayer>((static_cast<u32>(layer) << 8) | (group & 0x1Fu));
        }
        [[nodiscard]] inline JPH::ObjectLayer Semantic(JPH::ObjectLayer layer)
        {
            return static_cast<JPH::ObjectLayer>(layer >> 8);
        }
        [[nodiscard]] inline u32 Group(JPH::ObjectLayer layer)
        {
            return static_cast<u32>(layer & 0x1Fu);
        }

        // Semantic rules: statics never pair with statics; triggers sense everything
        // that moves; everything else collides.
        [[nodiscard]] inline bool SemanticCollides(JPH::ObjectLayer a, JPH::ObjectLayer b)
        {
            if (a == kStatic && b == kStatic)
            {
                return false;
            }
            if (a == kTrigger && b == kTrigger)
            {
                return false;
            }
            if ((a == kTrigger && b == kStatic) || (a == kStatic && b == kTrigger))
            {
                return false;
            }
            if (a == kCharacter || b == kCharacter)
            {
                const JPH::ObjectLayer other = a == kCharacter ? b : a;
                return other != kStatic && other != kTrigger && other != kCharacter;
            }
            return true;
        }
    }

    namespace
    {
        class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface
        {
        public:
            [[nodiscard]] JPH::uint GetNumBroadPhaseLayers() const override
            {
                return layers::kBpCount;
            }
            [[nodiscard]] JPH::BroadPhaseLayer
            GetBroadPhaseLayer(JPH::ObjectLayer layer) const override
            {
                return layers::Semantic(layer) == layers::kStatic ? layers::kBpStatic
                                                                  : layers::kBpMoving;
            }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
            [[nodiscard]] const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override
            {
                return "bp";
            }
#endif
        };

        class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter
        {
        public:
            [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer layer,
                                             JPH::BroadPhaseLayer bp) const override
            {
                if (layers::Semantic(layer) == layers::kStatic)
                {
                    return bp == layers::kBpMoving;
                }
                return true;
            }
        };

        class ObjectPairFilter final : public JPH::ObjectLayerPairFilter
        {
        public:
            u32 groupCollides[kCollisionGroupCount] = {}; // copied from world settings

            [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override
            {
                if (!layers::SemanticCollides(layers::Semantic(a), layers::Semantic(b)))
                {
                    return false;
                }
                const u32 groupA = layers::Group(a);
                const u32 groupB = layers::Group(b);
                return (groupCollides[groupA] & (1u << groupB)) != 0 &&
                       (groupCollides[groupB] & (1u << groupA)) != 0;
            }
        };

        // Query-side filter: match bodies whose group bit is in the mask.
        class GroupMaskFilter final : public JPH::ObjectLayerFilter
        {
        public:
            explicit GroupMaskFilter(u32 mask) : m_mask(mask) {}
            [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer layer) const override
            {
                return (m_mask & (1u << layers::Group(layer))) != 0;
            }

        private:
            u32 m_mask;
        };

        // Passes solid bodies only: a trigger (a Jolt sensor) is not a surface.
        [[nodiscard]] bool Holds(const Array<JPH::BodyID>& ids, JPH::BodyID id)
        {
            for (const JPH::BodyID& each : ids)
            {
                if (each == id)
                {
                    return true;
                }
            }
            return false;
        }

        // Passes triggers only: what a character stands inside.
        // A ray or sweep's bodies: triggers unless skipped, never the ignored user word's body or a
        // body the query starts inside.
        class QueryBodyFilter final : public JPH::BodyFilter
        {
        public:
            bool skipTriggers = false;
            Optional<u64> ignoreUserData;
            const Array<JPH::BodyID>* startsInside = nullptr;

            [[nodiscard]] bool ShouldCollide(const JPH::BodyID& id) const override
            {
                return startsInside == nullptr || !Holds(*startsInside, id);
            }
            [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& body) const override
            {
                if (skipTriggers && body.IsSensor())
                {
                    return false;
                }
                return !ignoreUserData.HasValue() || body.GetUserData() != ignoreUserData.Value();
            }
        };

        // A character's sweep: what a dynamic body meets, except characters' inner bodies.
        class CharacterSweepFilter final : public JPH::ObjectLayerFilter
        {
        public:
            explicit CharacterSweepFilter(const JPH::ObjectLayerFilter& base) : m_base(base) {}
            [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer layer) const override
            {
                return layers::Semantic(layer) != layers::kCharacter && m_base.ShouldCollide(layer);
            }

        private:
            const JPH::ObjectLayerFilter& m_base;
        };

        class SensorBodyFilter final : public JPH::BodyFilter
        {
        public:
            [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& body) const override
            {
                return body.IsSensor();
            }
        };

        [[nodiscard]] JPH::Vec3 ToJph(Float3 v) { return JPH::Vec3(v.x, v.y, v.z); }
        [[nodiscard]] JPH::Quat ToJph(Quaternion q) { return JPH::Quat(q.x, q.y, q.z, q.w); }
        [[nodiscard]] Float3 FromJph(JPH::Vec3 v) { return Float3{v.GetX(), v.GetY(), v.GetZ()}; }
        // A body id carries Jolt's index and sequence number in its low 32 bits; Jolt's invalid id
        // is the engine's invalid id.
        [[nodiscard]] JPH::BodyID ToJph(BodyId id)
        {
            return id.IsValid() ? JPH::BodyID(static_cast<u32>(id.value)) : JPH::BodyID();
        }
        [[nodiscard]] BodyId FromJph(JPH::BodyID id)
        {
            return id.IsInvalid() ? BodyId{} : BodyId{id.GetIndexAndSequenceNumber()};
        }
        [[nodiscard]] Quaternion FromJph(JPH::Quat q)
        {
            return Quaternion{q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
        }

        // Run `fn(const JPH::Shape&)` with a stack-constructed convex query volume (sphere, box,
        // capsule) for ShapeCast and ShapeOverlap, using Jolt's transient-shape idiom (SetEmbedded
        // marks the refcount so a query cannot delete a stack object). This avoids heap Refs because
        // these queries can run per projectile per frame. Other ShapeKinds are body shapes, not
        // query shapes, and return false (the query does nothing). Dimensions come straight from
        // scripts, so non-positive sizes are rejected here (false, so no hit) instead of tripping
        // Jolt's debug asserts or feeding the broadphase NaNs.
        template <typename Fn> [[nodiscard]] bool WithQueryShape(const QueryShape& q, Fn&& fn)
        {
            switch (q.kind)
            {
            case ShapeKind::Box:
            {
                const f32 minExtent =
                    Min(q.halfExtents.x, Min(q.halfExtents.y, q.halfExtents.z));
                if (!(minExtent > 0.0f))
                {
                    return false;
                }
                // Jolt asserts halfExtent >= convexRadius; shrink the radius for thin boxes.
                const float convexRadius =
                    Min(JPH::cDefaultConvexRadius, minExtent * 0.5f);
                JPH::BoxShape shape(ToJph(q.halfExtents), convexRadius);
                shape.SetEmbedded();
                fn(shape);
                return true;
            }
            case ShapeKind::Sphere:
            {
                if (!(q.radius > 0.0f))
                {
                    return false;
                }
                JPH::SphereShape shape(q.radius);
                shape.SetEmbedded();
                fn(shape);
                return true;
            }
            case ShapeKind::Capsule:
            {
                if (!(q.radius > 0.0f) || !(q.halfHeight > 0.0f))
                {
                    return false;
                }
                JPH::CapsuleShape shape(q.halfHeight, q.radius);
                shape.SetEmbedded();
                fn(shape);
                return true;
            }
            default:
                return false;
            }
        }

        // Process-wide Jolt start-up (allocator, factory, types), refcounted across worlds and
        // cooks. It takes a lock, not a bare counter: parallel cooks (the cook driver builds on job
        // workers) each acquire, and a second caller must not use Jolt before the first has
        // finished registering it, nor may a release tear it down under a caller still acquiring.
        Mutex g_joltMutex;
        i32 g_joltUsers = 0;
        void AcquireJolt()
        {
            ScopedLock lock(g_joltMutex);
            if (g_joltUsers++ == 0)
            {
                JPH::RegisterDefaultAllocator();
                JPH::Factory::sInstance = new JPH::Factory();
                JPH::RegisterTypes();
            }
        }
        void ReleaseJolt()
        {
            ScopedLock lock(g_joltMutex);
            if (--g_joltUsers == 0)
            {
                JPH::UnregisterTypes();
                delete JPH::Factory::sInstance;
                JPH::Factory::sInstance = nullptr;
            }
        }

        // One worker pool for every world: a world each made its own, a thread per core per world,
        // so a game with a few scenes ran several pools' worth of threads. Refcounted by the
        // worlds; made with the first world's allocator, which every later world shares (the
        // physics subsystem's), and gone with the last.
        Mutex g_poolMutex;
        i32 g_poolUsers = 0;
        UniquePtr<JPH::JobSystemThreadPool> g_pool;
        JPH::JobSystemThreadPool* AcquireJobPool(core::IAllocator& allocator)
        {
            ScopedLock lock(g_poolMutex);
            if (g_poolUsers++ == 0)
            {
                g_pool = MakeUnique<JPH::JobSystemThreadPool>(
                    allocator, JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                    static_cast<int>(JPH::thread::hardware_concurrency()) - 1);
            }
            return g_pool.Get();
        }
        void ReleaseJobPool()
        {
            ScopedLock lock(g_poolMutex);
            if (--g_poolUsers == 0)
            {
                g_pool = nullptr;
            }
        }

        // A cooked shape's cache is Jolt binary shape state; these adapters bridge it to Array<byte>.
        struct BlobOut final : JPH::StreamOut
        {
            Array<byte>& blob;
            explicit BlobOut(Array<byte>& b) : blob(b) {}
            void WriteBytes(const void* data, size_t count) override
            {
                const usize offset = blob.Size();
                blob.Resize(offset + count);
                std::memcpy(blob.Data() + offset, data, count);
            }
            [[nodiscard]] bool IsFailed() const override { return false; }
        };

        struct BlobIn final : JPH::StreamIn
        {
            Span<const byte> blob;
            usize cursor = 0;
            bool failed = false;
            explicit BlobIn(Span<const byte> b) : blob(b) {}
            void ReadBytes(void* out, size_t count) override
            {
                if (cursor + count > blob.Size())
                {
                    failed = true;
                    return;
                }
                std::memcpy(out, blob.Data() + cursor, count);
                cursor += count;
            }
            // istream semantics: EOF only trips when a read runs past the end; Jolt
            // checks IsEOF() after a fully-consumed successful restore.
            [[nodiscard]] bool IsEOF() const override { return failed; }
            [[nodiscard]] bool IsFailed() const override { return failed; }
        };

        [[nodiscard]] JPH::Ref<JPH::Shape> RestoreCooked(Span<const byte> blob)
        {
            // Jolt indexes its construct table with the leading subtype byte unvalidated, so
            // reject out-of-range values before handing over a corrupt or foreign blob.
            if (blob.IsEmpty() || static_cast<JPH::uint>(blob[0]) >= JPH::NumSubShapeTypes)
            {
                return {};
            }
            BlobIn in(blob);
            JPH::Shape::ShapeResult result = JPH::Shape::sRestoreFromBinaryState(in);
            if (in.IsFailed() || !result.IsValid())
            {
                return {};
            }
            return result.Get();
        }

        // A convex hull over `points`; Jolt reduces them to the hull's corners within `tolerance`.
        [[nodiscard]] JPH::Ref<JPH::Shape> MakeHull(Span<const Float3> points, f32 tolerance)
        {
            if (points.Size() < 4)
            {
                return {};
            }
            JPH::Array<JPH::Vec3> hull;
            hull.reserve(points.Size());
            for (const Float3& p : points)
            {
                hull.push_back(ToJph(p));
            }
            JPH::ConvexHullShapeSettings settings(hull);
            settings.mHullTolerance = tolerance;
            JPH::Shape::ShapeResult result = settings.Create();
            return result.IsValid() ? result.Get() : JPH::Ref<JPH::Shape>{};
        }

        // A triangle mesh; each triangle's material slot rides in Jolt's per-triangle user data
        // (RayHit::surface), Jolt's own material index staying 0 (no JPH::PhysicsMaterial).
        [[nodiscard]] JPH::Ref<JPH::Shape> MakeMesh(Span<const Float3> points, Span<const u32> indices,
                                                    Span<const u32> slots)
        {
            const usize triangleCount = indices.Size() / 3;
            if (points.IsEmpty() || triangleCount == 0 || indices.Size() % 3 != 0 ||
                (!slots.IsEmpty() && slots.Size() != triangleCount))
            {
                return {};
            }
            JPH::VertexList vertices;
            vertices.reserve(points.Size());
            for (const Float3& p : points)
            {
                vertices.push_back(JPH::Float3(p.x, p.y, p.z));
            }
            JPH::IndexedTriangleList triangles;
            triangles.reserve(triangleCount);
            for (usize t = 0; t < triangleCount; ++t)
            {
                triangles.push_back(JPH::IndexedTriangle(indices[t * 3 + 0], indices[t * 3 + 1],
                                                         indices[t * 3 + 2], 0,
                                                         slots.IsEmpty() ? 0 : slots[t]));
            }
            JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles));
            settings.mPerTriangleUserData = true;
            JPH::Shape::ShapeResult result = settings.Create();
            return result.IsValid() ? result.Get() : JPH::Ref<JPH::Shape>{};
        }

        // A cooked shape: from the cache when there is one that loads, else built from the geometry.
        // The geometry's hull points are already a hull's corners: Jolt's least tolerance keeps them.
        [[nodiscard]] JPH::Ref<JPH::Shape> BuildCooked(const ShapeDesc& desc)
        {
            if (!desc.cache.IsEmpty())
            {
                JPH::Ref<JPH::Shape> cached = RestoreCooked(desc.cache);
                if (cached != nullptr)
                {
                    return cached;
                }
            }
            const ShapeGeometryView& geometry = desc.geometry;
            if (geometry.convex)
            {
                return MakeHull(geometry.points, 1.0e-3f);
            }
            return MakeMesh(geometry.points, geometry.indices, geometry.triangleSlots);
        }

        // Build a Jolt HeightFieldShape from a square grid of world-Y height floats. Jolt maps
        // sample (x, z) to world = offset + scale * (x, height, z); we centre the footprint on the
        // shape origin (offset.xz = -worldSize/2, scale.xz = worldSize/(n-1), scale.y = 1, height =
        // the world-Y value). Jolt itself rounds the sample count up to its block size and fills the
        // padding with cNoCollisionValue, so we pass the grid straight through without padding it.
        [[nodiscard]] JPH::Ref<JPH::Shape> BuildHeightfield(const ShapeDesc& desc)
        {
            const u32 n = desc.heightSampleCount;
            if (n < 2 || desc.heightSamples.Size() < static_cast<usize>(n) * n)
            {
                return {};
            }
            const f32 sx = desc.heightWorldSize.x / static_cast<f32>(n - 1);
            const f32 sz = desc.heightWorldSize.y / static_cast<f32>(n - 1);
            JPH::HeightFieldShapeSettings settings(
                desc.heightSamples.Data(),
                JPH::Vec3(-desc.heightWorldSize.x * 0.5f, 0.0f, -desc.heightWorldSize.y * 0.5f),
                JPH::Vec3(sx, 1.0f, sz), n);
            JPH::Shape::ShapeResult result = settings.Create();
            return result.IsValid() ? result.Get() : JPH::Ref<JPH::Shape>{};
        }

        // A shape a world prepared for its bodies to share (CreateShape).
        struct ShapeSlot
        {
            JPH::Ref<JPH::Shape> shape;
        };
        using ShapePool = HandlePool<ShapeTag, ShapeSlot>;

        // A convex shape is built at unit density, so a shape several bodies share is never
        // changed for one of them: CreateBody scales the mass to the body's own density.
        void MakeUnitDensity(JPH::Shape* shape)
        {
            if (shape != nullptr && shape->GetType() == JPH::EShapeType::Convex)
            {
                static_cast<JPH::ConvexShape*>(shape)->SetDensity(1.0f);
            }
        }

        // One shape of a body; `shapes` resolves a shared shape (null where there is no world: the
        // shape is then built from its data).
        [[nodiscard]] JPH::Ref<JPH::Shape> BuildOne(const ShapeDesc& desc, const ShapePool* shapes)
        {
            JPH::Ref<JPH::Shape> shape;
            switch (desc.kind)
            {
            case ShapeKind::Box:
            {
                // Jolt asserts halfExtent >= convexRadius: a thin box (an imported model's
                // placeholder body box is 0.01) gets a smaller radius, as a query box does.
                const f32 minExtent =
                    Min(desc.halfExtents.x, Min(desc.halfExtents.y, desc.halfExtents.z));
                if (!(minExtent > 0.0f))
                {
                    return nullptr;
                }
                shape = new JPH::BoxShape(ToJph(desc.halfExtents),
                                          Min(JPH::cDefaultConvexRadius, minExtent * 0.5f));
                break;
            }
            case ShapeKind::Sphere:
                shape = new JPH::SphereShape(desc.radius);
                break;
            case ShapeKind::Capsule:
                shape = new JPH::CapsuleShape(desc.halfHeight, desc.radius);
                break;
            case ShapeKind::Cooked:
                if (desc.shape.IsValid() && shapes != nullptr)
                {
                    const ShapeSlot* shared = shapes->Get(desc.shape);
                    shape = shared != nullptr ? shared->shape : JPH::Ref<JPH::Shape>{};
                }
                else
                {
                    shape = BuildCooked(desc);
                    MakeUnitDensity(shape.GetPtr());
                }
                break;
            case ShapeKind::Plane:
                shape = new JPH::PlaneShape(
                    JPH::Plane(ToJph(desc.planeNormal).Normalized(), desc.planeDistance), nullptr,
                    desc.planeHalfExtent);
                break;
            case ShapeKind::Heightfield:
                shape = BuildHeightfield(desc);
                break;
            }
            if (desc.kind != ShapeKind::Cooked)
            {
                MakeUnitDensity(shape.GetPtr());
            }
            if (shape != nullptr &&
                (desc.scale.x != 1.0f || desc.scale.y != 1.0f || desc.scale.z != 1.0f))
            {
                shape = new JPH::ScaledShape(shape, ToJph(desc.scale));
            }
            return shape;
        }

        [[nodiscard]] JPH::Ref<JPH::Shape> BuildShape(const BodyDesc& desc, const ShapePool* shapes)
        {
            if (desc.shapes.IsEmpty())
            {
                return nullptr;
            }
            // One shape at the origin with no local rotation is used as is; any placement (offset
            // or rotation) goes through a compound, which is the only thing that applies it.
            const Quaternion& lone = desc.shapes[0].localRotation;
            const bool loneRotated = lone.x != 0.0f || lone.y != 0.0f || lone.z != 0.0f;
            if (desc.shapes.Size() == 1 && desc.shapes[0].localPosition.x == 0.0f &&
                desc.shapes[0].localPosition.y == 0.0f && desc.shapes[0].localPosition.z == 0.0f &&
                !loneRotated)
            {
                return BuildOne(desc.shapes[0], shapes);
            }
            JPH::StaticCompoundShapeSettings compound;
            for (const ShapeDesc& child : desc.shapes)
            {
                JPH::Ref<JPH::Shape> shape = BuildOne(child, shapes);
                if (shape == nullptr)
                {
                    return nullptr;
                }
                compound.AddShape(ToJph(child.localPosition), ToJph(child.localRotation), shape);
            }
            JPH::Shape::ShapeResult result = compound.Create();
            return result.IsValid() ? result.Get() : JPH::Ref<JPH::Shape>{};
        }

        // Contacts per body pair, not per sub-shape pair: a compound's children touching one body
        // are one contact, begun on the first and ended with the last. Jolt removes a contact when
        // its bodies fall asleep, though they still touch; such a pair is kept, asleep, and ends
        // only if its bodies wake apart. A sensor's pair ends as a trigger exit.
        struct ContactBuffer final : JPH::ContactListener
        {
            struct Pair
            {
                BodyId bodyA;
                BodyId bodyB;
                u64 userA = 0;
                u64 userB = 0;
                u32 touching = 0; // sub-shape contacts this step
                bool sensor = false;
                bool asleep = false; // removed by sleep, still touching
            };

            Mutex mutex;
            Array<ContactEvent> events;
            HashMap<u64, Pair> pairs;
            Array<u64> ended;  // pairs whose last sub-shape contact went this step
            Array<u64> asleep; // pairs kept through their bodies' sleep
            // Set after the PhysicsSystem is constructed; read only after an Update, when bodies may
            // be locked (never inside OnContactRemoved, where Jolt forbids touching them).
            JPH::PhysicsSystem* system = nullptr;

            [[nodiscard]] static u64 PairKey(JPH::BodyID a, JPH::BodyID b) noexcept
            {
                return (static_cast<u64>(a.GetIndexAndSequenceNumber()) << 32) |
                       b.GetIndexAndSequenceNumber();
            }

            void OnContactAdded(const JPH::Body& a, const JPH::Body& b,
                                const JPH::ContactManifold& manifold,
                                JPH::ContactSettings&) override
            {
                ContactEvent e;
                e.kind =
                    a.IsSensor() || b.IsSensor() ? ContactKind::TriggerEnter : ContactKind::Begin;
                e.bodyA = FromJph(a.GetID());
                e.bodyB = FromJph(b.GetID());
                e.userA = a.GetUserData();
                e.userB = b.GetUserData();
                e.normal = FromJph(manifold.mWorldSpaceNormal);
                if (manifold.mRelativeContactPointsOn1.size() > 0)
                {
                    e.point = FromJph(manifold.GetWorldSpaceContactPointOn1(0));
                }
                // Approach speed, not a solver impulse (see ContactEvent::speed): Jolt does
                // not expose the true impulse cleanly here, so we report the magnitude of the
                // relative velocity along the contact normal, a physically meaningful measure
                // of how hard the two bodies met.
                const JPH::Vec3 relative = a.GetLinearVelocity() - b.GetLinearVelocity();
                e.speed = std::fabs(relative.Dot(manifold.mWorldSpaceNormal));
                const u64 key = PairKey(a.GetID(), b.GetID());
                ScopedLock lock(mutex);
                Pair* pair = pairs.Find(key);
                if (pair == nullptr)
                {
                    pairs.InsertOrAssign(key, Pair{e.bodyA, e.bodyB, e.userA, e.userB, 0,
                                                   e.kind == ContactKind::TriggerEnter, false});
                    pair = pairs.Find(key);
                }
                ++pair->touching;
                if (pair->touching > 1)
                {
                    return; // another child of the same pair: already begun
                }
                if (pair->asleep)
                {
                    pair->asleep = false; // woke still touching: the contact never ended
                    return;
                }
                events.PushBack(e);
            }
            void OnContactRemoved(const JPH::SubShapeIDPair& subShapes) override
            {
                const u64 key = PairKey(subShapes.GetBody1ID(), subShapes.GetBody2ID());
                ScopedLock lock(mutex);
                Pair* pair = pairs.Find(key);
                if (pair == nullptr || pair->touching == 0)
                {
                    return;
                }
                if (--pair->touching == 0)
                {
                    ended.PushBack(key); // decided after the step: separated, or asleep
                }
            }

            // After an Update: a pair whose bodies woke apart ends now; a pair that lost its last
            // contact ends unless its bodies only fell asleep.
            void FinishStep()
            {
                ScopedLock lock(mutex);
                const JPH::BodyLockInterface& bodies = system->GetBodyLockInterface();
                // 0: the body is gone; 1: awake; 2: asleep or static (never moves on its own).
                const auto state = [&bodies](BodyId id) -> int
                {
                    JPH::BodyLockRead read(bodies, ToJph(id));
                    if (!read.Succeeded())
                    {
                        return 0;
                    }
                    const JPH::Body& body = read.GetBody();
                    return body.IsStatic() || !body.IsActive() ? 2 : 1;
                };
                const auto end = [this](const Pair& pair, bool goneA, bool goneB)
                {
                    ContactEvent e;
                    e.kind = pair.sensor ? ContactKind::TriggerExit : ContactKind::End;
                    e.bodyA = pair.bodyA;
                    e.bodyB = pair.bodyB;
                    // A destroyed body's side is 0, as the subsystem expects for a body gone.
                    e.userA = goneA ? 0 : pair.userA;
                    e.userB = goneB ? 0 : pair.userB;
                    events.PushBack(e);
                };
                for (usize i = 0; i < asleep.Size();)
                {
                    Pair* pair = pairs.Find(asleep[i]);
                    if (pair == nullptr || !pair->asleep)
                    {
                        asleep.RemoveAtSwap(i); // touching again: woke still in contact
                        continue;
                    }
                    const int a = state(pair->bodyA), b = state(pair->bodyB);
                    if (a == 2 && b == 2)
                    {
                        ++i; // still asleep together
                        continue;
                    }
                    end(*pair, a == 0, b == 0); // woke (or went) without touching again
                    pairs.Remove(asleep[i]);
                    asleep.RemoveAtSwap(i);
                }
                for (const u64 key : ended)
                {
                    Pair* pair = pairs.Find(key);
                    if (pair == nullptr || pair->touching > 0 || pair->asleep)
                    {
                        continue; // touching again within the step, or already handled
                    }
                    const int a = state(pair->bodyA), b = state(pair->bodyB);
                    if (a == 2 && b == 2)
                    {
                        // Fell asleep in contact (or at rest inside a sensor): still touching.
                        pair->asleep = true;
                        asleep.PushBack(key);
                        continue;
                    }
                    end(*pair, a == 0, b == 0);
                    pairs.Remove(key);
                }
                ended.Clear();
            }
        };
    }

    bool CookConvexHull(Span<const Float3> points, CookedShape& out, f32 hullTolerance)
    {
        out = CookedShape{};
        AcquireJolt(); // the factory and type registry must exist for shape construction
        bool ok = false;
        {
            const JPH::Ref<JPH::Shape> shape = MakeHull(points, hullTolerance);
            if (shape != nullptr)
            {
                // Jolt keeps the corners about the centre of mass; the geometry is in the points'
                // own space. Each face is a counter-clockwise polygon, fanned into triangles.
                const auto& hull = static_cast<const JPH::ConvexHullShape&>(*shape);
                const JPH::Vec3 centre = hull.GetCenterOfMass();
                out.geometry.convex = true;
                for (JPH::uint i = 0; i < hull.GetNumPoints(); ++i)
                {
                    out.geometry.points.PushBack(FromJph(centre + hull.GetPoint(i)));
                }
                JPH::Array<JPH::uint> face;
                for (JPH::uint f = 0; f < hull.GetNumFaces(); ++f)
                {
                    face.resize(hull.GetNumVerticesInFace(f));
                    const JPH::uint count = hull.GetFaceVertices(f, static_cast<JPH::uint>(face.size()), face.data());
                    for (JPH::uint v = 1; v + 1 < count; ++v)
                    {
                        out.geometry.indices.PushBack(face[0]);
                        out.geometry.indices.PushBack(face[v]);
                        out.geometry.indices.PushBack(face[v + 1]);
                    }
                }
                out.cacheBackend = String(StringView(kJoltBackendId));
                BlobOut blob(out.cache);
                shape->SaveBinaryState(blob);
                ok = true;
            }
        }
        ReleaseJolt();
        return ok;
    }

    bool CookTriangleMesh(Span<const Float3> positions, Span<const u32> indices,
                          Span<const u32> triangleMaterialSlots, CookedShape& out)
    {
        out = CookedShape{};
        if (positions.IsEmpty() || indices.IsEmpty() || indices.Size() % 3 != 0)
        {
            return false;
        }
        const usize triangleCount = indices.Size() / 3;
        if (!triangleMaterialSlots.IsEmpty() && triangleMaterialSlots.Size() != triangleCount)
        {
            return false;
        }
        // The geometry keeps only triangles with area: a repeated corner or three in a line
        // collides with nothing, on any backend.
        ShapeGeometry& geometry = out.geometry;
        geometry.points.Reserve(positions.Size());
        for (const Float3& p : positions)
        {
            geometry.points.PushBack(p);
        }
        for (usize t = 0; t < triangleCount; ++t)
        {
            const u32 a = indices[t * 3 + 0];
            const u32 b = indices[t * 3 + 1];
            const u32 c = indices[t * 3 + 2];
            if (a >= positions.Size() || b >= positions.Size() || c >= positions.Size())
            {
                out = CookedShape{};
                return false;
            }
            const Float3 normal = Cross(positions[b] - positions[a], positions[c] - positions[a]);
            if (a == b || b == c || a == c || Dot(normal, normal) <= 1.0e-20f)
            {
                continue;
            }
            geometry.indices.PushBack(a);
            geometry.indices.PushBack(b);
            geometry.indices.PushBack(c);
            if (!triangleMaterialSlots.IsEmpty())
            {
                geometry.triangleSlots.PushBack(triangleMaterialSlots[t]);
            }
        }
        if (geometry.indices.IsEmpty())
        {
            out = CookedShape{};
            return false;
        }
        AcquireJolt();
        bool ok = false;
        {
            const JPH::Ref<JPH::Shape> shape =
                MakeMesh(Span<const Float3>(geometry.points.Data(), geometry.points.Size()),
                         Span<const u32>(geometry.indices.Data(), geometry.indices.Size()),
                         Span<const u32>(geometry.triangleSlots.Data(), geometry.triangleSlots.Size()));
            if (shape != nullptr)
            {
                out.cacheBackend = String(StringView(kJoltBackendId));
                BlobOut blob(out.cache);
                shape->SaveBinaryState(blob);
                ok = true;
            }
        }
        ReleaseJolt();
        if (!ok)
        {
            out = CookedShape{};
        }
        return ok;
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

    usize AppendBodyTriangles(Span<const BodyDesc> bodies, const AABB& bounds,
                              Array<Float3>& outTriangles)
    {
        usize failed = 0;
        AcquireJolt();
        {
            const JPH::AABox box(ToJph(bounds.min), ToJph(bounds.max));
            JPH::Float3 buffer[3 * JPH::Shape::cGetTrianglesMinTrianglesRequested];
            for (const BodyDesc& body : bodies)
            {
                JPH::Ref<JPH::Shape> shape = BuildShape(body, nullptr);
                if (shape == nullptr)
                {
                    ++failed;
                    continue;
                }
                // A compound only yields triangles through its leaves, so every shape goes
                // through CollectTransformedShapes first (a leaf collects itself). The body's
                // origin is its centre of mass, as CreateBody places it.
                const JPH::Quat rotation = ToJph(body.rotation);
                const JPH::TransformedShape whole(
                    JPH::RVec3(ToJph(body.position)) + rotation * shape->GetCenterOfMass(),
                    rotation, shape, JPH::BodyID());
                JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> leaves;
                whole.CollectTransformedShapes(box, leaves);
                for (const JPH::TransformedShape& leaf : leaves.mHits)
                {
                    JPH::Shape::GetTrianglesContext context;
                    leaf.GetTrianglesStart(context, box, JPH::RVec3::sZero());
                    for (;;)
                    {
                        const int count = leaf.GetTrianglesNext(
                            context, JPH::Shape::cGetTrianglesMinTrianglesRequested, buffer);
                        if (count <= 0)
                        {
                            break;
                        }
                        // The box only culls inside meshes and heightfields; a convex shape or a
                        // plane gives all of itself, so each triangle is tested here.
                        for (int t = 0; t < count; ++t)
                        {
                            const JPH::Float3* corner = &buffer[3 * t];
                            AABB extent = AABB::Empty();
                            for (int v = 0; v < 3; ++v)
                            {
                                extent.Expand(Float3{corner[v].x, corner[v].y, corner[v].z});
                            }
                            if (!extent.Intersects(bounds))
                            {
                                continue;
                            }
                            for (int v = 0; v < 3; ++v)
                            {
                                outTriangles.PushBack(Float3{corner[v].x, corner[v].y, corner[v].z});
                            }
                        }
                    }
                }
            }
        }
        ReleaseJolt();
        return failed;
    }

    struct PhysicsWorld::Impl
    {
        explicit Impl(core::IAllocator& allocator) : shapes(allocator), joints(allocator), characters(allocator) {}

        BroadPhaseLayers broadPhaseLayers;
        ObjectVsBroadPhase objectVsBroadPhase;
        ObjectPairFilter pairFilter;
        ContactBuffer contacts;
        UniquePtr<JPH::TempAllocatorImpl> tempAllocator;
        JPH::JobSystemThreadPool* jobSystem = nullptr; // shared by every world (AcquireJobPool)
        // Budgets met, each said once: a body past maxBodies, and the update's own caches.
        bool saidBodyLimit = false;
        u32 saidUpdateErrors = 0;
        u32 maxBodies = 0;
        UniquePtr<JPH::PhysicsSystem> system;
        ShapePool shapes;
        usize shapeCount = 0;
        // A joint's slot. The two body IDs are kept in the slot so
        // DestroyJoint can wake the surviving bodies by ID through the body manager: the
        // constraint's raw Body pointers dangle if a connected body was destroyed first (as when
        // deactivating an entity destroys a joint target's body before the joint is torn down).
        struct JointSlot
        {
            JPH::Ref<JPH::Constraint> joint;
            JPH::BodyID bodyA;
            JPH::BodyID bodyB; // invalid = world attachment
        };
        HandlePool<JointTag, JointSlot> joints;
        struct CharacterSlot
        {
            JPH::Ref<JPH::CharacterVirtual> character;
            Float2 steps; // (stepUp, stepDown)
            // The triggers it stood inside after its last sweep: a character is a swept capsule,
            // not a body in the solver, so the contact listener never sees it enter one;
            // UpdateCharacter compares these and raises TriggerEnter/TriggerExit itself.
            Array<JPH::BodyID> sensors;
        };
        HandlePool<CharacterTag, CharacterSlot> characters;
        // Characters block each other: each is checked against the rest as it moves.
        JPH::CharacterVsCharacterCollisionSimple characterCollision;
    };

    PhysicsWorld::PhysicsWorld(core::IAllocator& allocator, const PhysicsWorldSettings& settings)
    {
        AcquireJolt();
        m_impl = MakeUnique<Impl>(allocator, allocator);
        m_impl->tempAllocator =
            MakeUnique<JPH::TempAllocatorImpl>(allocator, 10 * 1024 * 1024);
        m_impl->jobSystem = AcquireJobPool(allocator);
        m_impl->maxBodies = settings.maxBodies;
        m_impl->system = MakeUnique<JPH::PhysicsSystem>(allocator);
        for (u32 i = 0; i < kCollisionGroupCount; ++i)
        {
            m_impl->pairFilter.groupCollides[i] = settings.groupCollides[i];
        }
        m_impl->system->Init(settings.maxBodies, 0, settings.maxBodyPairs,
                             settings.maxContactConstraints, m_impl->broadPhaseLayers,
                             m_impl->objectVsBroadPhase, m_impl->pairFilter);
        m_impl->system->SetGravity(ToJph(settings.gravity));
        m_impl->contacts.system = m_impl->system.Get(); // FinishStep reads bodies after an Update
        m_impl->system->SetContactListener(&m_impl->contacts);
    }

    StringView PhysicsWorld::BackendId() const
    {
        return kJoltBackendId;
    }

    PhysicsWorld::~PhysicsWorld()
    {
        m_impl = nullptr;
        ReleaseJobPool();
        ReleaseJolt();
    }

    void PhysicsWorld::SetGravity(Float3 gravity) { m_impl->system->SetGravity(ToJph(gravity)); }
    Float3 PhysicsWorld::Gravity() const { return FromJph(m_impl->system->GetGravity()); }

    ShapeHandle PhysicsWorld::CreateShape(const ShapeDesc& desc)
    {
        if (desc.kind != ShapeKind::Cooked)
        {
            return {};
        }
        JPH::Ref<JPH::Shape> shape = BuildCooked(desc);
        if (shape == nullptr)
        {
            return {};
        }
        MakeUnitDensity(shape.GetPtr()); // before any body shares it
        ++m_impl->shapeCount;
        return m_impl->shapes.Allocate(ShapeSlot{shape});
    }

    void PhysicsWorld::DestroyShape(ShapeHandle id)
    {
        // The bodies made with it hold their own reference to Jolt's shape.
        if (m_impl->shapes.Free(id))
        {
            --m_impl->shapeCount;
        }
    }

    usize PhysicsWorld::ShapeCount() const
    {
        return m_impl->shapeCount;
    }

    BodyId PhysicsWorld::CreateBody(const BodyDesc& desc)
    {
        JPH::Ref<JPH::Shape> shape = BuildShape(desc, &m_impl->shapes);
        if (shape == nullptr)
        {
            return BodyId{};
        }

        const PhysicsLayer layer = desc.isTrigger ? PhysicsLayer::Trigger : desc.layer;
        const u8 group = static_cast<u8>(desc.group & 0x1Fu);
        MotionKind motionKind = desc.motion;
        if (motionKind != MotionKind::Static && shape->MustBeStatic())
        {
            // Jolt's own rule (Shape::MustBeStatic: mesh, heightfield, plane, and any compound
            // or decorated shape holding one): such a shape derives no mass, and Jolt sets mass
            // properties for every non-static body, dynamic or kinematic, so it asserts
            // "Invalid mass" at creation (a release build instead gets a body with no inertia).
            // Treat it as a data error, not a crash: the body simulates as static, and the scene
            // system names the entity.
            LOG_ERROR(u8"Physics",
                      u8"{} body over a mesh/plane/heightfield shape: such a shape can only be "
                      u8"static (a moving body needs a convex shape: box, sphere, capsule, convex "
                      u8"hull) - simulated as STATIC",
                      motionKind == MotionKind::Kinematic ? u8"kinematic" : u8"dynamic");
            motionKind = MotionKind::Static;
        }
        const JPH::EMotionType motion = motionKind == MotionKind::Static ? JPH::EMotionType::Static
                                        : motionKind == MotionKind::Kinematic
                                            ? JPH::EMotionType::Kinematic
                                            : JPH::EMotionType::Dynamic;
        JPH::BodyCreationSettings settings(shape, ToJph(desc.position), ToJph(desc.rotation),
                                           motion, layers::From(layer, group));
        settings.mFriction = desc.friction;
        settings.mRestitution = desc.restitution;
        settings.mLinearDamping = desc.linearDamping;
        settings.mAngularDamping = desc.angularDamping;
        settings.mIsSensor = desc.isTrigger;
        settings.mUserData = desc.userData;
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateMassAndInertia;
        if (motionKind == MotionKind::Dynamic)
        {
            if (desc.continuousCollision)
            {
                settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
            }
            // A convex shape degenerate to zero volume (a hull cooked from a flat quad; Jolt
            // refuses a zero scale at shape creation, so the flat hull is the reachable case)
            // derives no mass and would trip the same "Invalid mass" assert. It still collides
            // correctly, so it gets the mass and inertia of a solid box filling its local bounds
            // (a centimetre thick at least), density-derived or scaled to the explicit mass, and
            // keeps simulating; the warning points at the data.
            const JPH::MassProperties derived = shape->GetMassProperties();
            const bool shapeDerivesMass = derived.mMass > 0.0f && std::isfinite(derived.mMass);
            const f32 density = desc.density > 0.0f ? desc.density : 1000.0f;
            if (shapeDerivesMass)
            {
                // Its convex leaves are at unit density, so the derived mass is the volume: scaling
                // to volume times density scales the inertia with it, as a shape at that density
                // would give.
                JPH::MassProperties scaled = derived;
                scaled.ScaleToMass(derived.mMass * density);
                settings.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
                settings.mMassPropertiesOverride = scaled;
            }
            if (!shapeDerivesMass)
            {
                JPH::Vec3 size = shape->GetLocalBounds().GetSize();
                size = JPH::Vec3::sMax(size, JPH::Vec3::sReplicate(0.01f)); // never a zero side
                JPH::MassProperties box;
                box.SetMassAndInertiaOfSolidBox(size, density);
                if (desc.massOverride > 0.0f)
                {
                    box.ScaleToMass(desc.massOverride);
                }
                settings.mOverrideMassProperties =
                    JPH::EOverrideMassProperties::MassAndInertiaProvided;
                settings.mMassPropertiesOverride = box;
                LOG_WARNING(u8"Physics",
                            u8"dynamic body: its convex shape derives no mass (zero volume); "
                            u8"using its bounds as a solid box ({} kg)",
                            box.mMass);
            }
            else if (desc.massOverride > 0.0f)
            {
                // Inertia stays density-derived; only the scalar mass is overridden.
                settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                settings.mMassPropertiesOverride.mMass = desc.massOverride;
            }
        }

        JPH::BodyInterface& bodies = m_impl->system->GetBodyInterface();
        const JPH::BodyID id = bodies.CreateAndAddBody(
            settings, motionKind == MotionKind::Static ? JPH::EActivation::DontActivate
                                                       : JPH::EActivation::Activate);
        if (id.IsInvalid() && !m_impl->saidBodyLimit &&
            m_impl->system->GetNumBodies() >= m_impl->maxBodies)
        {
            LOG_ERROR(u8"Physics",
                      u8"the world holds its most bodies ({}, PhysicsWorldSettings::maxBodies): "
                      u8"no more are made",
                      m_impl->maxBodies);
            m_impl->saidBodyLimit = true;
        }
        return FromJph(id);
    }

    void PhysicsWorld::DestroyBody(BodyId id)
    {
        if (!id.IsValid())
        {
            return;
        }
        JPH::BodyInterface& bodies = m_impl->system->GetBodyInterface();
        const JPH::BodyID jolt = ToJph(id);
        bodies.RemoveBody(jolt);
        bodies.DestroyBody(jolt);
    }

    usize PhysicsWorld::BodyCount() const { return m_impl->system->GetNumBodies(); }

    f32 PhysicsWorld::BodyMass(BodyId id) const
    {
        if (!id.IsValid())
        {
            return 0.0f;
        }
        const JPH::BodyLockRead lock(m_impl->system->GetBodyLockInterface(), ToJph(id));
        if (!lock.Succeeded())
        {
            return 0.0f;
        }
        const JPH::Body& body = lock.GetBody();
        if (!body.IsDynamic())
        {
            return 0.0f;
        }
        const f32 inverseMass = body.GetMotionProperties()->GetInverseMass();
        return inverseMass > 0.0f ? 1.0f / inverseMass : 0.0f;
    }

    void PhysicsWorld::Step(f32 deltaTime, i32 collisionSteps)
    {
        const JPH::EPhysicsUpdateError errors = m_impl->system->Update(
            deltaTime, collisionSteps, m_impl->tempAllocator.Get(), m_impl->jobSystem);
        // A cache that ran out drops contacts for the step: bodies pass through each other.
        const u32 fresh = static_cast<u32>(errors) & ~m_impl->saidUpdateErrors;
        if (fresh != 0)
        {
            m_impl->saidUpdateErrors |= fresh;
            const auto has = [fresh](JPH::EPhysicsUpdateError e)
            { return (fresh & static_cast<u32>(e)) != 0; };
            if (has(JPH::EPhysicsUpdateError::BodyPairCacheFull))
            {
                LOG_ERROR(u8"Physics", u8"too many touching body pairs this step "
                                       u8"(PhysicsWorldSettings::maxBodyPairs): some contacts were dropped");
            }
            if (has(JPH::EPhysicsUpdateError::ContactConstraintsFull))
            {
                LOG_ERROR(u8"Physics", u8"too many contacts this step "
                                       u8"(PhysicsWorldSettings::maxContactConstraints): some were dropped");
            }
            if (has(JPH::EPhysicsUpdateError::ManifoldCacheFull))
            {
                LOG_ERROR(u8"Physics", u8"the contact cache ran out this step: some contacts were dropped");
            }
        }
        m_impl->contacts.FinishStep();
    }

    void PhysicsWorld::GetBodyTransform(BodyId id, Float3& outPosition,
                                        Quaternion& outRotation) const
    {
        const JPH::BodyID jolt = ToJph(id);
        JPH::RVec3 position;
        JPH::Quat rotation;
        m_impl->system->GetBodyInterface().GetPositionAndRotation(jolt, position, rotation);
        outPosition = FromJph(position);
        outRotation = FromJph(rotation);
    }

    bool PhysicsWorld::IsBodyActive(BodyId id) const
    {
        return m_impl->system->GetBodyInterface().IsActive(ToJph(id));
    }

    void PhysicsWorld::SetBodyTransform(BodyId id, Float3 position, Quaternion rotation)
    {
        m_impl->system->GetBodyInterface().SetPositionAndRotation(
            ToJph(id), ToJph(position), ToJph(rotation), JPH::EActivation::Activate);
    }

    void PhysicsWorld::MoveKinematic(BodyId id, Float3 position, Quaternion rotation, f32 deltaTime)
    {
        // Jolt moves a static body through null motion properties: a kinematic asked over a
        // static-only shape is static here, and moving it crashed.
        if (MotionOf(id) != MotionKind::Kinematic)
        {
            return;
        }
        m_impl->system->GetBodyInterface().MoveKinematic(ToJph(id), ToJph(position),
                                                         ToJph(rotation), deltaTime);
    }

    MotionKind PhysicsWorld::MotionOf(BodyId id) const
    {
        const JPH::BodyID body = ToJph(id);
        if (!id.IsValid() || !m_impl->system->GetBodyInterface().IsAdded(body))
        {
            return MotionKind::Static;
        }
        switch (m_impl->system->GetBodyInterface().GetMotionType(body))
        {
        case JPH::EMotionType::Kinematic:
            return MotionKind::Kinematic;
        case JPH::EMotionType::Dynamic:
            return MotionKind::Dynamic;
        case JPH::EMotionType::Static:
        default:
            return MotionKind::Static;
        }
    }

    void PhysicsWorld::SetLinearVelocity(BodyId id, Float3 velocity)
    {
        m_impl->system->GetBodyInterface().SetLinearVelocity(ToJph(id),
                                                             ToJph(velocity));
    }

    Float3 PhysicsWorld::LinearVelocity(BodyId id) const
    {
        return FromJph(m_impl->system->GetBodyInterface().GetLinearVelocity(ToJph(id)));
    }

    void PhysicsWorld::AddImpulse(BodyId id, Float3 impulse)
    {
        m_impl->system->GetBodyInterface().AddImpulse(ToJph(id), ToJph(impulse));
    }

    void PhysicsWorld::AddForce(BodyId id, Float3 force)
    {
        m_impl->system->GetBodyInterface().AddForce(ToJph(id), ToJph(force),
                                                    JPH::EActivation::Activate);
    }

    bool PhysicsWorld::IsActive(BodyId id) const
    {
        return m_impl->system->GetBodyInterface().IsActive(ToJph(id));
    }

    u64 PhysicsWorld::UserData(BodyId id) const
    {
        return m_impl->system->GetBodyInterface().GetUserData(ToJph(id));
    }

    bool PhysicsWorld::RayCast(Float3 from, Float3 direction, f32 maxDistance, RayHit& out,
                               u32 groupMask, bool skipTriggers, Optional<u64> ignoreUserData) const
    {
        const JPH::RRayCast ray{ToJph(from), ToJph(direction) * maxDistance};
        // Convex shapes hollow and back faces ignored: a ray from inside a body leaves it unseen,
        // and hits from outside are as before.
        JPH::RayCastSettings settings;
        settings.mTreatConvexAsSolid = false;
        JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
        const GroupMaskFilter filter(groupMask);
        QueryBodyFilter bodies;
        bodies.skipTriggers = skipTriggers;
        bodies.ignoreUserData = ignoreUserData;
        m_impl->system->GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, filter, bodies);
        if (!collector.HadHit())
        {
            return false;
        }
        const JPH::RayCastResult& hit = collector.mHit;
        out.body = FromJph(hit.mBodyID);
        out.fraction = hit.mFraction;
        out.position = Float3{from.x + direction.x * maxDistance * hit.mFraction,
                              from.y + direction.y * maxDistance * hit.mFraction,
                              from.z + direction.z * maxDistance * hit.mFraction};
        out.userData = UserData(out.body);
        out.surface = 0;
        JPH::BodyLockRead lock(m_impl->system->GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            out.normal = FromJph(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2,
                                                                 ray.GetPointOnRay(hit.mFraction)));
            JPH::SubShapeID remainder;
            const JPH::Shape* leaf = body.GetShape()->GetLeafShape(hit.mSubShapeID2, remainder);
            if (leaf != nullptr && leaf->GetSubType() == JPH::EShapeSubType::Mesh)
            {
                out.surface =
                    static_cast<const JPH::MeshShape*>(leaf)->GetTriangleUserData(remainder);
            }
        }
        return true;
    }

    void PhysicsWorld::QueryPoint(Float3 point, Array<BodyId>& out, u32 groupMask) const
    {
        out.Clear(); // fill semantics, like ShapeOverlap: a reused array never mixes queries
        JPH::AllHitCollisionCollector<JPH::CollidePointCollector> collector;
        const GroupMaskFilter filter(groupMask);
        m_impl->system->GetNarrowPhaseQuery().CollidePoint(ToJph(point), collector, {}, filter);
        for (const JPH::CollidePointResult& result : collector.mHits)
        {
            out.PushBack(FromJph(result.mBodyID));
        }
    }

    void PhysicsWorld::ShapeOverlap(const QueryShape& shape, Float3 position, Quaternion rotation,
                                    Array<BodyId>& out, u32 groupMask) const
    {
        out.Clear(); // fill semantics: a reused array never mixes results across queries
        (void)WithQueryShape(
            shape,
            [&](const JPH::Shape& js)
            {
                const JPH::RMat44 com =
                    JPH::RMat44::sRotationTranslation(ToJph(rotation), ToJph(position));
                const JPH::CollideShapeSettings settings;
                JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
                const GroupMaskFilter filter(groupMask);
                m_impl->system->GetNarrowPhaseQuery().CollideShape(
                    &js, JPH::Vec3::sReplicate(1.0f), com, settings, JPH::RVec3::sZero(), collector,
                    {}, filter);
                // A compound or multi-shape body can report several sub-shape hits; report each body once.
                for (const JPH::CollideShapeResult& r : collector.mHits)
                {
                    const BodyId id = FromJph(r.mBodyID2);
                    bool seen = false;
                    for (const BodyId& existing : out)
                    {
                        if (existing == id)
                        {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen)
                    {
                        out.PushBack(id);
                    }
                }
            });
    }

    bool PhysicsWorld::ShapeCast(const QueryShape& shape, Float3 from, Quaternion rotation,
                                 Float3 direction, f32 maxDistance, RayHit& out, u32 groupMask,
                                 Optional<u64> ignoreUserData) const
    {
        bool hitAny = false;
        (void)WithQueryShape(
            shape,
            [&](const JPH::Shape& js)
            {
                const JPH::RMat44 start =
                    JPH::RMat44::sRotationTranslation(ToJph(rotation), ToJph(from));
                const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(
                    &js, JPH::Vec3::sReplicate(1.0f), start, ToJph(direction) * maxDistance);
                const JPH::ShapeCastSettings settings;
                JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
                const GroupMaskFilter filter(groupMask);
                // The bodies the shape overlaps where it starts are passed over, as a ray leaves
                // the body it starts in.
                JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> overlapping;
                m_impl->system->GetNarrowPhaseQuery().CollideShape(
                    &js, JPH::Vec3::sReplicate(1.0f), start, JPH::CollideShapeSettings{},
                    JPH::RVec3::sZero(), overlapping, {}, filter);
                Array<JPH::BodyID> startsInside;
                for (const JPH::CollideShapeResult& r : overlapping.mHits)
                {
                    if (!Holds(startsInside, r.mBodyID2))
                    {
                        startsInside.PushBack(r.mBodyID2);
                    }
                }
                QueryBodyFilter bodies;
                bodies.ignoreUserData = ignoreUserData;
                bodies.startsInside = &startsInside;
                m_impl->system->GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(),
                                                                collector, {}, filter, bodies);
                if (!collector.HadHit())
                {
                    return;
                }
                const JPH::ShapeCastResult& hit = collector.mHit;
                out.body = FromJph(hit.mBodyID2);
                out.fraction = hit.mFraction;
                out.position = FromJph(hit.mContactPointOn2);
                // mPenetrationAxis points from the query shape into the hit body; the outward
                // surface normal is its negation. Guard the (rare) zero-penetration touch.
                out.normal = hit.mPenetrationAxis.IsNearZero()
                                 ? Float3{0, 0, 0}
                                 : FromJph(-hit.mPenetrationAxis.Normalized());
                out.userData = UserData(out.body);
                out.surface = 0;
                hitAny = true;
            });
        return hitAny;
    }

    void PhysicsWorld::DrainContacts(Array<ContactEvent>& out)
    {
        ScopedLock lock(m_impl->contacts.mutex);
        for (ContactEvent& e : m_impl->contacts.events)
        {
            out.PushBack(e);
        }
        m_impl->contacts.events.Clear();
    }

    // ---- character controllers ----

    CharacterId PhysicsWorld::CreateCharacter(const CharacterDesc& desc)
    {
        JPH::CharacterVirtualSettings settings;
        settings.mShape = new JPH::CapsuleShape(desc.capsuleHalfHeight, desc.capsuleRadius);
        // Support only on the bottom sphere: standing on a ledge edge at waist height
        // must not count as grounded.
        settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -desc.capsuleHalfHeight);
        settings.mMaxSlopeAngle = JPH::DegreesToRadians(desc.maxSlopeDegrees);
        settings.mMass = desc.mass;
        settings.mMaxStrength = desc.maxStrength;
        // An inner body of the same capsule makes the character part of the world: raycasts,
        // overlaps and sweeps find it (with its user word), and dynamic bodies collide with it.
        // The character itself never collides with its own inner body.
        settings.mInnerBodyShape = settings.mShape;
        settings.mInnerBodyLayer = static_cast<JPH::ObjectLayer>(layers::kCharacter << 8);
        JPH::Ref<JPH::CharacterVirtual> character =
            new JPH::CharacterVirtual(&settings, ToJph(desc.position), JPH::Quat::sIdentity(),
                                      desc.userData, m_impl->system.Get());
        character->SetCharacterVsCharacterCollision(&m_impl->characterCollision);
        m_impl->characterCollision.Add(character.GetPtr());
        // Keep the step settings per character (one value for the world would also work,
        // but they are authored per character).
        character->SetUserData(desc.userData);

        const CharacterId id =
            m_impl->characters.Allocate(Impl::CharacterSlot{character, Float2{desc.stepUp, desc.stepDown}, {}});
        if (!id.IsValid())
        {
            m_impl->characterCollision.Remove(character.GetPtr());
        }
        return id;
    }

    void PhysicsWorld::DestroyCharacter(CharacterId id)
    {
        Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return;
        }
        m_impl->characterCollision.Remove(slot->character.GetPtr());
        (void)m_impl->characters.Free(id); // the CharacterVirtual removes its inner body
    }

    void PhysicsWorld::SetCharacterVelocity(CharacterId id, Float3 velocity)
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return;
        }
        slot->character->SetLinearVelocity(ToJph(velocity));
    }

    Float3 PhysicsWorld::CharacterVelocity(CharacterId id) const
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return Float3{0, 0, 0};
        }
        return FromJph(slot->character->GetLinearVelocity());
    }

    void PhysicsWorld::SetCharacterStrength(CharacterId id, f32 strength)
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return;
        }
        slot->character->SetMaxStrength(strength);
    }

    void PhysicsWorld::UpdateCharacter(CharacterId id, f32 deltaTime)
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return;
        }
        JPH::CharacterVirtual& character = *slot->character;
        const Float2 steps = slot->steps;
        JPH::CharacterVirtual::ExtendedUpdateSettings update;
        update.mWalkStairsStepUp = JPH::Vec3(0.0f, steps.x, 0.0f);
        update.mStickToFloorStepDown = JPH::Vec3(0.0f, -steps.y, 0.0f);
        // What a dynamic body meets, less the characters' inner bodies: other characters are met
        // through the character-vs-character check, which sees where they are now.
        const JPH::DefaultObjectLayerFilter asDynamic =
            m_impl->system->GetDefaultLayerFilter(layers::From(PhysicsLayer::Dynamic, 0));
        const CharacterSweepFilter sweep(asDynamic);
        character.ExtendedUpdate(
            deltaTime, m_impl->system->GetGravity(), update,
            m_impl->system->GetDefaultBroadPhaseLayerFilter(layers::From(PhysicsLayer::Dynamic, 0)),
            sweep, {}, {}, *m_impl->tempAllocator);
        SenseTriggers(id);
    }

    void PhysicsWorld::SenseTriggers(CharacterId id)
    {
        Impl::CharacterSlot& slot = *m_impl->characters.Get(id); // UpdateCharacter checked it
        JPH::CharacterVirtual& character = *slot.character;
        // The triggers the capsule overlaps where the sweep left it (each body once).
        const JPH::CollideShapeSettings settings;
        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
        const SensorBodyFilter sensorsOnly;
        m_impl->system->GetNarrowPhaseQuery().CollideShape(
            character.GetShape(), JPH::Vec3::sReplicate(1.0f), character.GetCenterOfMassTransform(), settings,
            JPH::RVec3::sZero(), collector, {}, {}, sensorsOnly);
        Array<JPH::BodyID> inside;
        for (const JPH::CollideShapeResult& r : collector.mHits)
        {
            if (!Holds(inside, r.mBodyID2))
            {
                inside.PushBack(r.mBodyID2);
            }
        }
        // Entered and left since the last sweep, as the listener reports a body's: the trigger on
        // side A, the character (its user word; it has no body) on side B, at the character.
        Array<JPH::BodyID>& before = slot.sensors;
        const Float3 at = FromJph(JPH::Vec3(character.GetPosition()));
        const auto raise = [&](ContactKind kind, JPH::BodyID sensor)
        {
            ContactEvent e;
            e.kind = kind;
            e.bodyA = FromJph(sensor);
            e.userA = m_impl->system->GetBodyInterface().GetUserData(sensor);
            e.userB = character.GetUserData();
            e.point = at;
            ScopedLock lock(m_impl->contacts.mutex);
            m_impl->contacts.events.PushBack(e);
        };
        for (JPH::BodyID sensor : inside)
        {
            if (!Holds(before, sensor))
            {
                raise(ContactKind::TriggerEnter, sensor);
            }
        }
        for (JPH::BodyID sensor : before)
        {
            if (!Holds(inside, sensor))
            {
                raise(ContactKind::TriggerExit, sensor);
            }
        }
        before = Move(inside);
    }

    Float3 PhysicsWorld::CharacterPosition(CharacterId id) const
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return Float3{0, 0, 0};
        }
        return FromJph(slot->character->GetPosition());
    }

    void PhysicsWorld::SetCharacterPosition(CharacterId id, Float3 position)
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return;
        }
        slot->character->SetPosition(ToJph(position));
    }

    Float3 PhysicsWorld::CharacterGroundNormal(CharacterId id) const
    {
        const Float3 up{0.0f, 1.0f, 0.0f};
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return up;
        }
        const JPH::CharacterVirtual& character = *slot->character;
        if (character.GetGroundState() == JPH::CharacterBase::EGroundState::InAir)
        {
            return up;
        }
        const JPH::Vec3 normal = character.GetGroundNormal();
        // Jolt leaves a zero normal when nothing supports the character.
        return normal.LengthSq() > 1.0e-6f ? FromJph(normal.Normalized()) : up;
    }

    CharacterGround PhysicsWorld::GetCharacterGround(CharacterId id) const
    {
        const Impl::CharacterSlot* slot = m_impl->characters.Get(id);
        if (slot == nullptr)
        {
            return CharacterGround::InAir;
        }
        switch (slot->character->GetGroundState())
        {
        case JPH::CharacterBase::EGroundState::OnGround:
            return CharacterGround::OnGround;
        case JPH::CharacterBase::EGroundState::OnSteepGround:
            return CharacterGround::OnSteepGround;
        case JPH::CharacterBase::EGroundState::NotSupported:
            return CharacterGround::NotSupported;
        case JPH::CharacterBase::EGroundState::InAir:
            break;
        }
        return CharacterGround::InAir;
    }

    // ---- joints ----

    JointId PhysicsWorld::CreateJoint(const JointDesc& desc)
    {
        if (!desc.bodyA.IsValid())
        {
            return JointId{};
        }
        // Main-thread creation outside Step (same threading contract as CreateBody).
        const JPH::BodyLockInterfaceNoLock& bodies = m_impl->system->GetBodyLockInterfaceNoLock();
        JPH::Body* a = bodies.TryGetBody(ToJph(desc.bodyA));
        JPH::Body* b = desc.bodyB.IsValid() ? bodies.TryGetBody(ToJph(desc.bodyB))
                                            : &JPH::Body::sFixedToWorld;
        if (a == nullptr || b == nullptr)
        {
            return JointId{};
        }

        const JPH::RVec3 anchor = ToJph(desc.anchor);
        const JPH::Vec3 axis = ToJph(desc.axis).NormalizedOr(JPH::Vec3::sAxisY());
        const bool limited = desc.limitMin <= desc.limitMax;
        JPH::Ref<JPH::Constraint> joint;
        switch (desc.kind)
        {
        case JointKind::Fixed:
        {
            JPH::FixedConstraintSettings settings;
            settings.mSpace = JPH::EConstraintSpace::WorldSpace;
            settings.mAutoDetectPoint = true;
            joint = settings.Create(*a, *b);
            break;
        }
        case JointKind::Point:
        {
            JPH::PointConstraintSettings settings;
            settings.mSpace = JPH::EConstraintSpace::WorldSpace;
            settings.mPoint1 = anchor;
            settings.mPoint2 = anchor;
            joint = settings.Create(*a, *b);
            break;
        }
        case JointKind::Hinge:
        {
            JPH::HingeConstraintSettings settings;
            settings.mSpace = JPH::EConstraintSpace::WorldSpace;
            settings.mPoint1 = settings.mPoint2 = anchor;
            settings.mHingeAxis1 = settings.mHingeAxis2 = axis;
            settings.mNormalAxis1 = settings.mNormalAxis2 = axis.GetNormalizedPerpendicular();
            if (limited)
            {
                settings.mLimitsMin = desc.limitMin;
                settings.mLimitsMax = desc.limitMax;
            }
            settings.mMotorSettings.SetTorqueLimit(desc.motorLimit);
            joint = settings.Create(*a, *b);
            if (desc.motorEnabled)
            {
                auto* hinge = static_cast<JPH::HingeConstraint*>(joint.GetPtr());
                hinge->SetTargetAngularVelocity(desc.motorTargetVelocity);
                hinge->SetMotorState(JPH::EMotorState::Velocity);
            }
            break;
        }
        case JointKind::Slider:
        {
            JPH::SliderConstraintSettings settings;
            settings.mSpace = JPH::EConstraintSpace::WorldSpace;
            settings.mAutoDetectPoint = true;
            settings.SetSliderAxis(axis);
            if (limited)
            {
                settings.mLimitsMin = desc.limitMin;
                settings.mLimitsMax = desc.limitMax;
            }
            settings.mMotorSettings.SetForceLimit(desc.motorLimit);
            joint = settings.Create(*a, *b);
            if (desc.motorEnabled)
            {
                auto* slider = static_cast<JPH::SliderConstraint*>(joint.GetPtr());
                slider->SetTargetVelocity(desc.motorTargetVelocity);
                slider->SetMotorState(JPH::EMotorState::Velocity);
            }
            break;
        }
        case JointKind::Distance:
        {
            JPH::DistanceConstraintSettings settings;
            settings.mSpace = JPH::EConstraintSpace::WorldSpace;
            // Rope semantics: from each body's center (world-attached: from `anchor`).
            settings.mPoint1 = a->GetCenterOfMassPosition();
            settings.mPoint2 = desc.bodyB.IsValid() ? b->GetCenterOfMassPosition() : anchor;
            settings.mMinDistance = desc.minDistance;
            settings.mMaxDistance = desc.maxDistance;
            joint = settings.Create(*a, *b);
            break;
        }
        }
        if (joint == nullptr)
        {
            return JointId{};
        }
        m_impl->system->AddConstraint(joint.GetPtr());

        const JPH::BodyID idA = ToJph(desc.bodyA);
        const JPH::BodyID idB = desc.bodyB.IsValid() ? ToJph(desc.bodyB) : JPH::BodyID();
        const JointId id = m_impl->joints.Allocate(Impl::JointSlot{joint, idA, idB});
        if (!id.IsValid())
        {
            m_impl->system->RemoveConstraint(joint.GetPtr());
        }
        return id;
    }

    void PhysicsWorld::DestroyJoint(JointId id)
    {
        Impl::JointSlot* held = m_impl->joints.Get(id);
        if (held == nullptr)
        {
            return;
        }
        Impl::JointSlot& slot = *held;
        // Wake the connected bodies: a body held asleep by the joint must respond to gravity
        // again once released (RemoveConstraint alone leaves it sleeping). Wake them by ID through
        // the body manager, never through the constraint's Body pointers, which dangle if a
        // connected body was destroyed before the joint (IsAdded rejects dead IDs and
        // GetMotionType goes through the manager, so both are safe on any ID).
        JPH::BodyInterface& bodies = m_impl->system->GetBodyInterface();
        for (const JPH::BodyID bodyId : {slot.bodyA, slot.bodyB})
        {
            if (!bodyId.IsInvalid() && bodies.IsAdded(bodyId) &&
                bodies.GetMotionType(bodyId) != JPH::EMotionType::Static)
            {
                bodies.ActivateBody(bodyId);
            }
        }
        m_impl->system->RemoveConstraint(slot.joint.GetPtr());
        (void)m_impl->joints.Free(id);
    }

    bool PhysicsWorld::JointHolds(JointId id, BodyId body) const
    {
        const Impl::JointSlot* slot = m_impl->joints.Get(id);
        if (slot == nullptr || !body.IsValid())
        {
            return false;
        }
        const JPH::BodyID held = ToJph(body);
        return slot->bodyA == held || slot->bodyB == held;
    }

    void PhysicsWorld::SetJointMotor(JointId id, bool enabled, f32 targetVelocity)
    {
        const Impl::JointSlot* held = m_impl->joints.Get(id);
        if (held == nullptr)
        {
            return;
        }
        JPH::Constraint* joint = held->joint.GetPtr();
        if (joint->GetSubType() == JPH::EConstraintSubType::Hinge)
        {
            auto* hinge = static_cast<JPH::HingeConstraint*>(joint);
            hinge->SetTargetAngularVelocity(targetVelocity);
            hinge->SetMotorState(enabled ? JPH::EMotorState::Velocity : JPH::EMotorState::Off);
        }
        else if (joint->GetSubType() == JPH::EConstraintSubType::Slider)
        {
            auto* slider = static_cast<JPH::SliderConstraint*>(joint);
            slider->SetTargetVelocity(targetVelocity);
            slider->SetMotorState(enabled ? JPH::EMotorState::Velocity : JPH::EMotorState::Off);
        }
        else
        {
            return; // no motor on this joint kind
        }
        // A motor with real drive must keep its bodies awake: a body that slept while the target was
        // 0 (or before the motor was enabled) would otherwise ignore the constraint, so a live edit to
        // motorTargetVelocity would do nothing. Only force-wake when actually driving, so a settled or
        // zero motor can still sleep. (Hinge and Slider are TwoBodyConstraints; with no RTTI, cast by
        // GetSubType.) Wake by ID through the body manager (the slot's IDs), never through the
        // constraint's Body pointers: the subsystem syncs motors every fixed step, and those pointers
        // dangle once a connected body was destroyed before the joint (the same use-after-free
        // DestroyJoint guards against).
        if (enabled && targetVelocity != 0.0f)
        {
            const Impl::JointSlot& slot = *held;
            JPH::BodyInterface& bodies = m_impl->system->GetBodyInterface();
            for (const JPH::BodyID bodyId : {slot.bodyA, slot.bodyB})
            {
                if (!bodyId.IsInvalid() && bodies.IsAdded(bodyId) &&
                    bodies.GetMotionType(bodyId) != JPH::EMotionType::Static)
                {
                    bodies.ActivateBody(bodyId);
                }
            }
        }
    }
}
