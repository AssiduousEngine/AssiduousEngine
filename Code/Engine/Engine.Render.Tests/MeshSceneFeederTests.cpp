// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The mesh scene's feeder against extraction: a scene is changed every way its meshes change (a
// move, a parent's move, a write, a reflected write, a read-in, a component added or removed, an
// entity destroyed, an ancestor hidden, a reparent under a hidden parent, a mesh shown and hidden,
// a mesh resolved late, a fade, a shadow turned off), and after each the mesh scene is compared with a fresh extraction
// of the same scene: every drawn mesh's object, at the same sphere and world, with the same mesh,
// material, category, colour and shadow casting, and nothing more visible.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.resource;
import foundation.scene;
import foundation.geometry;
import foundation.geometry.resource;
import foundation.materials;
import foundation.render;
import engine.render;

using namespace foundation::core;
using namespace engine::render;
using namespace foundation::render;
namespace scene = foundation::scene;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;

namespace
{
    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-4f; }

    struct World
    {
        scene::Scene scene{DefaultAllocator(), u8"feeder"};
        MeshComponentManager* meshes = scene.AddSystem<MeshComponentManager>();
        MeshScene retained{DefaultAllocator()};
        MeshSceneFeeder feeder{DefaultAllocator(), scene, retained};
        RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
        RefPtr<geometry::StaticMesh> tall = geometry::Primitives::Cube(DefaultAllocator(), 3.0f);
        RefPtr<materials::Material> lit = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
        RefPtr<materials::Material> other = materials::MaterialBuilder(u8"other").Shader(u8"forward").Build();
        Array<scene::EntityHandle> entities;

        scene::EntityHandle Mesh(Float3 at, geometry::StaticMesh* mesh, scene::EntityHandle parent = scene::EntityHandle::Invalid())
        {
            const scene::EntityHandle e = scene.CreateEntity();
            scene.SetLocalPosition(e, at);
            if (parent.IsAssigned())
                scene.SetParent(e, parent);
            MeshComponent& m = meshes->Add(e);
            m.mesh = RefPtr<geometry::StaticMesh>(mesh);
            m.SetMaterial(lit);
            entities.PushBack(e);
            return e;
        }

        // A frame's sync, then the comparison with a fresh extraction.
        void Check(const char* step)
        {
            CAPTURE(step);
            scene.UpdateTransforms();
            feeder.Sync();
            ExtractedScene snapshot{DefaultAllocator()};
            ExtractSceneInto(scene, snapshot);
            String first;
            CHECK(feeder.Compare(snapshot, &first) == 0u); // the Debug check agrees
            CAPTURE(first);
            u32 drawn = 0;
            for (RenderData* data : snapshot.Items())
            {
                if (data == nullptr || data->kind != RenderDataKind::Mesh)
                    continue;
                const auto& item = *static_cast<const MeshRenderData*>(data);
                if (item.multiMesh)
                    continue;
                ++drawn;
                scene::EntityHandle entity = scene::EntityHandle::Invalid();
                for (const scene::EntityHandle e : entities)
                    if (scene.IsValid(e) && PackEntity(e) == item.entityId)
                        entity = e;
                REQUIRE(entity.IsAssigned());
                const MeshObjectHandle object = feeder.ObjectOf(entity);
                REQUIRE(retained.IsValid(object));
                const Float4 sphere = retained.Spheres()[object.index];
                CHECK(Near(sphere.x, item.worldCenter.x));
                CHECK(Near(sphere.y, item.worldCenter.y));
                CHECK(Near(sphere.z, item.worldCenter.z));
                CHECK(Near(sphere.w, item.worldRadius));
                const MeshBatchView batch = retained.Batch(retained.BatchOf(object));
                CHECK(batch.mesh == item.mesh);
                REQUIRE_FALSE(batch.materials.IsEmpty());
                CHECK(batch.materials[0].Get() == item.material);
                CHECK(batch.category == item.category);
                const GpuInstance& record = retained.Records()[retained.SlotOf(object)];
                CHECK(Near(record.world.m[3][0], item.world.m[3][0]));
                CHECK(Near(record.world.m[3][1], item.world.m[3][1]));
                CHECK(Near(record.tint.r, item.color.r));
                CHECK(Near(record.tint.g, item.color.g));
                CHECK((retained.Casters()[object.index] != 0u) == item.castShadows);
            }
            // Nothing more visible than extraction draws.
            u32 visible = 0;
            for (const Float4& sphere : retained.Spheres())
                visible += sphere.w >= 0.0f ? 1u : 0u;
            CHECK(visible == drawn);
        }
    };
}

