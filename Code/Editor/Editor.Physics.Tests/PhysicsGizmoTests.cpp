// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The physics gizmos the scene editor draws under "Show Colliders": a rigid body's shape, a
// compound child's, a character's capsule and a joint, from component data with no world.

#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import foundation.render; // debug::DebugDraw
import foundation.physics; // ShapeKind
import engine.physics;     // the components and their managers
import editor.core;
import editor.scene;
import editor.physics;

using namespace foundation::core;
using namespace editor;

TEST_CASE("physics gizmos: four renderers, one per physics component, and a provider the editor asks")
{
    GizmoRendererRegistry registry;
    AddPhysicsGizmos(registry);
    CHECK(registry.Count() == 4u);
    CHECK(registry.Find(&TypeOf<engine::physics::RigidBodyComponent>()) != nullptr);
    CHECK(registry.Find(&TypeOf<engine::physics::ColliderComponent>()) != nullptr);
    CHECK(registry.Find(&TypeOf<engine::physics::CharacterComponent>()) != nullptr);
    CHECK(registry.Find(&TypeOf<engine::physics::JointComponent>()) != nullptr);

    RegisterPhysicsSceneEditor();
    RegisterPhysicsSceneEditor(); // once, however often asked
    GizmoRendererRegistry page;
    GizmoRendererProviders::Get().AddTo(page);
    CHECK(page.Find(&TypeOf<engine::physics::RigidBodyComponent>()) != nullptr);
    usize bodyExtras = 0;
    InspectorExtrasRegistry::Get().ForEach(TypeOf<engine::physics::RigidBodyComponent>(),
                                           [&](const InspectorExtrasProvider&) { ++bodyExtras; });
    CHECK(bodyExtras == 2u); // the no-collider note and the backend note
    UnregisterPhysicsSceneEditor();
    GizmoRendererRegistry after;
    GizmoRendererProviders::Get().AddTo(after);
    CHECK(after.Find(&TypeOf<engine::physics::RigidBodyComponent>()) == nullptr);
}

// The edit-time physics collider gizmo draws the shape from component data and the entity
// transform, with no physics world. It is gated on the editor's "Show Colliders" toggle
// (ctx.showColliders), which is separate from the runtime PhysicsSceneSettings.debugDraw.
TEST_CASE("component-gizmo: physics collider gizmo draws a box only when Show Colliders is on")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* bodies = scene.AddSystem<engine::physics::RigidBodyComponentManager>();
    const auto e = scene.CreateEntity(u8"Box");
    engine::physics::RigidBodyComponent& body = bodies->Add(e);
    body.shape = foundation::physics::ShapeKind::Box;
    body.halfExtents = Float3{1.0f, 2.0f, 0.5f};

    foundation::render::debug::DebugDraw dd;
    PhysicsColliderGizmoRenderer renderer;
    GizmoContext ctx;
    ctx.scene = &scene;
    ctx.debug = &dd;

    // Off: nothing is drawn (no world is needed either way; this is pure shape data).
    ctx.showColliders = false;
    renderer.Draw(bodies->GetComponentInstance(e), e, ctx);
    CHECK_FALSE(dd.HasAnyDraws());

    // On: the box wireframe lands as line segments (12 edges, 24 vertices).
    ctx.showColliders = true;
    renderer.Draw(bodies->GetComponentInstance(e), e, ctx);
    CHECK(dd.LineVertices().Size() > 0);
}

// The edit-time joint gizmo draws from component data and transforms, with no physics world. The
// anchor cross always draws; a link line draws only for a resolved explicit target (a nil target
// means the ancestor or the world and draws nothing); the axis arrow draws only for the hinge and
// slider kinds. It shares the "Show Colliders" gate with the collider gizmos.
TEST_CASE("component-gizmo: joint gizmo - gated, anchor-only for a nil target, hinge adds the axis")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* joints = scene.AddSystem<engine::physics::JointComponentManager>();
    const auto e = scene.CreateEntity(u8"Jointed");
    engine::physics::JointComponent& joint = joints->Add(e);
    // Defaults: kind = Fixed and a nil targetEntity, so only the anchor draws (no link, no axis).

    foundation::render::debug::DebugDraw dd;
    JointGizmoRenderer renderer;
    GizmoContext ctx;
    ctx.scene = &scene;
    ctx.debug = &dd;

    // Off: nothing is drawn.
    ctx.showColliders = false;
    renderer.Draw(joints->GetComponentInstance(e), e, ctx);
    CHECK_FALSE(dd.HasAnyDraws());

    // On, nil target, Fixed kind: the anchor cross alone lands (non-empty).
    ctx.showColliders = true;
    renderer.Draw(joints->GetComponentInstance(e), e, ctx);
    CHECK(dd.HasAnyDraws());
    const usize anchorOnly = dd.LineVertices().Size();
    CHECK(anchorOnly > 0u);

    // Hinge kind: the rotation-axis arrow draws in addition to the cross (strictly more line
    // vertices).
    dd.Clear();
    joint.kind = foundation::physics::JointKind::Hinge;
    renderer.Draw(joints->GetComponentInstance(e), e, ctx);
    CHECK(dd.LineVertices().Size() > anchorOnly);
}

