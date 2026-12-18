// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Engine::Render tests: a point on the view becomes the world ray under it (ViewRay), perspective
// and orthographic, and scene.render picks the entity whose drawn surface is under a point.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import foundation.geometry;
import foundation.render;
import engine.render;

using namespace foundation::core;
using namespace engine::render;
namespace scene = foundation::scene;
namespace geometry = foundation::geometry;

namespace
{
    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-3f; }

    // A scene with its primary camera at (0, 0, 5), looking down -z (the engine's forward).
    CameraComponent& AddCamera(scene::Scene& world)
    {
        auto* cameras = world.AddSystem<CameraComponentManager>();
        const scene::EntityHandle eye = world.CreateEntity(u8"camera");
        world.SetLocalPosition(eye, Float3{0, 0, 5});
        CameraComponent& camera = cameras->Add(eye);
        camera.aspect = 1.0f;
        return camera;
    }
}

TEST_CASE("view ray: a perspective view's centre looks ahead and its corner along the frustum's edge")
{
    scene::Scene world(DefaultAllocator(), u8"world");
    CameraComponent& camera = AddCamera(world);
    camera.fovYRadians = kPi * 0.5f; // 90 degrees: the corner ray leans 45 degrees each way
    world.UpdateTransforms();
    foundation::render::ViewCamera view;
    REQUIRE(ExtractPrimaryCamera(world, view));

    f32 reach = 0.0f;
    const Ray centre = foundation::render::ViewRay(view, Float2{0.5f, 0.5f}, reach);
    CHECK(Near(centre.origin.x, 0.0f));
    CHECK(Near(centre.origin.y, 0.0f));
    CHECK(Near(centre.origin.z, 5.0f - camera.nearZ)); // from the near plane
    CHECK(Near(centre.direction.z, -1.0f));
    CHECK(reach == doctest::Approx(camera.farZ - camera.nearZ).epsilon(1e-3));

    // The top right corner: right, up and ahead in equal parts.
    const Ray corner = foundation::render::ViewRay(view, Float2{1.0f, 0.0f});
    const f32 third = 1.0f / Sqrt(3.0f);
    CHECK(Near(corner.direction.x, third));
    CHECK(Near(corner.direction.y, third));
    CHECK(Near(corner.direction.z, -third));
    CHECK(Near(Length(corner.direction), 1.0f));
}

TEST_CASE("view ray: an orthographic view's rays are parallel, spread over its width and height")
{
    scene::Scene world(DefaultAllocator(), u8"world");
    CameraComponent& camera = AddCamera(world);
    camera.projection = CameraProjection::Orthographic;
    camera.orthoHeight = 4.0f;
    world.UpdateTransforms();
    foundation::render::ViewCamera view;
    REQUIRE(ExtractPrimaryCamera(world, view, nullptr, 2.0f)); // drawn twice as wide as high

    // The top right corner: half the width (4) across, half the height (2) up, straight ahead.
    const Ray corner = foundation::render::ViewRay(view, Float2{1.0f, 0.0f});
    CHECK(Near(corner.origin.x, 4.0f));
    CHECK(Near(corner.origin.y, 2.0f));
    CHECK(Near(corner.direction.x, 0.0f));
    CHECK(Near(corner.direction.y, 0.0f));
    CHECK(Near(corner.direction.z, -1.0f));
    // The bottom left: the other way, the same direction.
    const Ray opposite = foundation::render::ViewRay(view, Float2{0.0f, 1.0f});
    CHECK(Near(opposite.origin.x, -4.0f));
    CHECK(Near(opposite.origin.y, -2.0f));
    CHECK(Near(opposite.direction.z, -1.0f));
    // A point past the view (over a letterbox bar) is a ray past its edge.
    CHECK(foundation::render::ViewRay(view, Float2{1.5f, 0.5f}).origin.x > 4.0f);
}

TEST_CASE("view ray: scene.render picks what is drawn under a point, and nothing past it")
{
    scene::Scene world(DefaultAllocator(), u8"world");
    AddCamera(world).fovYRadians = kPi * 0.5f;
    auto* meshes = world.AddSystem<MeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 2.0f); // faces at +-1
    // A cube straight ahead, its near face at z = -1, six from the eye.
    const scene::EntityHandle box = world.CreateEntity(u8"box");
    meshes->Add(box).mesh = cube;
    world.UpdateTransforms();
    const SceneRenderFacade render{&world};

    // With no frame drawn, the camera's own aspect stands in.
    const Ray ray = render.viewRay(Float2{0.5f, 0.5f});
    CHECK(Near(ray.direction.z, -1.0f));

    const SurfaceHit hit = render.pick(Float2{0.5f, 0.5f});
    REQUIRE(hit.hit);
    CHECK(hit.entity().Handle() == box);
    CHECK(hit.position.z == doctest::Approx(1.0f));
    CHECK(hit.normal.z == doctest::Approx(1.0f));
    CHECK(hit.distance == doctest::Approx(4.0f - 0.1f)); // from the near plane at z = 4.9

    // The corner looks past the cube.
    const SurfaceHit past = render.pick(Float2{0.0f, 0.0f});
    CHECK_FALSE(past.hit);
    CHECK_FALSE(past.entity().isValid());

    // A hidden mesh is not under the pointer.
    meshes->Edit(box)->visible = false;
    CHECK_FALSE(render.pick(Float2{0.5f, 0.5f}).hit);
}
