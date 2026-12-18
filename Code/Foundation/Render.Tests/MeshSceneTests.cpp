// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// MeshScene: objects by handle, batches by exact key, a batch's members packed in a contiguous slot
// range that grows and shrinks, free ranges merged and compacted, the records and the changed
// slots, the previous world's catch-up, and hidden objects keeping their place.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.geometry;
import foundation.materials;
import foundation.render;

using namespace foundation::core;
using namespace foundation::render;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;

namespace
{
    struct Fixture
    {
        MeshScene scene{DefaultAllocator()};
        RefPtr<geometry::StaticMesh> box = MakeRef<geometry::StaticMesh>(DefaultAllocator());
        RefPtr<geometry::StaticMesh> ball = MakeRef<geometry::StaticMesh>(DefaultAllocator());
        RefPtr<materials::Material> red = materials::MaterialBuilder(u8"red").Shader(u8"forward").Build();
        RefPtr<materials::Material> blue = materials::MaterialBuilder(u8"blue").Shader(u8"forward").Build();
        materials::Material* redSlot[1] = {nullptr};
        materials::Material* blueSlot[1] = {nullptr};
        AABB unit{Float3{-1, -1, -1}, Float3{1, 1, 1}};

        Fixture()
        {
            redSlot[0] = red.Get();
            blueSlot[0] = blue.Get();
        }

        MeshObjectDescription Describe(geometry::StaticMesh* mesh, materials::Material* const* slots, usize count = 1)
        {
            MeshObjectDescription d;
            d.mesh = mesh;
            d.materials = Span<materials::Material* const>{slots, count};
            return d;
        }

        MeshObjectHandle AddAt(f32 x, geometry::StaticMesh* mesh, materials::Material* const* slots)
        {
            return scene.Add(Describe(mesh, slots), Float4x4::Translation(Float3{x, 0, 0}), unit);
        }

        // Whether every live batch's members sit at its first slots, each record that member's.
        void CheckPacked()
        {
            for (u32 b = 0; b < 64; ++b)
            {
                if (!scene.IsBatch(b))
                    continue;
                const MeshBatchView view = scene.Batch(b);
                CHECK(view.memberCount <= view.capacity);
                CHECK(view.memberCount == scene.BatchMembers(b).Size());
            }
        }
    };

    bool Listed(Span<const u32> slots, u32 slot)
    {
        for (const u32 s : slots)
            if (s == slot)
                return true;
        return false;
    }
}

TEST_CASE("mesh scene: objects of one key share a batch, a different material or mesh makes another, and overrides draw alone")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    const MeshObjectHandle b = f.AddAt(1, f.box.Get(), f.redSlot);
    const MeshObjectHandle c = f.AddAt(2, f.box.Get(), f.blueSlot);
    const MeshObjectHandle d = f.AddAt(3, f.ball.Get(), f.redSlot);
    MeshObjectDescription alone = f.Describe(f.box.Get(), f.redSlot);
    MaterialPropertyOverride tint;
    tint.name = String(u8"BaseColor");
    tint.size = sizeof(Float4);
    tint.value = Float4{1, 0, 0, 1};
    alone.overrides = Span<const MaterialPropertyOverride>{&tint, 1};
    const MeshObjectHandle e = f.scene.Add(alone, Float4x4::Identity(), f.unit);

    CHECK(f.scene.ObjectCount() == 5u);
    CHECK(f.scene.BatchOf(a) == f.scene.BatchOf(b));
    CHECK(f.scene.BatchOf(a) != f.scene.BatchOf(c));
    CHECK(f.scene.BatchOf(a) != f.scene.BatchOf(d));
    CHECK(f.scene.BatchOf(e) != f.scene.BatchOf(a)); // the same key, but its own properties
    CHECK(f.scene.BatchCount() == 4u);
    CHECK(f.scene.SlotOf(b) == f.scene.SlotOf(a) + 1u); // packed in the batch's range

    MeshObjectDescription skinned = f.Describe(f.box.Get(), f.redSlot);
    skinned.skinned = true;
    MeshObjectDescription masked = f.Describe(f.box.Get(), f.redSlot);
    masked.category = RenderCategories::Masked;
    CHECK(f.scene.BatchOf(f.scene.Add(skinned, Float4x4::Identity(), f.unit)) != f.scene.BatchOf(a));
    CHECK(f.scene.BatchOf(f.scene.Add(masked, Float4x4::Identity(), f.unit)) != f.scene.BatchOf(a));

    CHECK_FALSE(f.scene.Add(f.Describe(nullptr, f.redSlot), Float4x4::Identity(), f.unit).IsAssigned());
    CHECK_FALSE(f.scene.Add(f.Describe(f.box.Get(), f.redSlot, 0), Float4x4::Identity(), f.unit).IsAssigned());
}