// The edit-time character-controller capsule draws from radius, halfHeight and the entity
// transform, with no live CharacterVirtual. It shares the "Show Colliders" gate with the collider
// gizmos.
TEST_CASE("component-gizmo: character capsule draws only when Show Colliders is on")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* characters = scene.AddSystem<engine::physics::CharacterComponentManager>();
    const auto e = scene.CreateEntity(u8"Hero");
    (void)characters->Add(e); // defaults: radius 0.35, halfHeight 0.55

    foundation::render::debug::DebugDraw dd;
    CharacterColliderGizmoRenderer renderer;
    GizmoContext ctx;
    ctx.scene = &scene;
    ctx.debug = &dd;

    // Off: nothing is drawn.
    ctx.showColliders = false;
    renderer.Draw(characters->GetComponentInstance(e), e, ctx);
    CHECK_FALSE(dd.HasAnyDraws());

    // On: the capsule wireframe lands as line segments.
    ctx.showColliders = true;
    renderer.Draw(characters->GetComponentInstance(e), e, ctx);
    CHECK(dd.HasAnyDraws());
    CHECK(dd.LineVertices().Size() > 0);
}

// The edit-time compound-child collider (ColliderComponent). The runtime folds descendant
// colliders into the ancestor body, so "Show Colliders" draws them at each child's own transform
// too; a rig that showed only the root shape would look as if its children were not registered.
TEST_CASE("component-gizmo: child collider draws its wireframe only when Show Colliders is on")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* colliders = scene.AddSystem<engine::physics::ColliderComponentManager>();
    const auto parent = scene.CreateEntity(u8"Body");
    const auto child = scene.CreateEntity(u8"Fist");
    scene.SetParent(child, parent);
    engine::physics::ColliderComponent& collider = colliders->Add(child);
    collider.shape = foundation::physics::ShapeKind::Box;
    collider.halfExtents = Float3{0.25f, 0.25f, 0.25f};

    foundation::render::debug::DebugDraw dd;
    ChildColliderGizmoRenderer renderer;
    GizmoContext ctx;
    ctx.scene = &scene;
    ctx.debug = &dd;

    // Off: nothing is drawn.
    ctx.showColliders = false;
    renderer.Draw(colliders->GetComponentInstance(child), child, ctx);
    CHECK_FALSE(dd.HasAnyDraws());

    // On: the child's box wireframe lands as line segments.
    ctx.showColliders = true;
    renderer.Draw(colliders->GetComponentInstance(child), child, ctx);
    CHECK(dd.HasAnyDraws());
    CHECK(dd.LineVertices().Size() > 0);
}

// The physics gizmos of an effectively inactive entity draw dimmed (uniform gray) rather than
// being skipped, because knowing that the simulation will ignore the entity is useful. The
// registry's DrawEntity sets ctx.entityEffectivelyActive from the scene.
TEST_CASE("component-gizmo: an inactive entity's collider draws dimmed gray, not skipped")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* bodies = scene.AddSystem<engine::physics::RigidBodyComponentManager>();
    const auto e = scene.CreateEntity(u8"Box");
    engine::physics::RigidBodyComponent& body = bodies->Add(e);
    body.shape = foundation::physics::ShapeKind::Box;
    body.motion = foundation::physics::MotionKind::Dynamic; // active color is green (R != G)

    GizmoRendererRegistry registry;
    AddPhysicsGizmos(registry);
    foundation::render::debug::DebugDraw dd;
    GizmoContext ctx;
    ctx.scene = &scene;
    ctx.debug = &dd;
    ctx.showColliders = true;

    scene.SetActive(e, false);
    registry.DrawEntity(e, /*selected*/ true, ctx);
    REQUIRE(dd.LineVertices().Size() > 0); // dimmed, not skipped
    const u32 packed = dd.LineVertices()[0].color;
    const u32 r = packed & 0xFFu;
    const u32 g = (packed >> 8) & 0xFFu;
    const u32 b = (packed >> 16) & 0xFFu;
    CHECK(r == g); // uniform gray is the dim color, not the dynamic green
    CHECK(g == b);

    // Re-activated: back to the normal (non-gray) palette.
    scene.SetActive(e, true);
    foundation::render::debug::DebugDraw dd2;
    ctx.debug = &dd2;
    registry.DrawEntity(e, /*selected*/ true, ctx);
    REQUIRE(dd2.LineVertices().Size() > 0);
    const u32 active = dd2.LineVertices()[0].color;
    CHECK(((active & 0xFFu) != ((active >> 8) & 0xFFu))); // green: R != G
}

