// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The transform hierarchy: parent/child/sibling links, world-matrix composition,
// the dirty-flag cascade and two-pass UpdateTransforms, motion-vector previous-matrix
// snapshotting, recursive destroy, and the reparent cycle guard.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;

using namespace foundation::core;
using namespace foundation::scene;

namespace
{
    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-4f; }
}

TEST_CASE("parenting links the sibling list + child queries")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity(u8"p");
    EntityHandle a = scene.CreateEntity(u8"a");
    EntityHandle b = scene.CreateEntity(u8"b");

    CHECK(scene.GetParent(a) == EntityHandle::Invalid()); // roots
    scene.SetParent(a, parent);
    scene.SetParent(b, parent);

    CHECK(scene.GetParent(a) == parent);
    CHECK(scene.GetParent(b) == parent);
    CHECK(scene.GetChildCount(parent) == 2);
    CHECK(scene.GetFirstChild(parent) == a);
    CHECK(scene.GetNextSibling(a) == b);
    CHECK(scene.GetNextSibling(b) == EntityHandle::Invalid());

    // unparent b back to root
    scene.SetParent(b, EntityHandle::Invalid());
    CHECK(scene.GetParent(b) == EntityHandle::Invalid());
    CHECK(scene.GetChildCount(parent) == 1);
    CHECK(scene.GetNextSibling(a) == EntityHandle::Invalid());
}

TEST_CASE("world matrix composes local with parent (after UpdateTransforms)")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity();
    EntityHandle child = scene.CreateEntity();
    scene.SetLocalPosition(parent, Float3{10, 0, 0});
    scene.SetLocalPosition(child, Float3{5, 0, 0});
    scene.SetParent(child, parent);

    scene.UpdateTransforms();

    const Float3 pw = scene.GetWorldPosition(parent);
    const Float3 cw = scene.GetWorldPosition(child);
    CHECK(Near(pw.x, 10.0f));
    CHECK(Near(cw.x, 15.0f)); // child = parent(10) + local(5)
    CHECK(scene.IsTransformUpdatedThisFrame(child));
    CHECK(scene.TransformsUpdatedThisFrame().Size() == 2);
}

TEST_CASE("world rotation composes the entity's turn with its ancestors', scale aside")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity();
    EntityHandle child = scene.CreateEntity();
    const Quaternion quarter = Quaternion::FromAxisAngle(Float3::UnitY, 1.5707964f);
    Transform turned = scene.GetLocalTransform(parent);
    turned.rotation = quarter;
    turned.scale = Float3{2, 2, 2};
    scene.SetLocalTransform(parent, turned);
    Transform own = scene.GetLocalTransform(child);
    own.rotation = quarter;
    scene.SetLocalTransform(child, own);
    scene.SetParent(child, parent);
    scene.UpdateTransforms();

    CHECK(NearlyEqual(scene.GetWorldRotation(parent), quarter));
    // Two quarter turns about y: a half turn, which takes x to -x.
    const Float3 x = RotateVector(scene.GetWorldRotation(child), Float3::UnitX);
    CHECK(Near(x.x, -1.0f));
    CHECK(Near(x.z, 0.0f));
    CHECK(NearlyEqual(scene.GetWorldRotation(EntityHandle::Invalid()), Quaternion::Identity));
}

TEST_CASE("dirty cascade: moving a parent recomputes its descendants; nothing else")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity();
    EntityHandle child = scene.CreateEntity();
    EntityHandle other = scene.CreateEntity();
    scene.SetParent(child, parent);
    scene.UpdateTransforms(); // settle everything

    // a frame where nothing moved: no recomputes
    scene.UpdateTransforms();
    CHECK(scene.TransformsUpdatedThisFrame().Size() == 0);

    // move the parent: parent and child recompute, `other` does not
    scene.SetLocalPosition(parent, Float3{0, 7, 0});
    scene.UpdateTransforms();
    CHECK(scene.IsTransformUpdatedThisFrame(parent));
    CHECK(scene.IsTransformUpdatedThisFrame(child));
    CHECK_FALSE(scene.IsTransformUpdatedThisFrame(other));
    CHECK(Near(scene.GetWorldPosition(child).y, 7.0f));
}