TEST_CASE("mesh scene feeder: the retained scene matches a fresh extraction after every kind of change")
{
    World w;
    const scene::EntityHandle parent = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
    const scene::EntityHandle child = w.Mesh(Float3{2, 0, 0}, w.cube.Get(), parent);
    const scene::EntityHandle loose = w.Mesh(Float3{-4, 1, 0}, w.tall.Get());
    w.Check("the first sync adds every mesh");
    CHECK(w.retained.ObjectCount() == 3u);
    CHECK(w.retained.BatchCount() == 2u); // two meshes, one material

    w.scene.SetLocalPosition(loose, Float3{-6, 2, 1});
    w.Check("a move");
    w.scene.SetLocalPosition(parent, Float3{0, 3, 0});
    w.Check("a parent's move carries its child");

    w.meshes->Edit(child)->color = Color{0.2f, 0.4f, 0.8f, 1.0f};
    w.Check("a write");
    w.meshes->Edit(loose)->SetMaterial(w.other);
    w.Check("a material write moves batch");
    {
        const Instance instance = w.meshes->EditComponentInstance(parent);
        static_cast<MeshComponent*>(instance.Pointer())->color = Color{1.0f, 0.5f, 0.25f, 1.0f};
    }
    w.Check("a reflected write (the inspector's)");
    w.meshes->Edit(child)->SetMaterialProperty(0, u8"BaseColor", Float4{1, 0, 0, 1}, sizeof(Float4));
    w.Check("a property of its own");
    {
        const MeshObjectHandle object = w.feeder.ObjectOf(child);
        const MeshObjectDescription& kept = w.retained.Description(object.index);
        REQUIRE(kept.overrides.Size() == 1u);
        CHECK(kept.overrides[0].value.x == doctest::Approx(1.0f));
        CHECK(kept.overrideVersion == w.meshes->Get(child)->materialOverrideVersion);
        CHECK(kept.scene == w.scene.Serial());
        CHECK(w.retained.Batch(w.retained.BatchOf(object)).alone);
    }
    (void)w.meshes->Edit(child)->ClearMaterialProperty(0, u8"BaseColor");
    w.Check("and back to the material's");
    CHECK_FALSE(w.retained.Batch(w.retained.BatchOf(w.feeder.ObjectOf(child))).alone);
    w.meshes->Edit(parent)->fade = 0.5f;
    w.Check("a fade puts it in the masked category");
    w.meshes->Edit(loose)->castShadows = false;
    w.Check("a shadow turned off takes it out of the casters");
    w.meshes->Edit(loose)->castShadows = true;
    w.Check("and back on");

    w.scene.SetActive(parent, false);
    w.Check("an ancestor hidden hides its subtree");
    w.scene.SetActive(parent, true);
    w.Check("and shown again");
    w.meshes->Edit(loose)->visible = false;
    w.Check("a mesh hidden");
    w.meshes->Edit(loose)->visible = true;
    w.Check("and shown");

    const scene::EntityHandle hider = w.scene.CreateEntity();
    w.scene.SetActive(hider, false);
    w.scene.SetParent(loose, hider);
    w.Check("a reparent under a hidden parent");
    w.scene.SetParent(loose, scene::EntityHandle::Invalid());
    w.Check("and out from under it");

    w.meshes->Remove(child);
    w.Check("a component removed");
    const scene::EntityHandle late = w.scene.CreateEntity();
    w.entities.PushBack(late);
    (void)w.meshes->Add(late); // no mesh yet: extraction draws nothing for it
    w.Check("a mesh not resolved");
    w.meshes->Edit(late)->mesh = w.cube;
    w.meshes->Edit(late)->SetMaterial(w.lit);
    w.Check("resolved late");
    w.scene.DestroyEntity(parent);
    w.Check("an entity destroyed");
    const scene::EntityHandle fresh = w.Mesh(Float3{5, 5, 5}, w.tall.Get());
    (void)fresh;
    w.Check("a mesh added after the first sync");
}

TEST_CASE("mesh scene feeder: a scene at rest sends nothing")
{
    World w;
    for (u32 i = 0; i < 50; ++i)
        (void)w.Mesh(Float3{static_cast<f32>(i), 0, 0}, w.cube.Get());
    w.Check("the first sync");
    w.retained.BeginFrame();
    w.Check("a frame at rest");
    CHECK(w.retained.ChangedSlots().IsEmpty());
}