// DrawScene, what the viewport draws a scene's gizmos with: the selection's every gizmo, and the
// rest's only from the renderers that draw unselected and are on, each over its own component's
// owners. A renderer whose toggle is off is never asked, which is what keeps a scene of forty
// thousand meshes from paying for gizmos it does not draw.
TEST_CASE("component-gizmo: DrawScene draws each collider once, and none with Show Colliders off")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* bodies = scene.AddSystem<engine::physics::RigidBodyComponentManager>();
    Array<foundation::scene::EntityHandle> boxes;
    for (int i = 0; i < 3; ++i)
    {
        const auto e = scene.CreateEntity(u8"Box");
        engine::physics::RigidBodyComponent& body = bodies->Add(e);
        body.shape = foundation::physics::ShapeKind::Box;
        boxes.PushBack(e);
    }
    for (int i = 0; i < 50; ++i)
    {
        (void)scene.CreateEntity(u8"Empty"); // entities with nothing to draw
    }
    GizmoRendererRegistry registry;
    AddPhysicsGizmos(registry);
    GizmoContext ctx;
    ctx.showColliders = true;

    // One box's wireframe, as the selection path draws it.
    foundation::render::debug::DebugDraw one;
    ctx.scene = &scene;
    ctx.debug = &one;
    registry.DrawEntity(boxes[0], /*selected*/ true, ctx);
    const usize perBox = one.LineVertices().Size();
    REQUIRE(perBox > 0);

    // Nothing selected: every box from the unselected pass.
    foundation::render::debug::DebugDraw all;
    ctx.debug = &all;
    registry.DrawScene(scene, Span<const Guid>{}, ctx);
    CHECK(all.LineVertices().Size() == 3 * perBox);

    // One selected: drawn by the selection's pass and passed by in the other, so still once each.
    const Guid chosen[] = {scene.GetEntityId(boxes[1])};
    foundation::render::debug::DebugDraw withSelection;
    ctx.debug = &withSelection;
    registry.DrawScene(scene, Span<const Guid>{chosen, 1}, ctx);
    CHECK(withSelection.LineVertices().Size() == 3 * perBox);

    // An inactive one still draws (dimmed): the pass sets entityEffectivelyActive per owner.
    scene.SetActive(boxes[2], false);
    foundation::render::debug::DebugDraw dimmed;
    ctx.debug = &dimmed;
    registry.DrawScene(scene, Span<const Guid>{}, ctx);
    CHECK(dimmed.LineVertices().Size() == 3 * perBox);
    scene.SetActive(boxes[2], true);

    // Show Colliders off: nothing, selected or not.
    ctx.showColliders = false;
    foundation::render::debug::DebugDraw none;
    ctx.debug = &none;
    registry.DrawScene(scene, Span<const Guid>{chosen, 1}, ctx);
    CHECK_FALSE(none.HasAnyDraws());
}

// The capsule gizmo draws as a capsule (two cap spheres and four side lines), not as a sphere
// inside a bounding box.
TEST_CASE("component-gizmo: the capsule collider draws cap spheres + side lines, not a box")
{
    foundation::scene::Scene scene{DefaultAllocator()};
    auto* bodies = scene.AddSystem<engine::physics::RigidBodyComponentManager>();
    const auto e = scene.CreateEntity(u8"Cap");
    engine::physics::RigidBodyComponent& body = bodies->Add(e);
    body.shape = foundation::physics::ShapeKind::Capsule;
    body.radius = 0.5f;
    body.halfHeight = 1.0f;

    foundation::render::debug::DebugDraw dd;
    PhysicsColliderGizmoRenderer renderer;
    GizmoContext ctx;
    ctx.scene = &scene;
    ctx.debug = &dd;
    ctx.showColliders = true;
    renderer.Draw(bodies->GetComponentInstance(e), e, ctx);

    // Two wire spheres are far more segments than a 12-edge box (24 vertices). The four side
    // lines are vertical: at least 8 vertices sit at exactly +-halfHeight on Y with |x| == radius
    // or |z| == radius.
    CHECK(dd.LineVertices().Size() > 100u);
    usize sideVerts = 0;
    for (const auto& v : dd.LineVertices())
    {
        const bool atCapY = v.position.y == doctest::Approx(1.0f).epsilon(0.001) ||
                            v.position.y == doctest::Approx(-1.0f).epsilon(0.001);
        const bool onRim = Abs(Abs(v.position.x) - 0.5f) < 0.001f ||
                           Abs(Abs(v.position.z) - 0.5f) < 0.001f;
        if (atCapY && onRim)
        {
            ++sideVerts;
        }
    }
    CHECK(sideVerts >= 8u); // the four side lines' endpoints (plus any coincident ring verts)
}