TEST_CASE("dirty cascade: moving a child leaves its parent and its siblings clean")
{
    // Marking dirty went up as well as down: a moved child dirtied its parent, and the parent its
    // other children, so one entity moved recomputed everything under its root.
    Scene scene{DefaultAllocator()};
    EntityHandle root = scene.CreateEntity();
    EntityHandle a = scene.CreateEntity();
    EntityHandle b = scene.CreateEntity();
    EntityHandle aChild = scene.CreateEntity();
    scene.SetParent(a, root);
    scene.SetParent(b, root);
    scene.SetParent(aChild, a);
    scene.SetLocalPosition(root, Float3{1, 0, 0});
    scene.UpdateTransforms();
    scene.UpdateTransforms(); // settled

    scene.SetLocalPosition(a, Float3{0, 2, 0});
    scene.UpdateTransforms();
    CHECK(scene.IsTransformUpdatedThisFrame(a));
    CHECK(scene.IsTransformUpdatedThisFrame(aChild));
    CHECK_FALSE(scene.IsTransformUpdatedThisFrame(root));
    CHECK_FALSE(scene.IsTransformUpdatedThisFrame(b));
    CHECK(scene.TransformsUpdatedThisFrame().Size() == 2);
    CHECK(Near(scene.GetWorldPosition(aChild).x, 1.0f)); // still under the root's offset
    CHECK(Near(scene.GetWorldPosition(aChild).y, 2.0f));
}

// Read mid-update (a script after physics moved the entity, before UpdateTransforms), the world
// pose is this frame's, not the cached matrix's last-frame answer.
TEST_CASE("world matrix is current before UpdateTransforms: a moved parent's child, the previous kept")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity();
    EntityHandle child = scene.CreateEntity();
    EntityHandle other = scene.CreateEntity();
    scene.SetLocalPosition(parent, Float3{10, 0, 0});
    scene.SetLocalPosition(child, Float3{5, 0, 0});
    scene.SetLocalPosition(other, Float3{0, 0, 3});
    scene.SetParent(child, parent);
    scene.UpdateTransforms();
    scene.UpdateTransforms(); // settled: the previous matrices caught up

    scene.SetLocalPosition(parent, Float3{20, 0, 0});
    CHECK(Near(scene.GetWorldPosition(parent).x, 20.0f));       // moved: fresh
    CHECK(Near(scene.GetWorldPosition(child).x, 25.0f));        // under a moved parent: fresh
    CHECK(Near(scene.GetWorldPosition(other).z, 3.0f));         // untouched: the cache
    CHECK(Near(scene.GetPrevWorldMatrix(child).m[3][0], 15.0f)); // last frame's, kept

    scene.UpdateTransforms();
    CHECK(Near(scene.GetWorldPosition(child).x, 25.0f)); // the cache agrees
    CHECK(Near(scene.GetPrevWorldMatrix(child).m[3][0], 15.0f));
}

TEST_CASE("motion vectors: previous world matrix snapshots the prior frame")
{
    Scene scene{DefaultAllocator()};
    EntityHandle e = scene.CreateEntity();
    scene.SetLocalPosition(e, Float3{1, 0, 0});
    scene.UpdateTransforms();
    CHECK(Near(scene.GetWorldPosition(e).x, 1.0f));

    scene.SetLocalPosition(e, Float3{4, 0, 0});
    scene.UpdateTransforms();
    CHECK(Near(scene.GetWorldPosition(e).x, 4.0f));         // current
    CHECK(Near(scene.GetPrevWorldMatrix(e).m[3][0], 1.0f)); // previous frame's position

    // a frame where it stops moving: prev should catch up to current (the "just stopped" snapshot)
    scene.UpdateTransforms();
    CHECK(Near(scene.GetPrevWorldMatrix(e).m[3][0], 4.0f));
}

TEST_CASE("destroy is recursive: destroying a parent destroys its whole subtree")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity();
    EntityHandle child = scene.CreateEntity();
    EntityHandle grandchild = scene.CreateEntity();
    EntityHandle bystander = scene.CreateEntity();
    scene.SetParent(child, parent);
    scene.SetParent(grandchild, child);
    CHECK(scene.EntityCount() == 4);

    scene.DestroyEntity(parent);
    CHECK_FALSE(scene.IsValid(parent));
    CHECK_FALSE(scene.IsValid(child));
    CHECK_FALSE(scene.IsValid(grandchild));
    CHECK(scene.IsValid(bystander));
    CHECK(scene.EntityCount() == 1);
}