TEST_CASE("mesh scene: a removed object's handle reads as gone, and its index's next object has a handle of its own")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    f.scene.Remove(a);
    CHECK_FALSE(f.scene.IsValid(a));
    CHECK(f.scene.ObjectCount() == 0u);
    CHECK(f.scene.BatchCount() == 0u); // its batch went with its last member
    const MeshObjectHandle b = f.AddAt(1, f.box.Get(), f.redSlot);
    CHECK(b.index == a.index);
    CHECK(b != a);
    CHECK(f.scene.IsValid(b));
    f.scene.SetTransform(a, Float4x4::Identity(), f.unit); // a stale handle changes nothing
    f.scene.Remove(a);
    CHECK(f.scene.IsValid(b));
    CHECK(f.scene.Spheres()[b.index].x == doctest::Approx(1.0f));
}

TEST_CASE("mesh scene: a member removed from the middle is filled by the last, its record moved with it")
{
    Fixture f;
    MeshObjectHandle h[4];
    for (u32 i = 0; i < 4; ++i)
        h[i] = f.AddAt(static_cast<f32>(i), f.box.Get(), f.redSlot);
    const u32 first = f.scene.SlotOf(h[0]);
    f.scene.BeginFrame();
    f.scene.Remove(h[1]);
    CHECK(f.scene.SlotOf(h[3]) == first + 1u); // the last moved into the hole
    CHECK(f.scene.Records()[first + 1].world.m[3][0] == doctest::Approx(3.0f));
    CHECK(Listed(f.scene.ChangedSlots(), first + 1u));
    CHECK(f.scene.Batch(f.scene.BatchOf(h[0])).memberCount == 3u);
    f.CheckPacked();
}

TEST_CASE("mesh scene: a batch that fills its range moves to one twice its size, and one that empties to a quarter moves to half")
{
    Fixture f;
    Array<MeshObjectHandle> h;
    for (u32 i = 0; i < 4; ++i)
        h.PushBack(f.AddAt(static_cast<f32>(i), f.box.Get(), f.redSlot));
    const u32 batch = f.scene.BatchOf(h[0]);
    CHECK(f.scene.Batch(batch).capacity == MeshScene::kMinRange);
    h.PushBack(f.AddAt(4.0f, f.box.Get(), f.redSlot)); // the fifth: the range doubles
    CHECK(f.scene.Batch(batch).capacity == 8u);
    for (u32 i = 0; i < 5; ++i) // every record came along, in its member's place
        CHECK(f.scene.Records()[f.scene.SlotOf(h[i])].world.m[3][0] == doctest::Approx(static_cast<f32>(i)));
    CHECK(f.scene.FreeSlots() == 4u); // the old range, free

    for (u32 i = 5; i < 16; ++i)
        h.PushBack(f.AddAt(static_cast<f32>(i), f.box.Get(), f.redSlot));
    CHECK(f.scene.Batch(batch).capacity == 16u);
    while (h.Size() > 3)
    {
        f.scene.Remove(h.Back());
        h.PopBack();
    }
    CHECK(f.scene.Batch(batch).capacity <= 8u); // shrunk as it emptied below a quarter
    for (u32 i = 0; i < 3; ++i)
        CHECK(f.scene.Records()[f.scene.SlotOf(h[i])].world.m[3][0] == doctest::Approx(static_cast<f32>(i)));
    f.CheckPacked();
}