namespace
{
    // Poses one mesh with fixed palettes, as an animator would, until told to stop.
    class FeederPose final : public scene::SceneSystem, public scene::ISkinningPaletteSource
    {
    public:
        scene::EntityHandle mesh = scene::EntityHandle::Invalid();
        Float4x4 current[1] = {Float4x4::Translation(Float3{0, 1, 0})};
        Float4x4 previous[1] = {Float4x4::Identity()};
        [[nodiscard]] scene::ISkinningPaletteSource* AsSkinningPaletteSource() noexcept override { return this; }
        [[nodiscard]] u64 PosedVersion() const noexcept override
        {
            return (static_cast<u64>(mesh.index) << 32) ^ static_cast<u64>(mesh.generation); // which mesh it poses
        }
        [[nodiscard]] bool SkinningPaletteOf(scene::EntityHandle entity, scene::SkinningPalette& out) override
        {
            if (entity != mesh)
                return false;
            out.current = current;
            out.previous = previous;
            out.boneCount = 1;
            return true;
        }
    };
}

TEST_CASE("mesh scene feeder: a skinned mesh is posed each frame with its animator's palettes, and unposed when it stops")
{
    World w;
    FeederPose* posing = w.scene.AddSystem<FeederPose>();
    const scene::EntityHandle still = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
    const scene::EntityHandle walker = w.Mesh(Float3{3, 0, 0}, w.cube.Get());
    posing->mesh = walker;
    w.scene.UpdateTransforms();
    w.feeder.Sync();

    const MeshObjectHandle object = w.feeder.ObjectOf(walker);
    REQUIRE(w.retained.IsValid(object));
    CHECK(w.retained.Batch(w.retained.BatchOf(object)).skinned);
    CHECK(w.retained.Pose(object.index).current == posing->current);
    CHECK(w.retained.Pose(object.index).previous == posing->previous);
    CHECK(w.retained.Pose(object.index).boneCount == 1u);
    REQUIRE(w.retained.Posed().Size() == 1u);
    CHECK(w.retained.Posed()[0] == object.index);
    CHECK(w.retained.Pose(w.feeder.ObjectOf(still).index).current == nullptr);

    // A scene not simulating keeps no previous pose (motion would shimmer under TAA), as extraction.
    w.scene.SetSimulationEnabled(false);
    w.feeder.Sync();
    CHECK(w.retained.Pose(object.index).current == posing->current);
    CHECK(w.retained.Pose(object.index).previous == nullptr);
    w.scene.SetSimulationEnabled(true);
    w.feeder.Sync();
    CHECK(w.retained.Pose(object.index).previous == posing->previous);

    // The animator stops posing it: the next frame's sync takes it off the posed list.
    posing->mesh = scene::EntityHandle::Invalid();
    w.feeder.Sync();
    CHECK(w.retained.Posed().IsEmpty());
    CHECK(w.retained.Pose(object.index).current == nullptr);

    // Removed while posed: off the list too.
    posing->mesh = walker; // posed again: the source's version moved, so it is described again
    w.feeder.Sync();
    CHECK(w.retained.Posed().Size() == 1u);
    w.meshes->Remove(walker);
    w.feeder.Sync();
    CHECK(w.retained.Posed().IsEmpty());
}