TEST_CASE("reparent cycle guard: cannot parent an entity under its own descendant")
{
    Scene scene{DefaultAllocator()};
    EntityHandle a = scene.CreateEntity();
    EntityHandle b = scene.CreateEntity();
    EntityHandle c = scene.CreateEntity();
    scene.SetParent(b, a); // a > b
    scene.SetParent(c, b); // a > b > c

    scene.SetParent(a, c);                                // would form a cycle a>b>c>a: rejected
    CHECK(scene.GetParent(a) == EntityHandle::Invalid()); // a stays a root
    CHECK(scene.GetParent(c) == b);                       // tree intact

    // a normal reparent still works (and UpdateTransforms doesn't loop forever)
    scene.SetParent(a, EntityHandle::Invalid());
    scene.UpdateTransforms();
    CHECK(scene.GetChildCount(a) == 1);
}

TEST_CASE("destroying a child unlinks it from the parent's sibling list")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity();
    EntityHandle a = scene.CreateEntity();
    EntityHandle b = scene.CreateEntity();
    EntityHandle c = scene.CreateEntity();
    scene.SetParent(a, parent);
    scene.SetParent(b, parent);
    scene.SetParent(c, parent);
    CHECK(scene.GetChildCount(parent) == 3);

    scene.DestroyEntity(b); // remove the middle child
    CHECK(scene.GetChildCount(parent) == 2);
    CHECK(scene.GetFirstChild(parent) == a);
    CHECK(scene.GetNextSibling(a) == c); // list spliced: a -> c
}

TEST_CASE("keep-world reparent: the entity stays put in the world")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parentA = scene.CreateEntity(u8"A");
    EntityHandle parentB = scene.CreateEntity(u8"B");
    EntityHandle child = scene.CreateEntity(u8"child");

    Transform ta;
    ta.position = Float3{10.0f, 0.0f, 0.0f};
    ta.rotation = Quaternion::FromAxisAngle(Float3{0, 1, 0}, 0.7f);
    scene.SetLocalTransform(parentA, ta);
    Transform tb;
    tb.position = Float3{-5.0f, 2.0f, 1.0f};
    tb.scale = Float3{2.0f, 2.0f, 2.0f};
    scene.SetLocalTransform(parentB, tb);
    Transform tc;
    tc.position = Float3{1.0f, 2.0f, 3.0f};
    scene.SetLocalTransform(child, tc);
    scene.SetParent(child, parentA);

    const Float4x4 before = scene.ComposeWorldMatrix(child);

    // keep-world reparent from A to B: world matrix unchanged (local recomputed).
    scene.SetParent(child, parentB, /*keepWorldTransform*/ true);
    CHECK(scene.GetParent(child) == parentB);
    const Float4x4 after = scene.ComposeWorldMatrix(child);
    for (i32 r = 0; r < 4; ++r)
        for (i32 c = 0; c < 4; ++c)
            CHECK(after.m[r][c] == doctest::Approx(before.m[r][c]).epsilon(0.001f));

    // ...and the local transform did change (relative to a different parent now).
    CHECK(scene.GetLocalTransform(child).position.x != doctest::Approx(1.0f).epsilon(0.0001f));

    // keep-world to root: world unchanged, local == world.
    scene.SetParent(child, EntityHandle::Invalid(), true);
    const Float4x4 asRoot = scene.ComposeWorldMatrix(child);
    for (i32 r = 0; r < 4; ++r)
        for (i32 c = 0; c < 4; ++c)
            CHECK(asRoot.m[r][c] == doctest::Approx(before.m[r][c]).epsilon(0.001f));

    // Refused move (cycle) leaves the local untouched.
    scene.SetParent(parentB, parentB, true);
    CHECK(scene.GetParent(parentB) == EntityHandle::Invalid());
}