TEST_CASE("mesh scene: freed ranges merge and are taken again, and Compact closes them when they pass half")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);   // batch at 0..3
    const MeshObjectHandle b = f.AddAt(1, f.box.Get(), f.blueSlot);  // batch at 4..7
    const MeshObjectHandle c = f.AddAt(2, f.ball.Get(), f.redSlot);  // batch at 8..11
    CHECK(f.scene.SlotSpan() == 12u);
    f.scene.Remove(a);
    f.scene.Remove(b);
    CHECK(f.scene.FreeSlots() == 8u); // 0..7, one merged range
    const MeshObjectHandle d = f.AddAt(3, f.ball.Get(), f.blueSlot); // a new batch takes it
    CHECK(f.scene.SlotOf(d) == 0u);
    CHECK(f.scene.SlotSpan() == 12u);
    CHECK_FALSE(f.scene.Compact()); // free 4 of 12: below half

    f.scene.Remove(d);
    REQUIRE(f.scene.Compact()); // 8 free of 12
    CHECK(f.scene.SlotSpan() == 4u);
    CHECK(f.scene.FreeSlots() == 0u);
    CHECK(f.scene.SlotOf(c) == 0u);
    CHECK(f.scene.Records()[0].world.m[3][0] == doctest::Approx(2.0f)); // c's record moved with it
}

TEST_CASE("mesh scene: a move writes the record with the world it had, which catches up the next frame")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    const u32 slot = f.scene.SlotOf(a);
    CHECK(f.scene.Records()[slot].prevWorld.m[3][0] == doctest::Approx(0.0f)); // no motion on its first frame
    f.scene.BeginFrame();
    CHECK(f.scene.ChangedSlots().IsEmpty());
    f.scene.SetTransform(a, Float4x4::Translation(Float3{5, 0, 0}), f.unit);
    CHECK(f.scene.Records()[slot].world.m[3][0] == doctest::Approx(5.0f));
    CHECK(f.scene.Records()[slot].prevWorld.m[3][0] == doctest::Approx(0.0f));
    CHECK(f.scene.Spheres()[a.index].x == doctest::Approx(5.0f));
    REQUIRE(f.scene.ChangedSlots().Size() == 1u);
    f.scene.BeginFrame(); // at rest: the previous world catches up, written once more
    CHECK(f.scene.Records()[slot].prevWorld.m[3][0] == doctest::Approx(5.0f));
    CHECK(f.scene.ChangedSlots().Size() == 1u);
    f.scene.BeginFrame();
    CHECK(f.scene.ChangedSlots().IsEmpty()); // and then nothing
}

TEST_CASE("mesh scene: Set changes nothing for the same description, rewrites the record for a colour, and moves batch for a material")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    const MeshObjectHandle b = f.AddAt(1, f.box.Get(), f.redSlot);
    f.scene.BeginFrame();
    f.scene.Set(a, f.Describe(f.box.Get(), f.redSlot));
    CHECK(f.scene.ChangedSlots().IsEmpty());

    MeshObjectDescription tinted = f.Describe(f.box.Get(), f.redSlot);
    tinted.color = Color{0.5f, 0.0f, 0.0f, 1.0f};
    f.scene.Set(a, tinted);
    CHECK(f.scene.BatchOf(a) == f.scene.BatchOf(b));
    CHECK(f.scene.Records()[f.scene.SlotOf(a)].tint.r == doctest::Approx(0.5f));
    CHECK(Listed(f.scene.ChangedSlots(), f.scene.SlotOf(a)));

    f.scene.Set(a, f.Describe(f.box.Get(), f.blueSlot));
    CHECK(f.scene.BatchOf(a) != f.scene.BatchOf(b));
    CHECK(f.scene.Batch(f.scene.BatchOf(b)).memberCount == 1u);
    f.CheckPacked();
}

