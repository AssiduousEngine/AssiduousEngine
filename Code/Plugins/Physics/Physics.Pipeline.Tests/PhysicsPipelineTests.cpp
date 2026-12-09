// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Full collision pipeline: author a mesh in the source db, wrap it in a CollisionShapeAsset,
// cook it through the builder into an output db, load the CollisionShape product through the
// factory, and hand its geometry and cache to a live PhysicsWorld. The same for PhysicalMaterial.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include <initializer_list>

import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.resource;
import pipeline.core;
import foundation.geometry;
import geometry.pipeline;
import foundation.geometry.resource;
import foundation.physics;
import foundation.physics.jolt; // the Jolt backend
import foundation.physics.resource;
import physics.pipeline;

using namespace foundation::core;
using namespace pipeline;
using namespace foundation::resource;
using namespace foundation::physics;
namespace geometry = foundation::geometry;
namespace content = foundation::content;

namespace
{
    void RemoveTree(StringView dir)
    {
        Array<String> names;
        // Content DBs write flat files; remove the known files, then the dir.
        for (const utf8char* f : {u8"cube.rasset", u8"shape.rasset", u8"surface.rasset"})
        {
            String path(dir);
            path.Append(u8"/");
            path.Append(f);
            FileDelete(path.AsView());
        }
        RemoveDirectory(dir);
    }

    // A backend that cooks with Jolt's cook but names its cache as its own, counting the cooks.
    class CookingBackend final : public IPhysicsBackend
    {
    public:
        [[nodiscard]] StringView Id() const override { return u8"cooking"; }
        [[nodiscard]] PhysicsFeatures Features() const override { return PhysicsFeatures{}; }
        [[nodiscard]] UniquePtr<IPhysicsWorld> CreateWorld(const PhysicsWorldSettings&, IAllocator&) override { return {}; }
        [[nodiscard]] bool CookConvexHull(Span<const Float3> points, f32 tolerance, CookedShape& out) override
        {
            ++cooks;
            const bool ok = foundation::physics::CookConvexHull(points, out, tolerance);
            out.cacheBackend = String(Id());
            return ok;
        }
        [[nodiscard]] bool CookTriangleMesh(Span<const Float3> positions, Span<const u32> indices, Span<const u32> slots,
                                            CookedShape& out) override
        {
            ++cooks;
            const bool ok = foundation::physics::CookTriangleMesh(positions, indices, slots, out);
            out.cacheBackend = String(Id());
            return ok;
        }
        int cooks = 0;
    };
}