// A child reparented under a clean (non-dirty) parent must get its world matrix recomputed;
// otherwise pasted or duplicated child entities render at the origin until something moves
// the parent. UpdateTransforms must recurse from every dirty-subtree top (a dirty node with a
// clean parent), not only from dirty roots.
TEST_CASE("transforms: reparent under a clean parent recomputes the child's world matrix")
{
    Scene scene{DefaultAllocator()};
    EntityHandle parent = scene.CreateEntity(u8"parent");
    scene.SetLocalPosition(parent, Float3{10, 0, 0});
    scene.UpdateTransforms(); // parent world settled and clean

    // The paste/duplicate sequence: create at root, set the authored local, then parent.
    EntityHandle child = scene.CreateEntity(u8"child");
    scene.SetLocalPosition(child, Float3{0, 5, 0});
    scene.SetParent(child, parent);
    scene.UpdateTransforms();

    const Float4x4 world = scene.GetWorldMatrix(child);
    CHECK(world.m[3][0] == doctest::Approx(10.0f)); // parent's offset composed in
    CHECK(world.m[3][1] == doctest::Approx(5.0f));  // the authored local, relative to it
}

namespace
{
    // How many times `entity` is in `moved`.
    usize Count(Span<const EntityHandle> moved, EntityHandle entity)
    {
        usize count = 0;
        for (const EntityHandle listed : moved)
            count += listed == entity ? 1u : 0u;
        return count;
    }
}

TEST_CASE("moved list: an entity moved in two updates before one read is listed once, with its subtree")
{
    Scene scene{DefaultAllocator()};
    const EntityHandle parent = scene.CreateEntity();
    const EntityHandle child = scene.CreateEntity();
    const EntityHandle still = scene.CreateEntity();
    scene.SetParent(child, parent);
    scene.UpdateTransforms(); // settled before the list exists: nothing to report
    const Scene::ChangeListId list = scene.AddMovedList();
    CHECK(list.IsValid());
    CHECK(scene.Moved(list).IsEmpty());

    scene.SetLocalPosition(parent, Float3{1, 0, 0});
    scene.UpdateTransforms();
    scene.SetLocalPosition(parent, Float3{2, 0, 0});
    scene.UpdateTransforms();
    CHECK(Count(scene.Moved(list), parent) == 1u);
    CHECK(Count(scene.Moved(list), child) == 1u); // moved with its parent
    CHECK(Count(scene.Moved(list), still) == 0u);
    CHECK(scene.Moved(list).Size() == 2u);

    scene.ClearMoved(list);
    CHECK(scene.Moved(list).IsEmpty());
    scene.UpdateTransforms(); // nothing moved
    CHECK(scene.Moved(list).IsEmpty());
    scene.SetLocalPosition(child, Float3{0, 1, 0});
    scene.UpdateTransforms();
    REQUIRE(scene.Moved(list).Size() == 1u); // listed again once cleared
    CHECK(scene.Moved(list)[0] == child);
}

TEST_CASE("moved list: an update from outside the frame loses nothing a consumer reads once a frame")
{
    Scene scene{DefaultAllocator()};
    const EntityHandle first = scene.CreateEntity();
    const EntityHandle second = scene.CreateEntity();
    const Scene::ChangeListId list = scene.AddMovedList();
    scene.SetLocalPosition(first, Float3{1, 0, 0});
    scene.UpdateTransforms(); // a tool's update between two frames
    scene.SetLocalPosition(second, Float3{1, 0, 0});
    scene.UpdateTransforms(); // the frame's: the per-frame list now holds only `second`
    CHECK(scene.TransformsUpdatedThisFrame().Size() == 1u);
    CHECK(Count(scene.Moved(list), first) == 1u);
    CHECK(Count(scene.Moved(list), second) == 1u);
}

TEST_CASE("moved list: a destroyed entity's entry reads as invalid, and its slot's next entity is listed afresh")
{
    Scene scene{DefaultAllocator()};
    const EntityHandle gone = scene.CreateEntity();
    const Scene::ChangeListId list = scene.AddMovedList();
    scene.SetLocalPosition(gone, Float3{1, 0, 0});
    scene.UpdateTransforms();
    scene.DestroyEntity(gone);
    const EntityHandle next = scene.CreateEntity(); // takes the freed slot
    REQUIRE(next.index == gone.index);
    scene.SetLocalPosition(next, Float3{2, 0, 0});
    scene.UpdateTransforms();
    REQUIRE(scene.Moved(list).Size() == 2u);
    CHECK_FALSE(scene.IsValid(scene.Moved(list)[0])); // the destroyed one, never read as `next`
    CHECK(scene.Moved(list)[1] == next);
}