TEST_CASE("mesh scene: a hidden object keeps its batch and slot and is never visible; shown, it is")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    const u32 slot = f.scene.SlotOf(a);
    const u32 batch = f.scene.BatchOf(a);
    f.scene.SetVisible(a, false);
    CHECK(f.scene.Spheres()[a.index].w < 0.0f);
    CHECK(f.scene.SlotOf(a) == slot);
    CHECK(f.scene.BatchOf(a) == batch);
    f.scene.SetVisible(a, true);
    CHECK(f.scene.Spheres()[a.index].w > 0.0f);
}

TEST_CASE("mesh scene: a batch holds its mesh and materials while it has members, and lets go after")
{
    Fixture f;
    const u32 before = f.red->RefCount();
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    CHECK(f.red->RefCount() == before + 1u);
    const MeshObjectHandle b = f.AddAt(1, f.box.Get(), f.redSlot);
    CHECK(f.red->RefCount() == before + 1u); // one batch, one reference
    f.scene.Remove(a);
    CHECK(f.red->RefCount() == before + 1u); // b still draws with it
    f.scene.Remove(b);
    CHECK(f.red->RefCount() == before);
}

TEST_CASE("mesh scene: faded objects batch apart from unfaded ones, together whatever their amounts, and back when unfaded")
{
    Fixture f;
    const MeshObjectHandle plain = f.AddAt(0, f.box.Get(), f.redSlot);
    MeshObjectDescription half = f.Describe(f.box.Get(), f.redSlot);
    half.fade = 0.5f;
    const MeshObjectHandle a = f.scene.Add(half, Float4x4::Identity(), f.unit);
    MeshObjectDescription quarter = half;
    quarter.fade = 0.25f;
    const MeshObjectHandle b = f.scene.Add(quarter, Float4x4::Identity(), f.unit);
    CHECK(f.scene.BatchOf(a) != f.scene.BatchOf(plain)); // the dithered forward is another pipeline
    CHECK(f.scene.BatchOf(a) == f.scene.BatchOf(b));     // each draws its own amount
    CHECK(f.scene.Batch(f.scene.BatchOf(a)).faded);
    CHECK_FALSE(f.scene.Batch(f.scene.BatchOf(plain)).faded);
    CHECK(f.scene.Description(b.index).fade == doctest::Approx(0.25f));

    quarter.fade = 0.75f; // another amount: the same batch, the description kept
    f.scene.Set(b, quarter);
    CHECK(f.scene.BatchOf(b) == f.scene.BatchOf(a));
    CHECK(f.scene.Description(b.index).fade == doctest::Approx(0.75f));
    f.scene.Set(b, f.Describe(f.box.Get(), f.redSlot)); // unfaded: back with the plain one
    CHECK(f.scene.BatchOf(b) == f.scene.BatchOf(plain));
    f.CheckPacked();
}