TEST_CASE("physics.pipeline: mesh -> CollisionShapeAsset cook -> CollisionShape -> live body")
{
    RegisterPhysicsResource();
    RegisterPhysicsAssets();
    pipeline::RegisterMeshAssets();
    RemoveTree(u8"scratch_physpipe_src_db");
    RemoveTree(u8"scratch_physpipe_out_db");

    foundation::vfs::NativeFileSystem srcMount(u8"scratch_physpipe_src_db", foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem outMount(u8"scratch_physpipe_out_db", foundation::core::DefaultAllocator());
    content::ContentDatabase srcDb(DefaultAllocator(), srcMount, BinarySerializerFactory(), u8".rasset");
    content::ContentDatabase outDb(DefaultAllocator(), outMount, BinarySerializerFactory(), u8".rasset");

    // Source mesh asset: a unit cube captured into a StaticMeshSource.
    auto* meshInstance =
        srcDb.RootGroup()->CreateInstance(u8"cube", pipeline::StaticMeshAsset::StaticType());
    {
        pipeline::StaticMeshAsset meshAsset;
        RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
        geometry::StaticMeshSource::FromMesh(*cube, meshAsset.source);
        REQUIRE(pipeline::WriteMeshAsset(*meshInstance, meshAsset).IsOk());
    }

    // Both cook kinds produce a loadable shape that simulates.
    for (const CollisionCookKind kind :
         {CollisionCookKind::ConvexHull, CollisionCookKind::TriangleMesh})
    {
        CollisionShapeAsset asset;
        asset.sourceMesh = meshInstance->Id();
        asset.cook = kind;

        // Dependencies: the mesh guid must be declared as a hash-chained read.
        RegisterJoltPhysicsBackend(DefaultAllocator()); // the backend the cook asks
    CollisionShapeAssetBuilder builder;
        pipeline::AssetBuildContext ctx{DefaultAllocator()};
        ctx.sources = &srcMount;
        ctx.db = &srcDb;
        pipeline::AssetDependencies deps;
        builder.ScanDependencies(asset, ctx, deps);
        REQUIRE(deps.reads.Size() == 1);
        CHECK(deps.reads[0] == meshInstance->Id());

        auto* outInstance =
            outDb.RootGroup()->GetInstance(u8"shape") != nullptr
                ? outDb.RootGroup()->GetInstance(u8"shape")
                : outDb.RootGroup()->CreateInstance(u8"shape", CollisionShapeSource::StaticType());
        ctx.output = outInstance;
        REQUIRE(builder.Build(asset, ctx).IsOk());

        // Runtime load through the factory.
        CollisionShapeFactory factory;
        ResourceManager manager(DefaultAllocator(), outDb);
        manager.AddFactory(&factory);
        Proxy<CollisionShape> shape = manager.Bind<CollisionShape>(outInstance->Id());
        REQUIRE(shape);
        CHECK(shape->geometry.convex == (kind == CollisionCookKind::ConvexHull));
        REQUIRE(!shape->geometry.points.IsEmpty());
        REQUIRE(!shape->geometry.indices.IsEmpty());
        CHECK(shape->geometry.indices.Size() % 3 == 0);
        CHECK(shape->cacheBackend.AsView() == StringView(kJoltBackendId));
        REQUIRE(!shape->CacheFor(StringView(kJoltBackendId)).IsEmpty());
        CHECK(shape->CacheFor(u8"another").IsEmpty()); // another backend's world builds from the geometry
        CHECK(shape->outline.Size() == shape->geometry.indices.Size());

        // The shape drives a real body, from its cache and from its geometry alone. Meshes must be
        // static; hulls may fall.
        const bool cacheModes[] = {true, false};
        for (const bool withCache : cacheModes)
        {
            CAPTURE(withCache);
            PhysicsWorld world(DefaultAllocator());
            BodyDesc desc;
            desc.motion =
                kind == CollisionCookKind::ConvexHull ? MotionKind::Dynamic : MotionKind::Static;
            desc.layer =
                desc.motion == MotionKind::Static ? PhysicsLayer::Static : PhysicsLayer::Dynamic;
            ShapeDesc sd;
            sd.kind = ShapeKind::Cooked;
            sd.geometry = ViewOf(shape->geometry);
            sd.cache = withCache ? shape->CacheFor(StringView(kJoltBackendId)) : Span<const byte>{};
            desc.shapes.PushBack(sd);
            CHECK(world.CreateBody(desc).IsValid());
        }
    }

    RemoveTree(u8"scratch_physpipe_src_db");
    RemoveTree(u8"scratch_physpipe_out_db");
}

// The editor cook resolves the mesh `reads` edge to the mesh's cooked product, a StaticMeshSource,
// not the source StaticMeshAsset, so the builder must cook from the product. Feed the guid a
// StaticMeshSource exactly as the db holds it after the mesh cooks and before the collision cook
// reads it.
TEST_CASE("physics.pipeline: collision cooks from the mesh PRODUCT (StaticMeshSource)")
{
    RegisterPhysicsResource();
    RegisterPhysicsAssets();
    GlobalTypeRegistry().Register(geometry::StaticMeshSource::StaticType());
    RegisterSerializable<geometry::StaticMeshSource>(); // product type for ReadObject
    RemoveTree(u8"scratch_physpipe_prod_db");
    RemoveTree(u8"scratch_physpipe_prodout_db");

    foundation::vfs::NativeFileSystem prodMount(u8"scratch_physpipe_prod_db", foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem outMount(u8"scratch_physpipe_prodout_db", foundation::core::DefaultAllocator());
    content::ContentDatabase prodDb(DefaultAllocator(), prodMount, BinarySerializerFactory(), u8".rasset");
    content::ContentDatabase outDb(DefaultAllocator(), outMount, BinarySerializerFactory(), u8".rasset");

    auto* meshInstance =
        prodDb.RootGroup()->CreateInstance(u8"cube", geometry::StaticMeshSource::StaticType());
    {
        geometry::StaticMeshSource meshSource;
        RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
        geometry::StaticMeshSource::FromMesh(*cube, meshSource);
        REQUIRE(meshInstance->WriteObject(meshSource).IsOk());
    }

    CollisionShapeAsset asset;
    asset.sourceMesh = meshInstance->Id();
    asset.cook = CollisionCookKind::ConvexHull;

    RegisterJoltPhysicsBackend(DefaultAllocator()); // the backend the cook asks
    CollisionShapeAssetBuilder builder;
    pipeline::AssetBuildContext ctx{DefaultAllocator()};
    ctx.sources = &prodMount;
    ctx.db = &prodDb;
    auto* outInstance =
        outDb.RootGroup()->CreateInstance(u8"shape", CollisionShapeSource::StaticType());
    ctx.output = outInstance;
    REQUIRE(builder.Build(asset, ctx).IsOk()); // a builder reading only the asset type fails here

    CollisionShapeFactory factory;
    ResourceManager manager(DefaultAllocator(), outDb);
    manager.AddFactory(&factory);
    Proxy<CollisionShape> shape = manager.Bind<CollisionShape>(outInstance->Id());
    REQUIRE(shape);
    CHECK(shape->geometry.convex);
    REQUIRE(!shape->geometry.points.IsEmpty());
    CHECK(shape->cacheBackend == String(StringView(kJoltBackendId)));

    // The project's backend cooks, and is in the cook key: another backend's cook recooks.
    PhysicsBackends& backends = PhysicsBackends::Get();
    const u64 joltKey = builder.EnvironmentHash();
    CHECK(joltKey != 0u);
    backends.Register(MakeUnique<CookingBackend>(DefaultAllocator()));
    auto* cooking = static_cast<CookingBackend*>(backends.Find(u8"cooking"));
    REQUIRE(backends.SetActive(u8"cooking"));
    CHECK(builder.EnvironmentHash() != joltKey);
    REQUIRE(builder.Build(asset, ctx).IsOk());
    CHECK(cooking->cooks == 1);
    REQUIRE(backends.SetActive(kJoltBackendId));
    CHECK(builder.EnvironmentHash() == joltKey);
    CHECK(backends.Unregister(u8"cooking"));

    RemoveTree(u8"scratch_physpipe_prod_db");
    RemoveTree(u8"scratch_physpipe_prodout_db");
}

TEST_CASE("physics.pipeline: PhysicalMaterialAsset cooks and loads")
{
    RegisterPhysicsResource();
    RegisterPhysicsAssets();
    RemoveTree(u8"scratch_physpipe_mat_db");

    foundation::vfs::NativeFileSystem outMount(u8"scratch_physpipe_mat_db", foundation::core::DefaultAllocator());
    content::ContentDatabase outDb(DefaultAllocator(), outMount, BinarySerializerFactory(), u8".rasset");
    auto* instance =
        outDb.RootGroup()->CreateInstance(u8"surface", PhysicalMaterialSource::StaticType());

    PhysicalMaterialAsset asset;
    asset.friction = 0.9f;
    asset.restitution = 0.25f;
    asset.density = 2500.0f;
    PhysicalMaterialAssetBuilder builder;
    pipeline::AssetBuildContext ctx{DefaultAllocator()};
    ctx.output = instance;
    REQUIRE(builder.Build(asset, ctx).IsOk());

    PhysicalMaterialFactory factory;
    ResourceManager manager(DefaultAllocator(), outDb);
    manager.AddFactory(&factory);
    Proxy<PhysicalMaterial> material = manager.Bind<PhysicalMaterial>(instance->Id());
    REQUIRE(material);
    CHECK(material->friction == doctest::Approx(0.9f));
    CHECK(material->restitution == doctest::Approx(0.25f));
    CHECK(material->density == doctest::Approx(2500.0f));

    RemoveTree(u8"scratch_physpipe_mat_db");
}