TEST_CASE("moved list: lists are independent, a removed one is reused, and an unknown id reads empty")
{
    Scene scene{DefaultAllocator()};
    const EntityHandle entity = scene.CreateEntity();
    const Scene::ChangeListId a = scene.AddMovedList();
    const Scene::ChangeListId b = scene.AddMovedList();
    CHECK(a != b);
    scene.SetLocalPosition(entity, Float3{1, 0, 0});
    scene.UpdateTransforms();
    scene.ClearMoved(a);
    CHECK(scene.Moved(a).IsEmpty());
    CHECK(scene.Moved(b).Size() == 1u); // b's reader has not read yet

    scene.RemoveMovedList(a);
    CHECK(scene.Moved(a).IsEmpty());
    const Scene::ChangeListId again = scene.AddMovedList();
    CHECK(again == a); // the slot reused, starting empty
    CHECK(scene.Moved(again).IsEmpty());
    CHECK(scene.Moved(Scene::ChangeListId{}).IsEmpty());
    scene.ClearMoved(Scene::ChangeListId{}); // harmless
}

TEST_CASE("activity list: an ancestor made inactive lists its subtree, each once, and one already inactive is not listed")
{
    Scene scene{DefaultAllocator()};
    const EntityHandle root = scene.CreateEntity();
    const EntityHandle child = scene.CreateEntity();
    const EntityHandle grandchild = scene.CreateEntity();
    const EntityHandle off = scene.CreateEntity();
    scene.SetParent(child, root);
    scene.SetParent(grandchild, child);
    scene.SetParent(off, root);
    scene.SetActive(off, false); // inactive on its own already
    const Scene::ChangeListId list = scene.AddActivityList();
    CHECK(scene.ActivityChanged(list).IsEmpty());

    scene.SetActive(root, false);
    CHECK(scene.ActivityChanged(list).Size() == 3u); // root, child, grandchild; not `off`
    CHECK(Count(scene.ActivityChanged(list), grandchild) == 1u);
    CHECK(Count(scene.ActivityChanged(list), off) == 0u);
    scene.SetActive(root, true); // flipped back before the read: still listed once
    CHECK(scene.ActivityChanged(list).Size() == 3u);
    CHECK(scene.IsEffectivelyActive(grandchild));

    scene.ClearActivityChanged(list);
    scene.SetActive(root, true); // no change: nothing listed
    CHECK(scene.ActivityChanged(list).IsEmpty());
}

TEST_CASE("activity list: a reparent under an inactive parent lists the entity, and out from under one lists it again")
{
    Scene scene{DefaultAllocator()};
    const EntityHandle hidden = scene.CreateEntity();
    const EntityHandle mover = scene.CreateEntity();
    scene.SetActive(hidden, false);
    const Scene::ChangeListId list = scene.AddActivityList();
    scene.SetParent(mover, hidden); // no flag of its own changed: OnEntityActiveChanged says nothing
    REQUIRE(scene.ActivityChanged(list).Size() == 1u);
    CHECK(scene.ActivityChanged(list)[0] == mover);
    CHECK_FALSE(scene.IsEffectivelyActive(mover));
    scene.ClearActivityChanged(list);
    scene.SetParent(mover, EntityHandle::Invalid());
    REQUIRE(scene.ActivityChanged(list).Size() == 1u);
    CHECK(scene.IsEffectivelyActive(mover));

    scene.ClearActivityChanged(list);
    scene.SetActive(hidden, true);
    scene.SetActive(hidden, false);
    scene.DestroyEntity(hidden); // listed, then destroyed: its entry reads as invalid
    REQUIRE(scene.ActivityChanged(list).Size() == 1u);
    CHECK_FALSE(scene.IsValid(scene.ActivityChanged(list)[0]));
}