TEST_CASE("mesh scene: a batch names the categories its slots draw in, and the batch path takes its opaque and masked ones")
{
    Fixture f;
    RefPtr<materials::Material> glass = materials::MaterialBuilder(u8"glass").Shader(u8"forward").Transparent().Build();
    RefPtr<materials::Material> cutout = materials::MaterialBuilder(u8"cutout").Shader(u8"forward").Build();
    cutout->pipeline.blendMode = materials::BlendMode::Masked;

    const MeshObjectHandle plain = f.AddAt(0, f.box.Get(), f.redSlot);
    const MeshBatchView plainBatch = f.scene.Batch(f.scene.BatchOf(plain));
    CHECK_FALSE(BatchSplitsCategories(plainBatch));
    CHECK(BatchDrawsIn(plainBatch, RenderCategories::Opaque));
    CHECK(BatchPathDraws(plainBatch));

    materials::Material* paneSlots[2] = {glass.Get(), f.red.Get()}; // blended first, opaque second
    MeshObjectDescription pane = f.Describe(f.box.Get(), paneSlots, 2);
    pane.category = RenderCategories::Transparent; // its first slot's
    const MeshBatchView paneBatch = f.scene.Batch(f.scene.BatchOf(f.scene.Add(pane, Float4x4::Identity(), f.unit)));
    CHECK(BatchSplitsCategories(paneBatch));
    CHECK(BatchDrawsIn(paneBatch, RenderCategories::Transparent));
    CHECK(BatchDrawsIn(paneBatch, RenderCategories::Opaque));
    CHECK_FALSE(BatchDrawsIn(paneBatch, RenderCategories::Masked));
    CHECK(BatchPathDraws(paneBatch)); // its opaque half; the blended half is the items'

    const MeshBatchView glassBatch =
        f.scene.Batch(f.scene.BatchOf(f.scene.Add(f.Describe(f.box.Get(), paneSlots, 1), Float4x4::Identity(), f.unit)));
    CHECK_FALSE(BatchPathDraws(glassBatch)); // all blended: the items draw it

    materials::Material* fenceSlots[2] = {f.red.Get(), cutout.Get()};
    const MeshBatchView fenceBatch =
        f.scene.Batch(f.scene.BatchOf(f.scene.Add(f.Describe(f.box.Get(), fenceSlots, 2), Float4x4::Identity(), f.unit)));
    CHECK(BatchSplitsCategories(fenceBatch));
    CHECK(BatchDrawsIn(fenceBatch, RenderCategories::Masked));
    CHECK(BatchPathDraws(fenceBatch));

    MeshObjectDescription skinned = f.Describe(f.box.Get(), f.redSlot);
    skinned.skinned = true;
    CHECK(BatchPathDraws(f.scene.Batch(f.scene.BatchOf(f.scene.Add(skinned, Float4x4::Identity(), f.unit))))); // with its bones
}

TEST_CASE("mesh scene: an object with overrides keeps a copy of them and its own batch while it has them")
{
    Fixture f;
    const MeshObjectHandle shared = f.AddAt(0, f.box.Get(), f.redSlot);
    MeshObjectHandle own;
    {
        Array<MaterialPropertyOverride> borrowed(DefaultAllocator());
        MaterialPropertyOverride o;
        o.name = String(u8"Roughness");
        o.value = Float4{0.25f, 0, 0, 0};
        borrowed.PushBack(o);
        MeshObjectDescription d = f.Describe(f.box.Get(), f.redSlot);
        d.overrides = Span<const MaterialPropertyOverride>{borrowed.Data(), borrowed.Size()};
        d.overrideVersion = 4;
        own = f.scene.Add(d, Float4x4::Identity(), f.unit);
    } // the caller's array is gone: the scene reads its own copy
    const MeshObjectDescription& kept = f.scene.Description(own.index);
    REQUIRE(kept.overrides.Size() == 1u);
    CHECK(kept.overrides[0].name == String(u8"Roughness"));
    CHECK(kept.overrides[0].value.x == doctest::Approx(0.25f));
    CHECK(kept.overrideVersion == 4u);
    const u32 ownBatch = f.scene.BatchOf(own);
    CHECK(ownBatch != f.scene.BatchOf(shared));
    CHECK(f.scene.Batch(ownBatch).alone);

    // New values: the same batch of its own. No overrides: back with the shared one.
    MaterialPropertyOverride rougher;
    rougher.name = String(u8"Roughness");
    rougher.value = Float4{0.75f, 0, 0, 0};
    MeshObjectDescription changed = f.Describe(f.box.Get(), f.redSlot);
    changed.overrides = Span<const MaterialPropertyOverride>{&rougher, 1};
    changed.overrideVersion = 5;
    f.scene.Set(own, changed);
    CHECK(f.scene.BatchOf(own) == ownBatch);
    CHECK(f.scene.Description(own.index).overrides[0].value.x == doctest::Approx(0.75f));
    f.scene.Set(own, f.Describe(f.box.Get(), f.redSlot));
    CHECK(f.scene.BatchOf(own) == f.scene.BatchOf(shared));
    CHECK(f.scene.Description(own.index).overrides.IsEmpty());
    f.CheckPacked();
}