TEST_CASE("mesh scene feeder: meshes with a blended slot are listed for item extraction, and their items are only the blended ones")
{
    World w;
    RefPtr<materials::Material> glass = materials::MaterialBuilder(u8"glass").Shader(u8"forward").Transparent().Build();
    const scene::EntityHandle solid = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
    const scene::EntityHandle window = w.Mesh(Float3{2, 0, 0}, w.cube.Get());
    w.meshes->Edit(window)->SetMaterial(glass);
    const scene::EntityHandle pane = w.Mesh(Float3{4, 0, 0}, w.cube.Get());
    {
        Array<RefPtr<materials::Material>> slots(DefaultAllocator());
        slots.PushBack(glass); // the glass slot first, then a solid one
        slots.PushBack(w.lit);
        w.meshes->Edit(pane)->SetMaterials(slots);
    }
    w.scene.UpdateTransforms();
    w.feeder.Sync();
    const Span<const scene::EntityHandle> listed = w.feeder.ItemMeshes();
    CHECK(listed.Size() == 2u);
    bool hasWindow = false, hasPane = false;
    for (const scene::EntityHandle e : listed)
    {
        hasWindow = hasWindow || e == window;
        hasPane = hasPane || e == pane;
    }
    CHECK(hasWindow);
    CHECK(hasPane);

    // Their items: only what the mesh scene does not draw, the blended ones.
    ExtractedScene snapshot{DefaultAllocator()};
    ExtractMeshItemsInto(w.scene, listed, snapshot);
    u32 items = 0;
    for (RenderData* data : snapshot.Items())
    {
        ++items;
        CHECK(data->category == RenderCategories::Transparent);
        CHECK_FALSE(DrawnFromMeshScene(*data));
    }
    CHECK(items == 2u); // the window, and the pane's glass half

    // Hidden: no item. Back to solid: off the list.
    w.meshes->Edit(window)->visible = false;
    w.feeder.Sync();
    ExtractedScene hidden{DefaultAllocator()};
    ExtractMeshItemsInto(w.scene, w.feeder.ItemMeshes(), hidden);
    CHECK(hidden.Items().Size() == 1u);
    w.meshes->Edit(window)->SetMaterial(w.lit);
    w.feeder.Sync();
    CHECK(w.feeder.ItemMeshes().Size() == 1u);
    w.meshes->Remove(pane);
    w.feeder.Sync();
    CHECK(w.feeder.ItemMeshes().IsEmpty());
    (void)solid;
}

TEST_CASE("mesh scene feeder: the comparison with extraction finds a change the feeder never heard")
{
    World w;
    const scene::EntityHandle a = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
    const scene::EntityHandle b = w.Mesh(Float3{3, 0, 0}, w.cube.Get());
    w.Check("in step");

    // Written past the manager (no mark): the mesh scene keeps the old colour and mesh.
    const_cast<MeshComponent*>(w.meshes->Get(a))->color = Color{0.1f, 0.9f, 0.1f, 1.0f};
    w.feeder.Sync();
    ExtractedScene stale{DefaultAllocator()};
    ExtractSceneInto(w.scene, stale);
    String first;
    CHECK(w.feeder.Compare(stale, &first) == 1u);
    CHECK(first.AsView().Contains(StringView(u8"colour")));

    const_cast<MeshComponent*>(w.meshes->Get(b))->mesh = w.tall; // a mesh swapped unheard
    ExtractedScene staler{DefaultAllocator()};
    ExtractSceneInto(w.scene, staler);
    CHECK(w.feeder.Compare(staler) == 2u);

    const_cast<MeshComponent*>(w.meshes->Get(b))->visible = false; // hidden unheard: shows one too many
    ExtractedScene hidden{DefaultAllocator()};
    ExtractSceneInto(w.scene, hidden);
    first = String();
    CHECK(w.feeder.Compare(hidden, &first) == 2u);
    CHECK(first.AsView().Contains(StringView(u8"colour")));
}

TEST_CASE("mesh scene feeder: a mesh an animator starts posing after it was described is posed, and unposed after")
{
    // An animator records the meshes it poses without writing them: the feeder hears of it from the
    // palette sources' version, not from a mark.
    World w;
    FeederPose* posing = w.scene.AddSystem<FeederPose>();
    const scene::EntityHandle walker = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
    w.scene.UpdateTransforms();
    w.feeder.Sync();
    MeshObjectHandle object = w.feeder.ObjectOf(walker);
    REQUIRE(w.retained.IsValid(object));
    CHECK_FALSE(w.retained.Batch(w.retained.BatchOf(object)).skinned);

    posing->mesh = walker; // an animator added after the mesh
    w.feeder.Sync();
    object = w.feeder.ObjectOf(walker);
    CHECK(w.retained.Batch(w.retained.BatchOf(object)).skinned);
    REQUIRE(w.retained.Posed().Size() == 1u);
    CHECK(w.retained.Pose(object.index).current == posing->current);

    posing->mesh = scene::EntityHandle::Invalid(); // and taken away
    w.feeder.Sync();
    object = w.feeder.ObjectOf(walker);
    CHECK_FALSE(w.retained.Batch(w.retained.BatchOf(object)).skinned);
    CHECK(w.retained.Posed().IsEmpty());
}