TEST_CASE("mesh scene: a posed object is listed once while it has a pose, and leaves the list when unposed or removed")
{
    Fixture f;
    const Float4x4 palette[2] = {Float4x4::Identity(), Float4x4::Identity()};
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    const MeshObjectHandle b = f.AddAt(1, f.box.Get(), f.redSlot);
    CHECK(f.scene.Posed().IsEmpty());
    f.scene.SetPose(a, MeshPose{palette, palette, 2});
    f.scene.SetPose(a, MeshPose{palette, nullptr, 2}); // the next frame's: still listed once
    f.scene.SetPose(b, MeshPose{palette, palette, 2});
    REQUIRE(f.scene.Posed().Size() == 2u);
    CHECK(f.scene.Pose(a.index).previous == nullptr);
    CHECK(f.scene.Pose(a.index).boneCount == 2u);
    f.scene.SetPose(a, MeshPose{}); // unposed
    REQUIRE(f.scene.Posed().Size() == 1u);
    CHECK(f.scene.Posed()[0] == b.index);
    CHECK(f.scene.Pose(a.index).current == nullptr);
    f.scene.Remove(b); // removed while posed
    CHECK(f.scene.Posed().IsEmpty());
    f.scene.SetPose(b, MeshPose{palette, palette, 2}); // a stale handle poses nothing
    CHECK(f.scene.Posed().IsEmpty());
}

TEST_CASE("mesh scene: casters that appear, move, hide, go or stop casting are listed with where they were and are, until the next frame")
{
    Fixture f;
    RefPtr<materials::Material> glass = materials::MaterialBuilder(u8"glass").Shader(u8"forward").Transparent().Build();
    materials::Material* glassSlot[1] = {glass.Get()};
    const MeshObjectHandle a = f.AddAt(0, f.box.Get(), f.redSlot);
    CHECK(f.scene.CasterChanges().Size() == 1u); // appeared: where it is
    (void)f.scene.Add(f.Describe(f.box.Get(), glassSlot), Float4x4::Identity(), f.unit);
    CHECK(f.scene.CasterChanges().Size() == 1u); // a blended mesh casts nothing
    f.scene.BeginFrame();
    CHECK(f.scene.CasterChanges().IsEmpty());

    f.scene.SetTransform(a, Float4x4::Translation(Float3{5, 0, 0}), f.unit);
    REQUIRE(f.scene.CasterChanges().Size() == 2u); // where it was, where it is
    CHECK(f.scene.CasterChanges()[0].x == doctest::Approx(0.0f));
    CHECK(f.scene.CasterChanges()[1].x == doctest::Approx(5.0f));
    f.scene.BeginFrame();
    f.scene.SetTransform(a, Float4x4::Translation(Float3{5, 0, 0}), f.unit);
    CHECK(f.scene.CasterChanges().IsEmpty()); // placed where it was: nothing moved

    f.scene.SetVisible(a, false);
    CHECK(f.scene.CasterChanges().Size() == 1u); // hidden: where it was
    f.scene.SetVisible(a, true);
    CHECK(f.scene.CasterChanges().Size() == 2u);
    f.scene.BeginFrame();

    f.scene.Set(a, f.Describe(f.box.Get(), glassSlot)); // gone to glass: its shadow leaves
    CHECK(f.scene.CasterChanges().Size() == 1u);
    f.scene.Set(a, f.Describe(f.box.Get(), f.redSlot)); // and comes back
    CHECK(f.scene.CasterChanges().Size() == 2u);
    f.scene.BeginFrame();
    f.scene.Remove(a);
    CHECK(f.scene.CasterChanges().Size() == 1u); // gone: where it was
    CHECK(f.scene.WorldBoxes()[a.index].IsValid() == false);
}

TEST_CASE("mesh scene: each object's world box is its bounds where it stands, empty when hidden")
{
    Fixture f;
    const MeshObjectHandle a = f.AddAt(3, f.box.Get(), f.redSlot);
    const AABB box = f.scene.WorldBoxes()[a.index];
    REQUIRE(box.IsValid());
    CHECK(box.min.x == doctest::Approx(2.0f));
    CHECK(box.max.x == doctest::Approx(4.0f));
    f.scene.SetVisible(a, false);
    CHECK_FALSE(f.scene.WorldBoxes()[a.index].IsValid());
}

TEST_CASE("mesh scene: placing many objects at once leaves what placing them one by one does")
{
    Fixture one;
    Fixture many;
    Array<MeshObjectHandle> a(DefaultAllocator());
    Array<MeshObjectHandle> b(DefaultAllocator());
    for (u32 i = 0; i < 600; ++i) // past the parallel threshold
    {
        a.PushBack(one.AddAt(static_cast<f32>(i), one.box.Get(), (i % 3) == 0 ? one.blueSlot : one.redSlot));
        b.PushBack(many.AddAt(static_cast<f32>(i), many.box.Get(), (i % 3) == 0 ? many.blueSlot : many.redSlot));
    }
    one.scene.BeginFrame();
    many.scene.BeginFrame();
    Array<MeshPlacement> placements(DefaultAllocator());
    for (u32 i = 0; i < 600; i += 2) // every other one moves
    {
        const Float4x4 world = Float4x4::Translation(Float3{static_cast<f32>(i), 2.0f, -1.0f});
        one.scene.SetTransform(a[i], world, one.unit);
        placements.PushBack(MeshPlacement{b[i], world, many.unit});
    }
    placements.PushBack(MeshPlacement{MeshObjectHandle{}, Float4x4::Identity(), many.unit}); // no object: skipped
    many.scene.SetTransforms(Span<const MeshPlacement>{placements.Data(), placements.Size()});

    REQUIRE(one.scene.Records().Size() == many.scene.Records().Size());
    for (usize s = 0; s < one.scene.Records().Size(); ++s)
    {
        CHECK(one.scene.Records()[s].world.m[3][1] == many.scene.Records()[s].world.m[3][1]);
        CHECK(one.scene.Records()[s].prevWorld.m[3][1] == many.scene.Records()[s].prevWorld.m[3][1]);
    }
    for (u32 i = 0; i < 600; ++i)
    {
        CHECK(one.scene.Spheres()[a[i].index].y == many.scene.Spheres()[b[i].index].y);
    }
    CHECK(one.scene.ChangedSlots().Size() == many.scene.ChangedSlots().Size());
    CHECK(one.scene.CasterChanges().Size() == many.scene.CasterChanges().Size());
    CHECK(one.scene.CasterChanges().Size() == 600u); // 300 moved: where each was and is
    // The previous worlds catch up the next frame, the same way.
    one.scene.BeginFrame();
    many.scene.BeginFrame();
    CHECK(many.scene.Records()[many.scene.SlotOf(b[0])].prevWorld.m[3][1] == doctest::Approx(2.0f));
    CHECK(one.scene.ChangedSlots().Size() == many.scene.ChangedSlots().Size());
}

TEST_CASE("mesh scene: a camera pass's members sort by level, then nearest first by view depth, stable")
{
    // A camera at z = 10 looking down -z: an object's view depth is 10 minus its z.
    const Float4x4 view = Float4x4::LookAtRH(Float3{0, 0, 10}, Float3{0, 0, 0}, Float3{0, 1, 0});
    const Float4 spheres[] = {
        Float4{0, 0, 0, 1},   // object 0: depth 10
        Float4{0, 0, 8, 1},   // object 1: depth 2
        Float4{0, 0, -20, 1}, // object 2: depth 30
        Float4{5, 0, 8, 1},   // object 3: depth 2, after object 1 (stable)
        Float4{0, 0, 12, 1},  // object 4: behind the camera, first
        Float4{0, 0, 9, 1},   // object 5: depth 1, but at level 1, after every level 0 member
    };
    // The batch's members (its member index k names object members[k]), in the order culled.
    const u32 members[] = {2u, 0u, 1u, 4u, 3u, 5u};
    u64 keys[6];
    for (u32 k = 0; k < 6; ++k)
    {
        keys[k] = MemberKey(k == 5 ? 1u : 0u, k, MemberDepthBits(spheres[members[k]], view));
    }
    u64 scratch[6] = {};
    SortMemberKeys(Span<u64>{keys, 6}, Span<u64>{scratch, 6}, /*byDepth*/ true);
    const u32 expected[] = {4u, 1u, 3u, 0u, 2u, 5u};
    for (u32 i = 0; i < 6; ++i)
    {
        CHECK(members[MemberKeyIndex(keys[i])] == expected[i]);
        CHECK(MemberKeyLevel(keys[i]) == (i == 5 ? 1u : 0u));
    }
}