TEST_CASE("mesh scene feeder: a posed mesh written and moved in one frame keeps last frame's world as its previous")
{
    // Described (a write) and placed (posed) in one sync, it is placed once: a second placement would
    // take its new world as the previous one, and it would draw with no motion that frame.
    World w;
    FeederPose* posing = w.scene.AddSystem<FeederPose>();
    const scene::EntityHandle walker = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
    posing->mesh = walker;
    w.scene.UpdateTransforms();
    w.feeder.Sync();
    w.feeder.Sync();

    w.scene.SetLocalPosition(walker, Float3{2, 0, 0});
    w.meshes->Edit(walker)->color = Color{0.5f, 0.5f, 0.5f, 1.0f};
    w.scene.UpdateTransforms();
    w.feeder.Sync();
    const MeshObjectHandle object = w.feeder.ObjectOf(walker);
    const GpuInstance& record = w.retained.Records()[w.retained.SlotOf(object)];
    CHECK(Near(record.world.m[3][0], 2.0f));
    CHECK(Near(record.prevWorld.m[3][0], 0.0f));
}

TEST_CASE("mesh scene feeder: a mesh not resolved yet is waited for once, however often it is written")
{
    World w;
    const scene::EntityHandle e = w.scene.CreateEntity();
    w.meshes->Add(e); // no mesh set
    w.scene.UpdateTransforms();
    w.feeder.Sync();
    CHECK(w.feeder.PendingCount() == 1u);
    for (int frame = 0; frame < 5; ++frame)
    {
        w.meshes->Edit(e)->color = Color{0.1f * static_cast<f32>(frame), 0.0f, 0.0f, 1.0f}; // a script writing it each frame
        w.feeder.Sync();
    }
    CHECK(w.feeder.PendingCount() == 1u);

    w.meshes->Edit(e)->mesh = w.cube; // resolved: off the list
    w.feeder.Sync();
    CHECK(w.feeder.PendingCount() == 0u);
    CHECK(w.retained.IsValid(w.feeder.ObjectOf(e)));
}

namespace
{
    void RemoveScratch(StringView root)
    {
        foundation::vfs::NativeFileSystem fs(root, DefaultAllocator());
        Array<foundation::vfs::DirEntry> entries;
        if (fs.AsEnumerable()->Enumerate(u8"", entries).IsOk())
        {
            for (const auto& entry : entries)
            {
                if (!entry.isDirectory)
                {
                    (void)fs.AsWritable()->Delete(entry.name.AsView());
                }
            }
        }
        (void)RemoveDirectory(root);
    }
}

TEST_CASE("mesh scene feeder: an entity's index taken by another on a frame a product changes leaves no mesh behind")
{
    // A product change describes every mesh again. Removals go first, and a holder of the index
    // that was never dropped takes its object with it: else the destroyed entity's mesh stays drawn.
    const StringView dir = u8"scratch_feeder_index_reuse";
    RemoveScratch(dir);
    (void)CreateDirectory(dir);
    {
        foundation::vfs::NativeFileSystem mount(dir, DefaultAllocator());
        GlobalTypeRegistry().Register(geometry::StaticMeshSource::StaticType());
        RegisterSerializable<geometry::StaticMeshSource>();
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
        Guid productId;
        {
            RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
            geometry::StaticMeshSource source;
            geometry::StaticMeshSource::FromMesh(*cube, source);
            foundation::content::Instance* instance =
                db.RootGroup()->CreateInstance(u8"Cube", geometry::StaticMeshSource::StaticType());
            REQUIRE(instance != nullptr);
            REQUIRE(instance->WriteObject(source).IsOk());
            productId = instance->Id();
        }
        foundation::resource::ResourceManager resources(DefaultAllocator(), db);
        geometry::StaticMeshFactory meshFactory(DefaultAllocator());
        resources.AddFactory(&meshFactory);
        foundation::resource::Proxy<geometry::StaticMesh> product = resources.Bind<geometry::StaticMesh>(productId);
        REQUIRE(product);

        World w;
        w.feeder.SetResources(&resources);
        const scene::EntityHandle first = w.Mesh(Float3{0, 0, 0}, w.cube.Get());
        w.Check("the first mesh");

        w.scene.DestroyEntity(first);
        const scene::EntityHandle second = w.scene.CreateEntity();
        REQUIRE(second.index == first.index); // the index taken again
        w.scene.SetLocalPosition(second, Float3{5, 0, 0});
        MeshComponent& reused = w.meshes->Add(second);
        reused.mesh = w.tall;
        reused.SetMaterial(w.lit);
        w.entities.PushBack(second);
        REQUIRE(resources.Flush(productId)); // a product changes on the same frame
        w.Check("the index taken by another");
        CHECK(w.retained.ObjectCount() == 1u);
    }
    RemoveScratch(dir);
}