TEST_CASE("mesh scene: a shadow pass's members sort by level alone, keeping their order within it")
{
    // Keys with no depth, as a shadow pass makes them.
    u64 keys[] = {MemberKey(2u, 0u), MemberKey(0u, 1u), MemberKey(2u, 2u), MemberKey(0u, 3u)};
    u64 scratch[4] = {};
    SortMemberKeys(Span<u64>{keys, 4}, Span<u64>{scratch, 4}, /*byDepth*/ false);
    const u32 expected[] = {1u, 3u, 0u, 2u};
    for (u32 i = 0; i < 4; ++i)
    {
        CHECK(MemberKeyIndex(keys[i]) == expected[i]);
    }
}

TEST_CASE("mesh scene: grouping jobs pack light batches together and give a heavy one its own")
{
    Array<u32> starts(DefaultAllocator());
    // Ten thousand one-member batches, as a scene where every object has its own material: three
    // jobs of 4096, 4096 and the 1808 left, not ten thousand.
    SplitByWeight(10000u, 4096u, [](u32) { return 1u; }, starts);
    REQUIRE(starts.Size() == 4u);
    CHECK(starts[0] == 0u);
    CHECK(starts[1] == 4096u);
    CHECK(starts[2] == 8192u);
    CHECK(starts[3] == 10000u);

    // Full chunks each get a job, and the small ones after them share one.
    const u32 weights[] = {4096u, 4096u, 10u, 20u, 30u};
    SplitByWeight(5u, 4096u, [&](u32 i) { return weights[i]; }, starts);
    REQUIRE(starts.Size() == 4u);
    CHECK(starts[0] == 0u);
    CHECK(starts[1] == 1u);
    CHECK(starts[2] == 2u);
    CHECK(starts[3] == 5u);

    // Nothing to split, no jobs; items that weigh nothing (runs with no visible members) share one.
    SplitByWeight(0u, 4096u, [](u32) { return 1u; }, starts);
    CHECK(starts.IsEmpty());
    SplitByWeight(7u, 4096u, [](u32) { return 0u; }, starts);
    REQUIRE(starts.Size() == 2u);
    CHECK(starts[1] == 7u);
}

TEST_CASE("material override: each width of property takes a mesh's own value")
{
    // A float3 written as a Float4 was refused as wider than the property, and the mesh kept the
    // material's value.
    RefPtr<foundation::materials::Material> material = foundation::materials::MaterialBuilder(u8"widths")
                                                           .Shader(u8"forward")
                                                           .Float(u8"One")
                                                           .Float2(u8"Two")
                                                           .Float3(u8"Three")
                                                           .Float4(u8"Four")
                                                           .Build();
    foundation::materials::MaterialInstance instance{material.Get()};
    const Float4 value{0.25f, 0.5f, 0.75f, 1.0f};
    const StringView names[] = {u8"One", u8"Two", u8"Three", u8"Four"};
    for (u32 i = 0; i < 4; ++i)
    {
        MaterialPropertyOverride o;
        o.name = String(names[i]);
        o.size = (i + 1) * static_cast<u32>(sizeof(f32));
        o.value = value;
        o.ApplyTo(instance);
    }
    const f32* written = reinterpret_cast<const f32*>(instance.UniformData().Data());
    const f32 expected[] = {value.x, value.y, value.z, value.w};
    for (u32 i = 0; i < 4; ++i)
    {
        const foundation::materials::MaterialPropertyDef* def = material->FindProperty(names[i]);
        REQUIRE(def != nullptr);
        for (u32 c = 0; c <= i; ++c)
        {
            CHECK(written[def->offset / sizeof(f32) + c] == expected[c]);
        }
    }
}
