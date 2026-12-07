// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// engine.physics tests: the scene integration, headless. Component-driven body building
// (including hierarchy compounding), the fixed-step sync, render-frame interpolation between
// fixed poses, kinematic scene-follow, and play-cycle teardown.

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include <cmath>

import foundation.core;
import foundation.scene;
import foundation.scene.resource; // SerializeScene (the wire round-trip test)
import foundation.physics;
import foundation.physics.jolt; // the Jolt backend
import foundation.physics.resource;
import foundation.heightfield;
import foundation.heightfield.resource; // kHeightfieldResourceModule (the domain owns it)
import engine.domain;
import engine.physics;
import foundation.script;
import foundation.script.facades; // ExtraFacadeNames (the behavior-prelude facade list)
import foundation.xml;               // XmlDocument (a version 1 settings block)
import foundation.xml.serialization; // XmlSerializer

using namespace foundation::core;
using namespace engine::physics;
using namespace foundation::physics;
namespace scene = foundation::scene;

namespace
{
    struct PlayScene
    {
        scene::Scene scene{DefaultAllocator(), u8"physics-test"};
        PhysicsSceneSystem* physics = nullptr;

        PlayScene()
        {
            RegisterPhysicsComponentReflection();
            scene.AddSystem<RigidBodyComponentManager>();
            scene.AddSystem<ColliderComponentManager>();
            physics = scene.AddSystem<PhysicsSceneSystem>();
        }

        scene::EntityHandle AddFloor()
        {
            scene::EntityHandle e = scene.CreateEntity(u8"floor");
            scene.SetLocalPosition(e, Float3{0.0f, -0.5f, 0.0f});
            RigidBodyComponent& body = scene.GetSystem<RigidBodyComponentManager>()->Add(e);
            body.motion = MotionKind::Static;
            body.layer = PhysicsLayer::Static;
            body.halfExtents = Float3{50.0f, 0.5f, 50.0f};
            return e;
        }

        scene::EntityHandle AddBox(f32 y, MotionKind motion = MotionKind::Dynamic)
        {
            scene::EntityHandle e = scene.CreateEntity(u8"box");
            scene.SetLocalPosition(e, Float3{0.0f, y, 0.0f});
            RigidBodyComponent& body = scene.GetSystem<RigidBodyComponentManager>()->Add(e);
            body.motion = motion;
            body.layer = motion == MotionKind::Static      ? PhysicsLayer::Static
                         : motion == MotionKind::Kinematic ? PhysicsLayer::Kinematic
                                                           : PhysicsLayer::Dynamic;
            return e;
        }

        void Start()
        {
            scene.UpdateTransforms(); // world matrices current before body building
            scene.Start();
            scene.SetSimulationEnabled(true);
        }

        void Step(int steps = 1)
        {
            for (int i = 0; i < steps; ++i)
            {
                scene.FixedUpdate(1.0f / 60.0f);
            }
        }
    };
}

namespace
{
    // A backend of its own id that runs Jolt's worlds, counting the worlds it makes.
    class CountingBackend final : public IPhysicsBackend
    {
    public:
        [[nodiscard]] StringView Id() const override { return u8"counting"; }
        [[nodiscard]] PhysicsFeatures Features() const override { return PhysicsFeatures{}; }
        [[nodiscard]] UniquePtr<IPhysicsWorld> CreateWorld(const PhysicsWorldSettings& settings, IAllocator& allocator) override
        {
            ++made;
            return MakeUnique<PhysicsWorld>(allocator, allocator, settings);
        }
        [[nodiscard]] bool CookConvexHull(Span<const Float3>, f32, CookedShape&) override { return false; }
        [[nodiscard]] bool CookTriangleMesh(Span<const Float3>, Span<const u32>, Span<const u32>, CookedShape&) override
        {
            return false;
        }
        int made = 0;
    };
}

TEST_CASE("physics.scene: a scene's world comes from the active backend")
{
    PhysicsBackends& backends = PhysicsBackends::Get();
    REQUIRE(ActivePhysicsBackend(DefaultAllocator()) != nullptr); // the engine's own when none is
    const String before(backends.Active()->Id());
    backends.Register(MakeUnique<CountingBackend>(DefaultAllocator()));
    auto* counting = static_cast<CountingBackend*>(backends.Find(u8"counting"));
    REQUIRE(backends.SetActive(u8"counting"));
    {
        PlayScene play;
        (void)play.AddFloor();
        (void)play.AddBox(3.0f);
        play.Start();
        CHECK(counting->made == 1);
        REQUIRE(play.physics->World() != nullptr);
        CHECK(play.physics->World()->BodyCount() == 2u);
    }
    REQUIRE(backends.SetActive(before.AsView()));
    CHECK(backends.Unregister(u8"counting"));
}

namespace
{
    // A backend that runs Jolt's worlds but claims none of the features only some backends have.
    class PlainBackend final : public IPhysicsBackend
    {
    public:
        [[nodiscard]] StringView Id() const override { return u8"plain"; }
        [[nodiscard]] PhysicsFeatures Features() const override
        {
            PhysicsFeatures features;
            features.jointKinds = 1u << static_cast<u32>(JointKind::Fixed);
            return features;
        }
        [[nodiscard]] UniquePtr<IPhysicsWorld> CreateWorld(const PhysicsWorldSettings& settings, IAllocator& allocator) override
        {
            return MakeUnique<PhysicsWorld>(allocator, allocator, settings);
        }
        [[nodiscard]] bool CookConvexHull(Span<const Float3>, f32, CookedShape&) override { return false; }
        [[nodiscard]] bool CookTriangleMesh(Span<const Float3>, Span<const u32>, Span<const u32>, CookedShape&) override
        {
            return false;
        }
    };
}

TEST_CASE("physics.scene: what a backend lacks is said, left out or made without, never half made")
{
    const PhysicsFeatures none = PlainBackend{}.Features();
    PhysicsFeatures all = none;
    all.characterController = all.continuousCollision = all.heightfields = all.planes = true;
    all.jointKinds = PhysicsFeatures::AllJoints();
    RigidBodyComponent planeBody;
    planeBody.shape = ShapeKind::Plane;
    RigidBodyComponent fast;
    fast.continuousCollision = true;
    ColliderComponent field;
    field.shape = ShapeKind::Heightfield;
    JointComponent hinge;
    hinge.kind = JointKind::Hinge;
    JointComponent fixed;
    CHECK(RigidBodyUnsupported(u8"plain", none, planeBody) == String(u8"The 'plain' physics backend has no plane shape: this body is left out."));
    CHECK(RigidBodyUnsupported(u8"plain", none, fast) == String(u8"The 'plain' physics backend has no continuous collision: this body runs without it."));
    CHECK(ColliderUnsupported(u8"plain", none, field) == String(u8"The 'plain' physics backend has no heightfield shape: this collider is left out."));
    CHECK(JointUnsupported(u8"plain", none, hinge) == String(u8"The 'plain' physics backend has no hinge joint: this joint is not made."));
    CHECK(JointUnsupported(u8"plain", none, fixed).IsEmpty());
    CHECK(CharacterUnsupported(u8"plain", none) == String(u8"The 'plain' physics backend has no character controller: this character is not made."));
    CHECK(RigidBodyUnsupported(u8"all", all, planeBody).IsEmpty());
    CHECK(RigidBodyUnsupported(u8"all", all, fast).IsEmpty());
    CHECK(ColliderUnsupported(u8"all", all, field).IsEmpty());
    CHECK(JointUnsupported(u8"all", all, hinge).IsEmpty());
    CHECK(CharacterUnsupported(u8"all", all).IsEmpty());

    PhysicsBackends& backends = PhysicsBackends::Get();
    REQUIRE(ActivePhysicsBackend(DefaultAllocator()) != nullptr);
    const String before(backends.Active()->Id());
    backends.Register(MakeUnique<PlainBackend>(DefaultAllocator()));
    REQUIRE(backends.SetActive(u8"plain"));
    {
        PlayScene play;
        play.scene.AddSystem<JointComponentManager>();
        play.scene.AddSystem<CharacterComponentManager>();
        auto* bodies = play.scene.GetSystem<RigidBodyComponentManager>();
        // A plane body: left out.
        const scene::EntityHandle ground = play.scene.CreateEntity(u8"plane ground");
        RigidBodyComponent& groundBody = bodies->Add(ground);
        groundBody.motion = MotionKind::Static;
        groundBody.layer = PhysicsLayer::Static;
        groundBody.shape = ShapeKind::Plane;
        // A box body with a plane collider under it: the box alone.
        const scene::EntityHandle crate = play.AddBox(3.0f, MotionKind::Static);
        const scene::EntityHandle flat = play.scene.CreateEntity(u8"flat");
        play.scene.SetParent(flat, crate);
        play.scene.GetSystem<ColliderComponentManager>()->Add(flat).shape = ShapeKind::Plane;
        // A fast body: made, without continuous collision.
        const scene::EntityHandle bullet = play.AddBox(6.0f);
        bodies->Edit(bullet)->continuousCollision = true;
        // A hinge to the world, and a fixed joint: the hinge not made.
        const scene::EntityHandle door = play.AddBox(9.0f);
        play.scene.GetSystem<JointComponentManager>()->Add(door).kind = JointKind::Hinge;
        const scene::EntityHandle post = play.AddBox(12.0f);
        play.scene.GetSystem<JointComponentManager>()->Add(post).kind = JointKind::Fixed;
        // A character: not made.
        const scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
        play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
        play.Start();
        play.Step(2);

        CHECK_FALSE(bodies->Get(ground)->body.IsValid());
        CHECK(bodies->Get(crate)->body.IsValid());
        CHECK(bodies->Get(bullet)->body.IsValid());
        CHECK_FALSE(play.scene.GetSystem<JointComponentManager>()->Get(door)->joint.IsValid());
        CHECK(play.scene.GetSystem<JointComponentManager>()->Get(post)->joint.IsValid());
        const CharacterComponent* character = play.scene.GetSystem<CharacterComponentManager>()->Get(hero);
        CHECK_FALSE(character->character.IsValid());
        CHECK_FALSE(character->grounded()); // a script reads the failure value
    }
    REQUIRE(backends.SetActive(before.AsView()));
    CHECK(backends.Unregister(u8"plain"));
}

TEST_CASE("physics.scene: components build bodies at Start; dynamics fall and land")
{
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle box = play.AddBox(5.0f);
    play.Start();
    REQUIRE(play.physics->World() != nullptr);
    CHECK(play.physics->World()->BodyCount() == 2u);

    play.Step(240);
    play.physics->ApplyInterpolation(1.0f); // write final poses to the scene
    play.scene.UpdateTransforms();
    const Float3 rest = play.scene.GetWorldPosition(box);
    CHECK(rest.y == doctest::Approx(0.5f).epsilon(0.05));

    // Stop tears the world down and clears handles.
    play.scene.Stop();
    CHECK(play.physics->World() == nullptr);
    CHECK_FALSE(play.scene.GetSystem<RigidBodyComponentManager>()->Get(box)->body.IsValid());
}

TEST_CASE("physics.scene: interpolation blends between the last two fixed poses")
{
    PlayScene play;
    const scene::EntityHandle box = play.AddBox(10.0f); // free fall, no floor
    play.Start();
    play.Step(30); // let it pick up speed

    const RigidBodyComponent* body = play.scene.GetSystem<RigidBodyComponentManager>()->Get(box);
    REQUIRE(body != nullptr);
    const f32 prevY = body->prevPosition.y;
    const f32 currY = body->currPosition.y;
    REQUIRE(prevY > currY); // falling

    // The production order, done by hand here: interpolation (physics subsystem, -600), then
    // Scene::Update's UpdateTransforms.
    play.physics->ApplyInterpolation(0.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(prevY).epsilon(0.001));
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(currY).epsilon(0.001));
    play.physics->ApplyInterpolation(0.5f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y ==
          doctest::Approx((prevY + currY) * 0.5f).epsilon(0.001));
}

TEST_CASE("physics.scene: kinematic bodies follow the scene; dynamics rest on them")
{
    PlayScene play;
    const scene::EntityHandle platform = play.AddBox(0.0f, MotionKind::Kinematic);
    const scene::EntityHandle rider = play.AddBox(1.5f);
    play.Start();

    // Land the rider on the platform, then slide the platform sideways: the rider rides.
    play.Step(120);
    for (int i = 0; i < 120; ++i)
    {
        Transform t = play.scene.GetLocalTransform(platform);
        t.position.x += 2.0f / 120.0f; // 2 units over 2 seconds
        play.scene.SetLocalTransform(platform, t);
        play.scene.UpdateTransforms();
        play.Step(1);
    }
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(rider).x > 1.0f); // dragged along by friction
    CHECK(play.scene.GetWorldPosition(rider).y ==
          doctest::Approx(1.0f).epsilon(0.1)); // platform top 0.5 + half extent
}

TEST_CASE("physics.scene: descendant colliders compound into the ancestor body")
{
    PlayScene play;
    (void)play.AddFloor();
    // An L-piece: the body box at the origin and a child collider offset along +x. A ray
    // proves the child shape is part of the compound.
    const scene::EntityHandle body = play.AddBox(0.5f, MotionKind::Static);
    scene::EntityHandle arm = play.scene.CreateEntity(u8"arm");
    play.scene.SetParent(arm, body);
    play.scene.SetLocalPosition(arm, Float3{2.0f, 0.0f, 0.0f});
    ColliderComponent& extra = play.scene.GetSystem<ColliderComponentManager>()->Add(arm);
    extra.halfExtents = Float3{0.5f, 0.5f, 0.5f};
    play.Start();

    RayHit hit;
    REQUIRE(play.physics->World()->RayCast(Float3{2.0f, 5.0f, 0.0f}, Float3{0.0f, -1.0f, 0.0f},
                                           10.0f, hit));
    CHECK(hit.position.y == doctest::Approx(1.0f).epsilon(0.05)); // the arm's top face
}

TEST_CASE("physics.scene: a scaled body's child colliders keep their world place and size")
{
    // A unit-cube hull, cooked once (the shape a model import's collision carries).
    Array<Float3> corners;
    const f32 ends[2] = {-0.5f, 0.5f};
    for (f32 x : ends)
        for (f32 y : ends)
            for (f32 z : ends)
            {
                corners.PushBack(Float3{x, y, z});
            }
    CookedShape cooked;
    REQUIRE(CookConvexHull(Span<const Float3>(corners.Data(), corners.Size()), cooked));
    RefPtr<CollisionShape> hull = MakeRef<CollisionShape>(DefaultAllocator());
    hull->Assign(cooked);

    // A static body scaled 0.5 (a prefab scaled down), with a child 4 m out along x carrying the
    // cooked cube scaled 2: in the world the child sits 2 m out and is 1 m across (top at 0.5).
    PlayScene play;
    const scene::EntityHandle body = play.scene.CreateEntity(u8"scaled body");
    {
        RigidBodyComponent& rb = play.scene.GetSystem<RigidBodyComponentManager>()->Add(body);
        rb.motion = MotionKind::Static;
        rb.layer = PhysicsLayer::Static;
        rb.halfExtents = Float3{0.01f, 0.01f, 0.01f};
        Transform t = play.scene.GetLocalTransform(body);
        t.scale = Float3{0.5f, 0.5f, 0.5f};
        play.scene.SetLocalTransform(body, t);
    }
    const scene::EntityHandle piece = play.scene.CreateEntity(u8"piece");
    play.scene.SetParent(piece, body);
    {
        Transform t;
        t.position = Float3{4.0f, 0.0f, 0.0f};
        t.scale = Float3{2.0f, 2.0f, 2.0f};
        play.scene.SetLocalTransform(piece, t);
        ColliderComponent& c = play.scene.GetSystem<ColliderComponentManager>()->Add(piece);
        c.shape = ShapeKind::Cooked;
        c.collisionShape = hull;
    }
    play.Start();

    RayHit hit;
    REQUIRE(play.physics->World()->RayCast(Float3{2.0f, 5.0f, 0.0f}, Float3{0.0f, -1.0f, 0.0f},
                                           10.0f, hit));
    CHECK(hit.position.y == doctest::Approx(0.5f).epsilon(0.05)); // its top: 1 m across
    // Nothing where the unscaled offset (4 m) or an unscaled 2 m cube would have reached.
    CHECK_FALSE(play.physics->World()->RayCast(Float3{3.6f, 5.0f, 0.0f}, Float3{0.0f, -1.0f, 0.0f},
                                               10.0f, hit));
}

namespace
{
    // Records the contacts physics posts to the scene, one event to each side.
    struct RecordingListener final : scene::IEntityEventSink
    {
        struct Heard
        {
            scene::Scene* scene = nullptr;
            String name;
            scene::EntityHandle self;
            scene::EntityHandle other;
            usize argCount = 0;
            Float3 normal{0, 0, 0};
            f64 speed = 0.0;
        };
        Array<Heard> contacts;
        void OnEntityEvent(scene::Scene& at, const scene::EntityEvent& e) override
        {
            Heard h;
            h.scene = &at;
            h.name = String(e.name);
            h.self = e.target;
            h.argCount = e.args.Size();
            REQUIRE(!e.args.IsEmpty());
            h.other = e.args[0].Get<scene::EntityHandle>();
            if (e.args.Size() == 4u)
            {
                h.normal = e.args[2].Get<Float3>();
                h.speed = e.args[3].Get<f64>();
            }
            contacts.PushBack(Move(h));
        }
    };
}

TEST_CASE("physics.scene: trigger components raise enter events resolved to entities")
{
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle volume = play.AddBox(2.0f, MotionKind::Kinematic);
    RigidBodyComponent* sensor = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(volume);
    sensor->isTrigger = true;
    sensor->halfExtents = Float3{1.0f, 1.0f, 1.0f};
    const scene::EntityHandle faller = play.AddBox(6.0f);
    play.Start();

    RecordingListener recorder;
    play.scene.AddEntityEventSink(recorder); // packed userData resolves to entities

    // Each side is told, with the other as its argument, and nothing more.
    bool volumeTold = false;
    bool fallerTold = false;
    for (int i = 0; i < 240 && !(volumeTold && fallerTold); ++i)
    {
        play.Step(1);
        for (const RecordingListener::Heard& c : recorder.contacts)
        {
            if (c.name != StringView(kTriggerEnterEvent))
                continue;
            CHECK(c.argCount == 1u);
            volumeTold = volumeTold || (c.self == volume && c.other == faller);
            fallerTold = fallerTold || (c.self == faller && c.other == volume);
        }
    }
    CHECK(volumeTold);
    CHECK(fallerTold);
    play.scene.RemoveEntityEventSink(recorder);
}

TEST_CASE("physics.scene: a real Jolt collision is posted to both entities with the other, the point, "
          "the normal and the speed")
{
    PlayScene play;
    const scene::EntityHandle floor = play.AddFloor();
    const scene::EntityHandle box = play.AddBox(1.4f); // drops onto the floor
    play.Start();

    RecordingListener recorder;
    play.scene.AddEntityEventSink(recorder);

    bool sawBegin = false;
    for (int i = 0; i < 120 && !sawBegin; ++i)
    {
        play.Step(1);
        for (const RecordingListener::Heard& c : recorder.contacts)
        {
            if (c.name != StringView(kContactBeginEvent))
            {
                continue;
            }
            if ((c.self == box && c.other == floor) || (c.self == floor && c.other == box))
            {
                sawBegin = true;
                CHECK(c.scene == &play.scene);
                CHECK(c.argCount == 4u);
                CHECK(c.speed >= 0.0); // approach speed, never negative
                const f32 normalLength = Length(c.normal);
                CHECK(normalLength == doctest::Approx(1.0f).epsilon(0.02)); // unit normal
            }
        }
    }
    CHECK(sawBegin);
    play.scene.RemoveEntityEventSink(recorder);
}

TEST_CASE("physics.scene: cooked collision shape drives a body via the component ref")
{
    // Cook a unit-cube hull, wrap it in a CollisionShape product, and hand it to the
    // component directly (a procedural Ref override): this harness has no content db.
    Array<Float3> corners;
    const f32 ends[2] = {-0.5f, 0.5f};
    for (f32 x : ends)
        for (f32 y : ends)
            for (f32 z : ends)
            {
                corners.PushBack(Float3{x, y, z});
            }
    CookedShape cooked;
    REQUIRE(CookConvexHull(Span<const Float3>(corners.Data(), corners.Size()), cooked));
    RefPtr<CollisionShape> shape = MakeRef<CollisionShape>(DefaultAllocator());
    shape->Assign(cooked);

    PlayScene play;
    play.AddFloor();
    scene::EntityHandle crate = play.AddBox(3.0f);
    {
        RigidBodyComponent* body = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(crate);
        REQUIRE(body != nullptr);
        body->shape = ShapeKind::Cooked;
        body->collisionShape = shape; // Ref direct override
        // Entity scale doubles the cooked hull: rest height = scaled half extent.
        Transform t = play.scene.GetLocalTransform(crate);
        t.scale = Float3{2.0f, 2.0f, 2.0f};
        play.scene.SetLocalTransform(crate, t);
    }
    play.Start();
    play.Step(300);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(crate).y == doctest::Approx(1.0f).epsilon(0.08));
}

TEST_CASE("physics.scene: bodies naming one collision shape share the world's shape, let go with the resource")
{
    Array<Float3> corners;
    const f32 ends[2] = {-0.5f, 0.5f};
    for (f32 x : ends)
        for (f32 y : ends)
            for (f32 z : ends)
            {
                corners.PushBack(Float3{x, y, z});
            }
    CookedShape cooked;
    REQUIRE(CookConvexHull(Span<const Float3>(corners.Data(), corners.Size()), cooked));
    RefPtr<CollisionShape> shape = MakeRef<CollisionShape>(DefaultAllocator());
    shape->Assign(cooked);

    // Two crates over the one resource, the second twice the size.
    PlayScene play;
    play.AddFloor();
    const scene::EntityHandle small = play.AddBox(3.0f);
    const scene::EntityHandle large = play.AddBox(6.0f);
    play.scene.SetLocalPosition(large, Float3{4.0f, 6.0f, 0.0f});
    auto* bodies = play.scene.GetSystem<RigidBodyComponentManager>();
    const scene::EntityHandle crates[] = {small, large};
    for (const scene::EntityHandle crate : crates)
    {
        RigidBodyComponent* body = bodies->Edit(crate);
        REQUIRE(body != nullptr);
        body->shape = ShapeKind::Cooked;
        body->collisionShape = shape;
    }
    Transform t = play.scene.GetLocalTransform(large);
    t.scale = Float3{2.0f, 2.0f, 2.0f};
    play.scene.SetLocalTransform(large, t);
    play.Start();
    CHECK(play.physics->SharedShapeCount() == 1u);
    CHECK(play.physics->World()->ShapeCount() == 1u);
    // Each body's mass is its own: the large crate holds eight times the volume.
    const BodyId smallBody = bodies->Get(small)->body;
    const BodyId largeBody = bodies->Get(large)->body;
    CHECK(play.physics->World()->BodyMass(largeBody) == doctest::Approx(8.0f * play.physics->World()->BodyMass(smallBody)).epsilon(0.02));
    play.Step(300);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(small).y == doctest::Approx(0.5f).epsilon(0.08));
    CHECK(play.scene.GetWorldPosition(large).y == doctest::Approx(1.0f).epsilon(0.08));

    // A new resource for both (as a reload makes): the old one, held by nothing else, is let go.
    RefPtr<CollisionShape> replaced = MakeRef<CollisionShape>(DefaultAllocator());
    replaced->Assign(cooked);
    for (const scene::EntityHandle crate : crates)
    {
        bodies->Edit(crate)->collisionShape = replaced;
    }
    shape = nullptr;
    play.Step(2);
    CHECK(play.physics->SharedShapeCount() == 1u);
    CHECK(play.physics->World()->ShapeCount() == 1u);
    CHECK(bodies->Get(small)->body.IsValid());
    CHECK(bodies->Get(large)->body.IsValid());
}

TEST_CASE("physics.scene: a heightfield collider drives a body via the component ref (no terrain)")
{
    // A flat 65x65 heightfield whose surface sits at world Y = 2, handed to the component directly
    // (no content db, no TerrainComponent): a heightfield collision surface needs no renderer.
    RefPtr<foundation::heightfield::Heightfield> hf = MakeRef<foundation::heightfield::Heightfield>(
        DefaultAllocator(), 65, Float2{64.0f, 64.0f}, 0.0f, 4.0f);
    const foundation::heightfield::Height flat = hf->WorldYToSample(2.0f);
    Span<foundation::heightfield::Height> samples = hf->Samples();
    for (usize i = 0; i < samples.Size(); ++i)
    {
        samples[i] = flat;
    }

    PlayScene play;
    scene::EntityHandle ground = play.scene.CreateEntity(u8"heightfield");
    {
        RigidBodyComponent& gb = play.scene.GetSystem<RigidBodyComponentManager>()->Add(ground);
        gb.motion = MotionKind::Static;
        gb.layer = PhysicsLayer::Static;
        gb.shape = ShapeKind::Heightfield;
        gb.heightfield = hf; // Ref direct override
    }
    scene::EntityHandle box = play.AddBox(10.0f); // dynamic 0.5-half-extent box

    play.Start();
    play.Step(300);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();

    // Rests on the surface (2) plus its half extent (0.5).
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(2.5f).epsilon(0.1));
}

TEST_CASE("physics.scene: a heightfield RigidBody survives a scene serialize round-trip (v2 wire)")
{
    RegisterPhysicsComponentReflection();
    scene::Scene a{DefaultAllocator(), u8"hf-wire"};
    a.AddSystem<RigidBodyComponentManager>();
    scene::EntityHandle e = a.CreateEntity(u8"hf");
    {
        RigidBodyComponent& b = a.GetSystem<RigidBodyComponentManager>()->Add(e);
        b.motion = MotionKind::Static;
        b.layer = PhysicsLayer::Static;
        b.shape = ShapeKind::Heightfield;
    }

    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        scene::SerializeScene(writer, a);
    }
    (void)stream.Seek(0, SeekOrigin::Begin);

    scene::Scene b2{DefaultAllocator(), u8"hf-wire2"};
    b2.AddSystem<RigidBodyComponentManager>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        scene::SerializeScene(reader, b2);
    }

    scene::EntityHandle loaded = b2.FindEntity(a.GetEntityId(e));
    REQUIRE(loaded.IsAssigned());
    RigidBodyComponent* body = b2.GetSystem<RigidBodyComponentManager>()->Edit(loaded);
    REQUIRE(body != nullptr);
    CHECK(body->shape == ShapeKind::Heightfield); // the Heightfield ShapeKind round-trips
}

TEST_CASE("physics.scene: a referenced PhysicalMaterial overrides inline surface fields")
{
    RefPtr<PhysicalMaterial> bouncy = MakeRef<PhysicalMaterial>(DefaultAllocator());
    bouncy->friction = 0.1f;
    bouncy->restitution = 0.9f;

    PlayScene play;
    play.AddFloor();
    scene::EntityHandle ball = play.AddBox(3.0f);
    {
        RigidBodyComponent* body = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(ball);
        REQUIRE(body != nullptr);
        body->restitution = 0.0f; // inline says dead drop...
        body->material = bouncy;  // ...material says bounce
    }
    play.Start();

    // Track the maximum height after the first impact; a dead drop stays about at rest.
    bool impacted = false;
    f32 apex = 0.0f;
    for (int i = 0; i < 600; ++i)
    {
        play.Step();
        play.physics->ApplyInterpolation(1.0f);
        play.scene.UpdateTransforms();
        const f32 y = play.scene.GetWorldPosition(ball).y;
        if (!impacted && y < 0.6f)
        {
            impacted = true;
        }
        else if (impacted)
        {
            apex = y > apex ? y : apex;
        }
    }
    CHECK(apex > 1.0f); // bounced well above the rest height
}

TEST_CASE("physics.scene: a tilted plane entity makes boxes slide downhill")
{
    PlayScene play;
    scene::EntityHandle ground = play.scene.CreateEntity(u8"ramp");
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(ground);
        body.motion = MotionKind::Static;
        body.layer = PhysicsLayer::Static;
        body.shape = ShapeKind::Plane; // entity's local XZ plane; rotation tilts it
        body.friction = 0.0f;
        Transform t = play.scene.GetLocalTransform(ground);
        t.rotation = Quaternion::FromAxisAngle(Float3{0.0f, 0.0f, 1.0f}, 0.3f);
        play.scene.SetLocalTransform(ground, t);
    }
    scene::EntityHandle box = play.AddBox(3.0f);
    {
        RigidBodyComponent* body = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(box);
        body->friction = 0.0f;
    }
    play.Start();
    play.Step(240);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    // Frictionless on a plane tilted around +Z: the tilt raises +x, so the box slides downhill
    // toward negative x and keeps contact (no tunnelling through).
    const Float3 position = play.scene.GetWorldPosition(box);
    CHECK(position.x < -1.0f);
    CHECK(position.y > -30.0f);
}

TEST_CASE("physics.scene: a kinematic body over a plane is made static and is never moved as kinematic")
{
    PlayScene play;
    const scene::EntityHandle platform = play.scene.CreateEntity(u8"platform");
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(platform);
        body.motion = MotionKind::Kinematic; // asked kinematic, over a static-only shape
        body.shape = ShapeKind::Plane;
    }
    play.Start();
    play.Step(1);
    const RigidBodyComponent* body = play.scene.GetSystem<RigidBodyComponentManager>()->Get(platform);
    REQUIRE(body != nullptr);
    REQUIRE(body->body.IsValid());
    CHECK(body->effectiveMotion == MotionKind::Static);
    CHECK(play.physics->World()->MotionOf(body->body) == MotionKind::Static);
    // The scene moves it, as a script moving a platform would: the step drives it as what it is.
    play.scene.SetLocalPosition(platform, Float3{0.0f, 2.0f, 0.0f});
    play.scene.UpdateTransforms();
    play.Step(10); // moved as kinematic, Jolt read a static body's null motion properties
    play.physics->World()->MoveKinematic(body->body, Float3{0.0f, 3.0f, 0.0f}, Quaternion::Identity, 1.0f / 60.0f); // refused
    CHECK(play.physics->World()->MotionOf(body->body) == MotionKind::Static);
}

TEST_CASE("physics.scene: ScenePhysics.rayCast returns an EXPLICIT RayCastHit (no stored state)")
{
    // The RayCastHit result travels by value from the cast that produced it,
    // with no stored-lastHit state on the facade.
    PlayScene play;
    play.AddFloor();
    scene::EntityHandle box = play.AddBox(0.5f); // resting on the floor, top at y=1.0
    play.Start();
    play.Step(10);

    ScenePhysicsFacade physics{&play.scene};
    // A downward ray from above hits the box top (~y=1.0), so distance ~4 from y=5.
    const RayCastHit hit = physics.rayCast(0, 5, 0, 0, -1, 0, 20);
    CHECK(hit.hit);
    CHECK(hit.distance == doctest::Approx(4.0f).epsilon(0.02));
    CHECK(hit.position.y == doctest::Approx(1.0f).epsilon(0.02));
    CHECK(hit.normal.y == doctest::Approx(1.0f).epsilon(0.01));
    CHECK(physics.bodyCount() == doctest::Approx(2.0f));
    CHECK(hit.entity().Handle() == box); // resolves the hit body's entity

    // impulse acts on this hit's body: it moves the box (about 1000 kg).
    hit.impulse(8000, 0, 0);
    play.Step(30);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).x > 0.2f);

    // A miss answers hit=false / distance=-1 with safe follow-ups; a null scene is safe too.
    const RayCastHit miss = physics.rayCast(0, 100, 0, 0, 1, 0, 1);
    CHECK_FALSE(miss.hit);
    CHECK(miss.distance == doctest::Approx(-1.0f));
    CHECK(miss.entity().Handle() == scene::EntityHandle{});
    miss.impulse(8000, 0, 0); // no-op, no crash
    CHECK_FALSE(ScenePhysicsFacade{nullptr}.rayCast(0, 5, 0, 0, -1, 0, 20).hit);
}

TEST_CASE("physics.scene: RayCastHit.material names the hit body's physical material (a game's surface)")
{
    // A floor of one material and a box with none: a ray down onto each reads what it stands on,
    // the id of the material asset (a game maps it to its footsteps); a miss reads nil.
    PlayScene play;
    const scene::EntityHandle floor = play.AddFloor();
    const Guid wood{0x77, 0x00d};
    play.scene.GetSystem<RigidBodyComponentManager>()->Edit(floor)->material.SetId(wood);
    (void)play.AddBox(0.5f); // at x = 0, no material
    play.Start();
    play.Step(10);

    ScenePhysicsFacade physics{&play.scene};
    const RayCastHit onFloor = physics.rayCast(3, 5, 0, 0, -1, 0, 20);
    REQUIRE(onFloor.hit);
    CHECK(onFloor.material() == wood);
    const RayCastHit onBox = physics.rayCast(0, 5, 0, 0, -1, 0, 20);
    REQUIRE(onBox.hit);
    CHECK(onBox.material() == Guid{});
    CHECK(physics.rayCast(0, 100, 0, 0, 1, 0, 1).material() == Guid{});
}

TEST_CASE("physics.scene: ScenePhysics.sphereCast sweeps a sphere (hits earlier than a ray)")
{
    PlayScene play;
    play.AddFloor();
    scene::EntityHandle box = play.AddBox(0.5f); // resting on the floor, top face at y=1.0
    play.Start();
    play.Step(10);

    ScenePhysicsFacade physics{&play.scene};
    // A downward sphere (r=0.5) touches the box top (y=1.0) when its centre reaches y=1.5, a
    // distance of 3.5 from y=5. A point ray reaches y=1.0 at 4.0, so the volume hits earlier.
    const RayCastHit swept = physics.sphereCast(0, 5, 0, 0, -1, 0, 20, 0.5f);
    CHECK(swept.hit);
    CHECK(swept.entity().Handle() == box);
    CHECK(swept.distance == doctest::Approx(3.5f).epsilon(0.03));
    const RayCastHit ray = physics.rayCast(0, 5, 0, 0, -1, 0, 20);
    CHECK(swept.distance < ray.distance);

    // A clear sweep misses; a null scene is safe.
    CHECK_FALSE(physics.sphereCast(0, 100, 0, 0, 1, 0, 1, 0.5f).hit);
    CHECK_FALSE(ScenePhysicsFacade{nullptr}.sphereCast(0, 5, 0, 0, -1, 0, 20, 0.5f).hit);
}

TEST_CASE("physics.scene: ScenePhysics.nearestOverlap picks the nearest overlapping body + group mask")
{
    PlayScene play;
    RigidBodyComponentManager* rbm = play.scene.GetSystem<RigidBodyComponentManager>();
    const auto addBox = [&](Float3 p, u8 group) -> scene::EntityHandle
    {
        scene::EntityHandle e = play.scene.CreateEntity(u8"b");
        play.scene.SetLocalPosition(e, p);
        RigidBodyComponent& b = rbm->Add(e);
        b.motion = MotionKind::Static;
        b.layer = PhysicsLayer::Static;
        b.halfExtents = Float3{0.5f, 0.5f, 0.5f};
        b.collisionGroup = group;
        return e;
    };
    scene::EntityHandle nearBox = addBox(Float3{2.0f, 0.0f, 0.0f}, 3);
    (void)addBox(Float3{6.0f, 0.0f, 0.0f}, 3); // farther
    play.Start();
    play.Step(1);

    ScenePhysicsFacade physics{&play.scene};
    // A big sphere at the origin overlaps both; the nearest body origin (x=2) wins.
    const RayCastHit h = physics.nearestOverlap(0, 0, 0, 8.0f, ~0);
    CHECK(h.hit);
    CHECK(h.entity().Handle() == nearBox);
    CHECK(h.position.x == doctest::Approx(2.0f).epsilon(0.01));
    CHECK(h.distance == doctest::Approx(2.0f).epsilon(0.02));

    // A group mask that excludes group 3 finds nothing (both boxes are group 3).
    CHECK_FALSE(physics.nearestOverlap(0, 0, 0, 8.0f, ~(1 << 3)).hit);
    // A small sphere reaching neither misses; a null scene is safe.
    CHECK_FALSE(physics.nearestOverlap(0, 0, 0, 1.0f, ~0).hit);
    CHECK_FALSE(ScenePhysicsFacade{nullptr}.nearestOverlap(0, 0, 0, 8.0f, ~0).hit);
}

TEST_CASE("physics.scene: ScenePhysics.overlapSphere returns the FULL set as Array<Entity>")
{
    PlayScene play;
    RigidBodyComponentManager* rbm = play.scene.GetSystem<RigidBodyComponentManager>();
    const auto addBox = [&](Float3 p, u8 group) -> scene::EntityHandle
    {
        scene::EntityHandle e = play.scene.CreateEntity(u8"b");
        play.scene.SetLocalPosition(e, p);
        RigidBodyComponent& b = rbm->Add(e);
        b.motion = MotionKind::Static;
        b.layer = PhysicsLayer::Static;
        b.halfExtents = Float3{0.5f, 0.5f, 0.5f};
        b.collisionGroup = group;
        return e;
    };
    scene::EntityHandle a = addBox(Float3{2.0f, 0.0f, 0.0f}, 3);
    scene::EntityHandle b = addBox(Float3{6.0f, 0.0f, 0.0f}, 3);
    play.Start();
    play.Step(1);

    ScenePhysicsFacade physics{&play.scene};
    const Array<foundation::script::Entity> all = physics.overlapSphere(0.0f, 0.0f, 0.0f, 8.0f, ~0);
    CHECK(all.Size() == 2);
    // Both entities present (order not guaranteed); each element is a resolved, live Entity.
    const scene::EntityHandle e0 = all[0].Handle();
    const scene::EntityHandle e1 = all[1].Handle();
    CHECK(((e0 == a) || (e1 == a)));
    CHECK(((e0 == b) || (e1 == b)));
    CHECK(all[0].isValid());
    CHECK(all[1].isValid());

    // A group mask excluding group 3 gives an empty result; a null scene is safe.
    CHECK(physics.overlapSphere(0.0f, 0.0f, 0.0f, 8.0f, ~(1 << 3)).Size() == 0);
    CHECK(ScenePhysicsFacade{nullptr}.overlapSphere(0.0f, 0.0f, 0.0f, 8.0f, ~0).Size() == 0);
}

TEST_CASE("physics.scene: applyImpulse before the body exists is queued + flushed at body creation")
{
    PlayScene play;
    (void)play.AddFloor();
    play.Start(); // the world and floor body exist (the running-game state)
    // A body added after Start builds on the next assembly (Step), like a prefab spawned mid-play.
    const scene::EntityHandle box = play.AddBox(5.0f);
    play.scene.UpdateTransforms();
    // Launch it along +Z now: the world exists but this body is not built yet, so the impulse
    // queues on the component (spawning an object and throwing it in the same frame). Without the
    // queue the impulse would be dropped and the object would just fall.
    ScenePhysicsFacade physics{&play.scene};
    physics.applyImpulse(foundation::script::WrapEntity(&play.scene, box), 0.0f, 0.0f, 5000.0f);
    play.Step(1); // assembly builds the body and flushes the queued impulse
    auto* bodies = play.scene.GetSystem<RigidBodyComponentManager>();
    REQUIRE(bodies->Get(box) != nullptr);
    REQUIRE(bodies->Get(box)->body.IsValid());
    CHECK(play.physics->World()->LinearVelocity(bodies->Get(box)->body).z > 0.0f); // the impulse landed
}

TEST_CASE("physics.scene: the impulse queue is RUN-scoped and cannot accumulate unbounded")
{
    // The queue must not survive Stop then Play (an unexplained kick at the next Play), must not
    // survive deactivation (re-enabling would launch the accumulated sum), and must not grow
    // forever on a body whose build fails. All three clear it.
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle box = play.AddBox(5.0f);
    play.Start();
    auto* bodies = play.scene.GetSystem<RigidBodyComponentManager>();
    ScenePhysicsFacade physics{&play.scene};

    // Stop clears a pending queue (queued in the last frame before Stop).
    play.scene.SetActive(box, false);
    play.Step(1); // reconcile destroys the body
    physics.applyImpulse(foundation::script::WrapEntity(&play.scene, box), 0.0f, 0.0f, 500.0f);
    play.scene.Stop();
    CHECK(bodies->Get(box)->pendingImpulse.z == 0.0f);

    // Deactivation: impulses queued while the entity is inactive are dropped by the reconcile,
    // so re-activation does not launch an accumulated sum.
    PlayScene play2;
    (void)play2.AddFloor();
    const scene::EntityHandle box2 = play2.AddBox(2.0f);
    play2.Start();
    play2.scene.SetActive(box2, false);
    play2.Step(1); // body destroyed, and the queue cleared where it is destroyed
    ScenePhysicsFacade physics2{&play2.scene};
    for (int i = 0; i < 60; ++i) // a script spamming applyImpulse on a disabled entity
    {
        physics2.applyImpulse(foundation::script::WrapEntity(&play2.scene, box2), 0.0f, 0.0f,
                              5000.0f);
        play2.Step(1); // each reconcile drops the queue again (body invalid, no activation edge)
    }
    auto* bodies2 = play2.scene.GetSystem<RigidBodyComponentManager>();
    CHECK(bodies2->Get(box2)->pendingImpulse.z == 0.0f);
    play2.scene.SetActive(box2, true);
    play2.Step(1); // activation edge: body builds; no accumulated launch
    REQUIRE(bodies2->Get(box2)->body.IsValid());
    CHECK(play2.physics->World()->LinearVelocity(bodies2->Get(box2)->body).z <
          1.0f); // not the 60x5000 launch
}

TEST_CASE("physics.scene: setVelocity sets a body moving now, or as soon as it is built")
{
    PlayScene play;
    const scene::EntityHandle box = play.AddBox(5.0f);
    play.Start();
    ScenePhysicsFacade physics{&play.scene};
    physics.setGravity(0.0f, 0.0f, 0.0f);
    const foundation::script::Entity entity = foundation::script::WrapEntity(&play.scene, box);

    physics.setVelocity(entity, 3.0f, 0.0f, 0.0f);
    CHECK(physics.velocity(entity).x == doctest::Approx(3.0f));
    const f32 x0 = play.scene.GetWorldPosition(box).x;
    play.Step(30); // half a second at 3 m/s, less the default damping
    play.physics->ApplyInterpolation(1.0f); // write the final pose to the scene
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).x - x0 == doctest::Approx(1.5f).epsilon(0.05));

    // A body added after Start is built at the next step: the velocity waits for it, as an
    // impulse does (spawn a prefab and throw it in the same frame).
    const scene::EntityHandle late = play.AddBox(8.0f);
    play.scene.UpdateTransforms();
    const foundation::script::Entity lateEntity = foundation::script::WrapEntity(&play.scene, late);
    physics.setVelocity(lateEntity, Float3{0.0f, 0.0f, -2.0f});
    CHECK(physics.velocity(lateEntity).z == 0.0f); // nothing to read before the body exists
    play.Step(1);
    CHECK(physics.velocity(lateEntity).z == doctest::Approx(-2.0f).epsilon(0.01));
}

TEST_CASE("physics.scene: setForce holds a force on the body every step until released")
{
    PlayScene play;
    const scene::EntityHandle box = play.AddBox(5.0f); // a 1 m cube of 1000 kg
    play.Start();
    ScenePhysicsFacade physics{&play.scene};
    physics.setGravity(0.0f, 0.0f, 0.0f);
    const foundation::script::Entity entity = foundation::script::WrapEntity(&play.scene, box);

    // 1000 N on 1000 kg for one second: 1 m/s (a little less with the default damping). A force
    // added once would act for one step only: 1/60 m/s.
    physics.setForce(entity, 1000.0f, 0.0f, 0.0f);
    play.Step(60);
    const f32 held = physics.velocity(entity).x;
    CHECK(held == doctest::Approx(1.0f).epsilon(0.05));

    physics.setForce(entity, Float3{0.0f, 0.0f, 0.0f}); // let go: it coasts
    play.Step(30);
    CHECK(physics.velocity(entity).x <= held);
    CHECK(physics.velocity(entity).x > 0.9f * held);

    // Held forces are run-scoped: Stop lets go, so the next Play does not start pushed.
    physics.setForce(entity, 500.0f, 0.0f, 0.0f);
    play.scene.Stop();
    CHECK(play.scene.GetSystem<RigidBodyComponentManager>()->Get(box)->heldForce.x == 0.0f);
}

TEST_CASE("physics.scene: shape queries reject non-positive sizes as a clean miss")
{
    // Query dimensions come straight off the script surface; a radius <= 0 (or NaN) must be a
    // no-hit, not a Jolt debug assert or a garbage broadphase AABB.
    PlayScene play;
    play.AddFloor();
    play.AddBox(0.5f);
    play.Start();
    play.Step(10);

    ScenePhysicsFacade physics{&play.scene};
    CHECK_FALSE(physics.sphereCast(0, 5, 0, 0, -1, 0, 20, 0.0f).hit);
    CHECK_FALSE(physics.sphereCast(0, 5, 0, 0, -1, 0, 20, -1.0f).hit);
    CHECK_FALSE(physics.nearestOverlap(0, 0.5f, 0, 0.0f, -1).hit);
    CHECK(physics.overlapSphere(0, 0.5f, 0, -2.0f, -1).Size() == 0);

    // Fill semantics: a reused output array never mixes results across queries.
    Array<foundation::physics::BodyId> out;
    QueryShape shape;
    shape.kind = ShapeKind::Sphere;
    shape.radius = 2.0f;
    play.physics->World()->ShapeOverlap(shape, Float3{0, 0.5f, 0}, Quaternion::Identity, out);
    const usize first = out.Size();
    CHECK(first > 0u);
    play.physics->World()->ShapeOverlap(shape, Float3{500, 500, 500}, Quaternion::Identity, out);
    CHECK(out.Size() == 0u); // filled (cleared), not appended onto the first query's hits
}

TEST_CASE("physics.scene: ScenePhysics is in the BEHAVIOR-prelude facade-name list (not just main)")
{
    RegisterPhysicsScriptFacade(); // registers the type and its behavior-prelude facade name

    // A behavior or Level prelude binds the built-ins and ExtraFacadeNames, so the scene-physics handle
    // is reachable from a component behavior (or a Level) only if its name is in that list.
    bool inPrelude = false;
    for (const StringView facade : foundation::script::ExtraFacadeNames())
    {
        inPrelude = inPrelude || facade == StringView(u8"ScenePhysics");
    }
    CHECK(inPrelude);
}

TEST_CASE(
    "physics.scene: bodies build from authored positions even without a prior UpdateTransforms")
{
    // Scene::Start does not refresh world matrices. If the system built from never-updated
    // (identity) matrices, every body would spawn interpenetrating at the origin and
    // depenetration would blast the stack apart.
    PlayScene play;
    play.AddFloor();
    scene::EntityHandle left = play.AddBox(0.5f);
    scene::EntityHandle right = play.AddBox(0.5f);
    play.scene.SetLocalPosition(left, Float3{-3.0f, 0.5f, 0.0f});
    play.scene.SetLocalPosition(right, Float3{3.0f, 0.5f, 0.0f});

    // No UpdateTransforms before Start: the system must refresh them itself.
    play.scene.Start();
    play.scene.SetSimulationEnabled(true);
    play.Step(60);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(left).x == doctest::Approx(-3.0f).epsilon(0.05));
    CHECK(play.scene.GetWorldPosition(right).x == doctest::Approx(3.0f).epsilon(0.05));
    CHECK(play.scene.GetWorldPosition(left).y == doctest::Approx(0.5f).epsilon(0.05));
}

TEST_CASE("physics.scene: a motorized hinge joint spins a door to the world")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    scene::EntityHandle door = play.scene.CreateEntity(u8"door");
    play.scene.SetLocalPosition(door, Float3{0.0f, 2.0f, 0.0f});
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(door);
        body.halfExtents = Float3{1.0f, 1.0f, 0.05f};
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(door);
        joint.kind = JointKind::Hinge; // no ancestor body: a world attachment
        joint.localAxis = Float3{0.0f, 1.0f, 0.0f};
        joint.motorEnabled = true;
        joint.motorTargetVelocity = 3.0f;
    }
    play.Start();
    play.Step(120);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();

    // Held at its pivot, meaningfully rotated by the motor.
    const Float3 position = play.scene.GetWorldPosition(door);
    CHECK(position.y == doctest::Approx(2.0f).epsilon(0.02));
    const Quaternion rotation = play.scene.GetLocalTransform(door).rotation;
    CHECK((rotation.w > 0 ? rotation.w : -rotation.w) < 0.99f);
}

// Snowline's slalom flags: a panel on an upright hinge to the world, a child of its gate, turned to
// face back up the course, its gate pushing it back to rest every frame. Run as frames run (a step,
// the interpolated pose written, transforms updated), the scale decomposed from its world matrix
// wavered between 1.0 and 0.9999999, which read as a rescale: its body was rebuilt and its hinge
// made again at the sagged pose, and the flags slid down their poles and through the ground.
TEST_CASE("physics.scene: a flag hinged to the world holds its height as frames run")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    scene::EntityHandle gate = play.scene.CreateEntity(u8"gate");
    play.scene.SetLocalPosition(gate, Float3{10.0f, 3.0f, -4.0f});
    scene::EntityHandle flag = play.scene.CreateEntity(u8"flag");
    play.scene.SetParent(flag, gate);
    // Half a turn about up.
    play.scene.SetLocalTransform(flag, Transform{Float3{-4.33f, 1.55f, 0.0f}, Quaternion{0.0f, 1.0f, 0.0f, 0.0f},
                                                 Float3{1.0f, 1.0f, 1.0f}});
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(flag);
        body.halfExtents = Float3{0.275f, 0.225f, 0.01f};
        body.mass = 0.3f;
        body.linearDamping = 0.6f;
        body.angularDamping = 3.0f;
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(flag);
        joint.kind = JointKind::Hinge; // no ancestor body: the world
        joint.localAnchor = Float3{-0.3f, 0.0f, 0.0f};
        joint.localAxis = Float3{0.0f, 1.0f, 0.0f};
        joint.limitMin = -1.3f;
        joint.limitMax = 1.3f;
    }
    play.Start();
    const f32 startY = play.scene.GetWorldPosition(flag).y;
    const RigidBodyComponent* flagBody = play.scene.GetSystem<RigidBodyComponentManager>()->Get(flag);
    for (int frame = 0; frame < 600; ++frame)
    {
        // The gate's spring back to rest: a small push across the panel every frame.
        play.physics->World()->AddImpulse(flagBody->body,
                                          Float3{0.0f, 0.0f, (frame % 2 == 0) ? 0.002f : -0.002f});
        play.Step();
        play.physics->ApplyInterpolation(0.5f);
        play.scene.UpdateTransforms();
    }
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(flag).y == doctest::Approx(startY).epsilon(0.01));
}

// A setup trap: enabling the motor without a target velocity holds the hinge at 0 rad/s (a motor
// actively holding still), which reads as "the joint does nothing". A spinning hinge needs
// kind=Hinge, motorEnabled=true and motorTargetVelocity > 0.
TEST_CASE("physics.scene: a hinge motor with motorTargetVelocity 0 holds still (the #6 setup trap)")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    scene::EntityHandle door = play.scene.CreateEntity(u8"door");
    play.scene.SetLocalPosition(door, Float3{0.0f, 2.0f, 0.0f});
    RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(door);
    body.halfExtents = Float3{1.0f, 1.0f, 0.05f};
    JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(door);
    joint.kind = JointKind::Hinge; // no ancestor: a world attachment
    joint.motorEnabled = true;     // ...but motorTargetVelocity stays at its 0 default
    play.Start();
    play.Step(120);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();

    // An enabled motor with zero target velocity gives essentially no rotation.
    const Quaternion rotation = play.scene.GetLocalTransform(door).rotation;
    CHECK((rotation.w > 0 ? rotation.w : -rotation.w) > 0.999f); // still ~identity

    // With a non-zero target velocity it spins.
    joint.motorTargetVelocity = 3.0f;
    play.Step(120);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    const Quaternion spun = play.scene.GetLocalTransform(door).rotation;
    CHECK((spun.w > 0 ? spun.w : -spun.w) < 0.99f); // meaningfully rotated
}

TEST_CASE("physics.scene: nil-target joints attach to the nearest ancestor body; guid targets bind "
          "explicitly")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    play.AddFloor();

    // anchor (static, elevated), with bob as its child (dynamic, on a distance rope, nil target).
    scene::EntityHandle anchor = play.scene.CreateEntity(u8"anchor");
    play.scene.SetLocalPosition(anchor, Float3{0.0f, 6.0f, 0.0f});
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(anchor);
        body.motion = MotionKind::Static;
        body.layer = PhysicsLayer::Static;
        body.halfExtents = Float3{0.2f, 0.2f, 0.2f};
    }
    scene::EntityHandle bob = play.scene.CreateEntity(u8"bob");
    play.scene.SetParent(bob, anchor);
    play.scene.SetLocalPosition(bob, Float3{0.0f, -1.0f, 0.0f}); // world y = 5
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(bob);
        body.shape = ShapeKind::Sphere;
        body.radius = 0.25f;
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(bob);
        joint.kind = JointKind::Distance; // nil target: the ancestor body
        joint.maxDistance = 2.0f;
        joint.minDistance = 0.0f;
    }

    // Explicit-guid pair on the floor: two boxes fixed together side by side.
    scene::EntityHandle left = play.AddBox(0.5f);
    scene::EntityHandle right = play.AddBox(0.5f);
    play.scene.SetLocalPosition(left, Float3{4.0f, 0.5f, 0.0f});
    play.scene.SetLocalPosition(right, Float3{5.2f, 0.5f, 0.0f});
    {
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(right);
        joint.kind = JointKind::Fixed;
        joint.targetEntity = play.scene.GetEntityId(left);
    }

    play.Start();
    play.Step(300);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();

    // The bob hangs on the rope 2 below the anchor; it did not fall to the floor.
    CHECK(play.scene.GetWorldPosition(bob).y == doctest::Approx(4.0f).epsilon(0.05));

    // The fixed pair stays welded: push left, and right follows at the same offset.
    const RigidBodyComponent* leftBody = play.scene.GetSystem<RigidBodyComponentManager>()->Get(left);
    play.physics->World()->AddImpulse(leftBody->body, Float3{0.0f, 0.0f, 4000.0f});
    play.Step(60);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    // The welded pair may rotate as one rigid unit from the off-center push, so the
    // invariant is the center distance, not per-axis offsets.
    const Float3 a = play.scene.GetWorldPosition(left);
    const Float3 b = play.scene.GetWorldPosition(right);
    const f32 distance = Length(Float3{b.x - a.x, b.y - a.y, b.z - a.z});
    CHECK(distance == doctest::Approx(1.2f).epsilon(0.02));
}

TEST_CASE("physics.scene: the character component walks, jumps, and lands (interpolated)")
{
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
    play.scene.SetLocalPosition(hero, Float3{0.0f, 0.9f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
    play.Start();

    // Settle to the ground.
    play.Step(30);
    CHECK(character.ground == CharacterGround::OnGround);

    // Walk +x for 1s.
    character.moveVelocity = Float3{3.0f, 0.0f, 0.0f};
    play.Step(60);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(hero).x == doctest::Approx(3.0f).epsilon(0.1));
    CHECK(play.scene.GetWorldPosition(hero).y == doctest::Approx(0.9f).epsilon(0.03));

    // Jump: rises, then lands back at standing height.
    character.moveVelocity = Float3{0.0f, 0.0f, 0.0f};
    character.jumpSpeed = 5.0f;
    f32 apex = 0.0f;
    for (int i = 0; i < 120; ++i)
    {
        play.Step();
        play.physics->ApplyInterpolation(1.0f);
        play.scene.UpdateTransforms();
        const f32 y = play.scene.GetWorldPosition(hero).y;
        apex = y > apex ? y : apex;
    }
    CHECK(apex > 1.8f);                                   // cleared ~1m of air
    CHECK(character.ground == CharacterGround::OnGround); // landed
    CHECK(play.scene.GetWorldPosition(hero).y == doctest::Approx(0.9f).epsilon(0.03));
}

// A launch sets the vertical speed in the air, where a jump waits for the ground: a falling
// character launched mid-air goes back up, then lands as usual.
TEST_CASE("physics.scene: a launch works in the air, where a jump waits for the ground")
{
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
    play.scene.SetLocalPosition(hero, Float3{0.0f, 0.9f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
    play.Start();
    play.Step(30);
    const auto heightNow = [&]()
    {
        play.physics->ApplyInterpolation(1.0f);
        play.scene.UpdateTransforms();
        return play.scene.GetWorldPosition(hero).y;
    };

    // Up, then past the apex: falling.
    character.jumpSpeed = 5.0f;
    f32 previous = 0.0f;
    f32 y = 0.0f;
    for (int i = 0; i < 60; ++i)
    {
        play.Step();
        previous = y;
        y = heightNow();
        if (i > 5 && y < previous)
        {
            break;
        }
    }
    CHECK(character.ground == CharacterGround::InAir);
    CHECK(y < previous); // falling

    // A jump in the air is only held for the ground: the fall goes on.
    character.jumpSpeed = 5.0f;
    play.Step(3);
    const f32 afterJump = heightNow();
    CHECK(afterJump < y); // a jump does not lift a falling character
    character.jumpSpeed = 0.0f;

    // A launch does, from where it is.
    character.launch(6.0f);
    play.Step(6);
    CHECK(heightNow() > afterJump + 0.2f); // the launch lifts it mid-air
    CHECK_FALSE(character.launchPending);  // consumed by the step

    // And it comes down to stand again.
    play.Step(180);
    CHECK(character.ground == CharacterGround::OnGround);
    CHECK(heightNow() == doctest::Approx(0.9f).epsilon(0.03));
}

TEST_CASE("physics.scene: a driven character keeps momentum down a slope (a board's recipe)")
{
    // The standard recipe stands still on a slope (a grounded character moves only by its input);
    // a board drives the whole velocity, integrating gravity along the ground's normal.
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    const f32 tilt = 15.0f * 3.14159265f / 180.0f;
    scene::EntityHandle slope = play.scene.CreateEntity(u8"slope");
    Transform tilted;
    tilted.rotation = Quaternion::FromAxisAngle(Float3{0.0f, 0.0f, 1.0f}, tilt); // rises to +x
    play.scene.SetLocalTransform(slope, tilted);
    RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(slope);
    body.motion = MotionKind::Static;
    body.layer = PhysicsLayer::Static;
    body.halfExtents = Float3{40.0f, 0.5f, 5.0f};
    scene::EntityHandle rider = play.scene.CreateEntity(u8"rider");
    play.scene.SetLocalPosition(rider, Float3{15.0f, 15.0f * std::tan(tilt) + 1.6f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(rider);
    play.Start();
    play.Step(60); // falls onto the slope and settles

    REQUIRE(character.ground == CharacterGround::OnGround);
    CHECK(character.groundNormal.x == doctest::Approx(-std::sin(tilt)).epsilon(0.02));
    CHECK(character.groundNormal.y == doctest::Approx(std::cos(tilt)).epsilon(0.02));
    const f32 standing = character.currPosition.x;
    play.Step(30);
    CHECK(character.currPosition.x == doctest::Approx(standing).epsilon(0.01)); // the standard recipe holds
    CHECK(character.velocity.x == doctest::Approx(0.0f).scale(1.0).epsilon(0.05));

    // Driven: each step, gravity less its part along the normal, added to the velocity it has,
    // which is kept along the ground.
    const Float3 gravity{0.0f, -9.81f, 0.0f};
    const f32 dt = 1.0f / 60.0f;
    for (int i = 0; i < 60; ++i)
    {
        const Float3 n = character.groundNormal;
        Float3 v = character.velocity;
        if (character.grounded())
        {
            const Float3 along = gravity - n * Dot(gravity, n);
            v = v - n * Dot(v, n) + along * dt;
        }
        else
        {
            v = v + gravity * dt;
        }
        character.drive(v);
        play.Step();
    }
    // One second down a 15 degree slope, frictionless: about g sin 15 = 2.5 m/s, downhill (-x).
    CHECK(character.grounded());
    CHECK(character.velocity.x < -2.0f);
    CHECK(character.velocity.x > -3.0f);
    CHECK(character.currPosition.x < standing - 1.0f);

    // A move hands control back to the standard recipe, which stops it.
    character.move(0.0f, 0.0f);
    CHECK_FALSE(character.driving);
    play.Step(2);
    const f32 stopped = character.currPosition.x;
    play.Step(30);
    CHECK(character.currPosition.x == doctest::Approx(stopped).epsilon(0.01));

    // A teleport drops a driven character's momentum as well.
    character.drive(Float3{-5.0f, 0.0f, 0.0f});
    character.setPosition(15.0f, 15.0f * std::tan(tilt) + 1.6f, 0.0f);
    play.Step(1);
    CHECK(character.driveVelocity.x == doctest::Approx(0.0f));
    CHECK(character.velocity.x == doctest::Approx(0.0f));
}

TEST_CASE("physics.scene: CharacterComponent.setPosition teleports the character (respawn)")
{
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
    play.scene.SetLocalPosition(hero, Float3{0.0f, 0.9f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
    play.Start();
    play.Step(30); // settle onto the floor

    // Walking, then a teleport away: the snap is exact and drops momentum (moveVelocity zeroed).
    character.moveVelocity = Float3{3.0f, 0.0f, 0.0f};
    play.Step(5);
    character.setPosition(8.0f, 3.0f, -4.0f);
    play.Step(1); // the fixed step consumes the request: snap, zero velocity, skip integration
    CHECK(character.teleportPending == false);
    CHECK(character.moveVelocity.x == doctest::Approx(0.0f));
    CHECK(character.currPosition.x == doctest::Approx(8.0f).epsilon(0.001));
    CHECK(character.currPosition.z == doctest::Approx(-4.0f).epsilon(0.001));
    CHECK(character.prevPosition.x == doctest::Approx(8.0f).epsilon(0.001)); // snap: prev == curr

    // From y=3 it falls and settles at the teleported x/z (no horizontal drift: momentum dropped).
    play.Step(90);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    const Float3 landed = play.scene.GetWorldPosition(hero);
    CHECK(landed.x == doctest::Approx(8.0f).epsilon(0.1));
    CHECK(landed.z == doctest::Approx(-4.0f).epsilon(0.1));
    CHECK(landed.y == doctest::Approx(0.9f).epsilon(0.05));
}

TEST_CASE("physics.scene: a strong character shoves a dynamic crate (maxStrength is live)")
{
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    // A dynamic crate in the character's +x path (small, so a strong shove reads clearly).
    const scene::EntityHandle crate = play.AddBox(0.31f);
    RigidBodyComponent* crateBody = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(crate);
    crateBody->halfExtents = Float3{0.3f, 0.3f, 0.3f};
    play.scene.SetLocalPosition(crate, Float3{1.0f, 0.31f, 0.0f});
    scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
    play.scene.SetLocalPosition(hero, Float3{0.0f, 0.9f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
    character.maxStrength = 8000.0f; // strong push force, applied live each step
    play.Start();
    play.Step(20); // settle

    const f32 crateStartX = play.scene.GetWorldPosition(crate).x;
    character.moveVelocity = Float3{2.0f, 0.0f, 0.0f};
    play.Step(150); // walk into it
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    // A weak (default 500N) character barely nudges a crate; 8000N shoves it clear of its start.
    CHECK(play.scene.GetWorldPosition(crate).x > crateStartX + 0.3f);
}

// A CharacterComponent walking into a trigger raises TriggerEnter, and walking out TriggerExit.
// A CharacterVirtual is a swept capsule, not a body in the solver, so the world's contact listener
// never sees it; the world tests the capsule against triggers after each sweep and raises the
// events itself (a checkpoint a player walks into is such a trigger).
TEST_CASE("physics.scene: a CharacterComponent walking into a trigger raises TriggerEnter, and out of it TriggerExit")
{
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    // A sensor volume on the character's +x path.
    const scene::EntityHandle volume = play.AddBox(0.9f, MotionKind::Kinematic);
    play.scene.SetLocalPosition(volume, Float3{3.0f, 0.9f, 0.0f});
    RigidBodyComponent* sensor = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(volume);
    sensor->isTrigger = true;
    sensor->halfExtents = Float3{0.7f, 1.0f, 0.7f};
    scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
    play.scene.SetLocalPosition(hero, Float3{0.0f, 0.9f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
    play.Start();
    play.Step(20); // settle

    RecordingListener recorder;
    play.scene.AddEntityEventSink(recorder);

    // Walk the character straight through where the sensor is (x 2.3..3.7) and out past it. Each
    // side is told; the hero's side is counted.
    character.moveVelocity = Float3{3.0f, 0.0f, 0.0f};
    i32 entered = 0, exited = 0;
    f32 enteredAt = 0.0f;
    for (int i = 0; i < 240; ++i)
    {
        play.Step(1);
        for (const RecordingListener::Heard& c : recorder.contacts)
        {
            if (c.self == hero && c.other == volume)
            {
                if (c.name == StringView(kTriggerEnterEvent) && entered++ == 0)
                {
                    enteredAt = character.currPosition.x;
                }
                exited += c.name == StringView(kTriggerExitEvent) ? 1 : 0;
            }
        }
        recorder.contacts.Clear();
    }
    play.scene.RemoveEntityEventSink(recorder);
    CHECK(character.currPosition.x > 4.5f); // it really did walk through the volume and out
    CHECK(entered == 1);                    // once in...
    CHECK(exited == 1);                     // ...and once out
    // In when the capsule (radius 0.35) reaches the box's near side, give or take a step.
    CHECK(enteredAt > 1.6f);
    CHECK(enteredAt < 2.3f);
}

// ---- the editor Simulate cycle (Stop must not hang or exhaust memory) ----
// Capture, Start, frames, Stop, Restore, frames, twice, on the real subsystem stack
// (SceneSubsystem drives per-scene fixed stepping as the editor does).

import foundation.runtime;
import engine.scene;

TEST_CASE("physics.scene: the editor simulate cycle (capture/start/stop/restore) terminates")
{
    namespace runtime = foundation::runtime;
    runtime::SubsystemManager ctx(DefaultAllocator());
    auto* scenes = ctx.AddSubsystem<engine::scene::SceneSubsystem>();
    scene::SceneManager sm{DefaultAllocator()};
    scenes->RegisterManager(&sm);
    {
        const scene::SceneModule physicsModule{u8"physics", &AddPhysicsSceneManagers, nullptr};
        const scene::SceneModule* modules[] = {&physicsModule};
        scenes->SetComposition(scene::SceneComposition::Build(modules));
    }
    ctx.AddSubsystem<PhysicsSubsystem>();
    ctx.Startup();

    scene::Scene* scene = sm.CreateScene(u8"level");
    {
        scene::EntityHandle floor = scene->CreateEntity(u8"floor");
        scene->SetLocalPosition(floor, Float3{0.0f, -0.5f, 0.0f});
        auto& body = scene->GetSystem<RigidBodyComponentManager>()->Add(floor);
        body.motion = MotionKind::Static;
        body.layer = PhysicsLayer::Static;
        body.halfExtents = Float3{50.0f, 0.5f, 50.0f};
    }
    for (int i = 0; i < 8; ++i)
    {
        scene::EntityHandle box = scene->CreateEntity(u8"box");
        scene->SetLocalPosition(
            box, Float3{static_cast<f32>(i) * 0.5f, 3.0f + static_cast<f32>(i), 0.0f});
        auto& body = scene->GetSystem<RigidBodyComponentManager>()->Add(box);
        body.motion = MotionKind::Dynamic;
        body.layer = PhysicsLayer::Dynamic;
    }
    scene->UpdateTransforms();

    for (int cycle = 0; cycle < 2; ++cycle)
    {
        MESSAGE("cycle ", cycle, ": capture");
        auto snapshot = scene::SceneSnapshot::Capture(*scene);
        REQUIRE(snapshot);
        MESSAGE("cycle ", cycle, ": start");
        scene->Start();
        scene->SetSimulationEnabled(true);
        MESSAGE("cycle ", cycle, ": simulate");
        for (int f = 0; f < 120; ++f)
        {
            ctx.BeginFrame(1.0f / 60.0f);
        }
        MESSAGE("cycle ", cycle, ": stop");
        scene->Stop();
        MESSAGE("cycle ", cycle, ": restore");
        CHECK(snapshot->Restore(*scene, nullptr).IsOk());
        scene->SetSimulationEnabled(false);
        MESSAGE("cycle ", cycle, ": post-stop frames");
        for (int f = 0; f < 60; ++f)
        {
            ctx.BeginFrame(1.0f / 60.0f);
        }
    }

    ctx.Shutdown();
}

// === entity active state (physics) ===

TEST_CASE("physics.active: an entity saved/started INACTIVE never gets a body; activation builds it")
{
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle box = play.AddBox(5.0f);
    play.scene.SetActive(box, false); // inactive before Start: the scene-starts-inactive case
    play.Start();

    REQUIRE(play.physics->World() != nullptr);
    CHECK(play.physics->World()->BodyCount() == 1u); // floor only
    CHECK_FALSE(play.scene.GetSystem<RigidBodyComponentManager>()->Get(box)->body.IsValid());

    play.Step(60); // it does not fall: there is nothing in the world to fall
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(5.0f));

    play.scene.SetActive(box, true); // the activation edge: the reconcile builds the body
    play.Step(240);
    CHECK(play.physics->World()->BodyCount() == 2u);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(0.5f).epsilon(0.05));
}

TEST_CASE("physics.lifetime: a destroyed entity's body and a removed component's body leave the world")
{
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle doomed = play.AddBox(5.0f);
    const scene::EntityHandle stripped = play.AddBox(8.0f);
    play.Start();
    play.Step(2);
    REQUIRE(play.physics->World() != nullptr);
    CHECK(play.physics->World()->BodyCount() == 3u);

    play.scene.DestroyEntity(doomed);
    play.Step(2);
    CHECK(play.physics->World()->BodyCount() == 2u);

    play.scene.GetSystem<RigidBodyComponentManager>()->RemoveComponent(stripped);
    play.Step(2);
    CHECK(play.physics->World()->BodyCount() == 1u); // the floor only
}

TEST_CASE("physics.lifetime: a joint lets go before the bodies it holds leave; a destroyed character leaves")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    // A welded pair: right holds left. Then a third pair whose joint's own body is taken off.
    scene::EntityHandle left = play.AddBox(0.5f);
    scene::EntityHandle right = play.AddBox(0.5f);
    play.scene.SetLocalPosition(left, Float3{4.0f, 0.5f, 0.0f});
    play.scene.SetLocalPosition(right, Float3{5.2f, 0.5f, 0.0f});
    {
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(right);
        joint.kind = JointKind::Fixed;
        joint.targetEntity = play.scene.GetEntityId(left);
    }
    scene::EntityHandle hero = play.scene.CreateEntity(u8"hero");
    play.scene.SetLocalPosition(hero, Float3{-3.0f, 0.9f, 0.0f});
    (void)play.scene.GetSystem<CharacterComponentManager>()->Add(hero);
    play.Start();
    play.Step(10);
    CHECK(play.physics->World()->BodyCount() == 4u); // floor, the pair, the hero's inner body
    REQUIRE(play.scene.GetSystem<JointComponentManager>()->Get(right)->joint.IsValid());

    // The joint's target goes: the joint drops in the same reconcile, before the target's body.
    play.scene.DestroyEntity(left);
    play.Step(10);
    CHECK(play.physics->World()->BodyCount() == 3u);
    CHECK_FALSE(play.scene.GetSystem<JointComponentManager>()->Get(right)->joint.IsValid());

    // A joint whose own entity's body is taken off has nothing to hold by: no joint.
    play.scene.GetSystem<RigidBodyComponentManager>()->RemoveComponent(right);
    play.Step(10);
    CHECK(play.physics->World()->BodyCount() == 2u);
    CHECK_FALSE(play.scene.GetSystem<JointComponentManager>()->Get(right)->joint.IsValid());

    // A character goes with its entity, its inner body with it; the world steps on.
    play.scene.DestroyEntity(hero);
    play.Step(10);
    CHECK(play.physics->World()->BodyCount() == 1u);
}

TEST_CASE("physics.lifetime: a joint bound to the body above it lets go when that body's component goes")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    play.AddFloor();
    // A box held by a joint with no named target: it binds to its parent's body.
    scene::EntityHandle post = play.AddBox(0.5f);
    scene::EntityHandle sign = play.AddBox(0.5f);
    play.scene.SetLocalPosition(post, Float3{4.0f, 0.5f, 0.0f});
    play.scene.SetParent(sign, post);
    play.scene.SetLocalPosition(sign, Float3{0.0f, 1.2f, 0.0f});
    {
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(sign);
        joint.kind = JointKind::Fixed;
    }
    play.Start();
    play.Step(10);
    auto* joints = play.scene.GetSystem<JointComponentManager>();
    auto* bodies = play.scene.GetSystem<RigidBodyComponentManager>();
    REQUIRE(joints->Get(sign)->joint.IsValid());
    const BodyId postBody = bodies->Get(post)->body;
    CHECK(play.physics->World()->JointHolds(joints->Get(sign)->joint, postBody));

    // The parent's rigid body is taken off: the joint lets go before that body is destroyed (it
    // held it until then), and comes back bound to the world, nothing above holding a body.
    bodies->RemoveComponent(post);
    play.Step(1);
    CHECK(play.physics->World()->BodyCount() == 2u); // the floor and the sign
    play.Step(1);
    REQUIRE(joints->Get(sign)->joint.IsValid());
    CHECK_FALSE(play.physics->World()->JointHolds(joints->Get(sign)->joint, postBody));
    CHECK(play.physics->World()->JointHolds(joints->Get(sign)->joint, bodies->Get(sign)->body));
    play.Step(30); // the world steps on with the rebuilt joint
    CHECK(play.physics->World()->BodyCount() == 2u);
}

TEST_CASE("physics.active: runtime toggle - deactivate freezes + leaves the world, reactivate resumes")
{
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle box = play.AddBox(8.0f);
    play.Start();
    CHECK(play.physics->World()->BodyCount() == 2u);

    play.Step(30); // falling
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    const f32 midFall = play.scene.GetWorldPosition(box).y;
    CHECK(midFall < 8.0f);

    play.scene.SetActive(box, false);
    play.Step(60);
    CHECK(play.physics->World()->BodyCount() == 1u); // the body left the world (Jolt steps
    CHECK_FALSE(                                     // everything it holds, so skipping the
        play.scene.GetSystem<RigidBodyComponentManager>()->Get(box)->body.IsValid()); // sync is not enough)
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(midFall).epsilon(0.01)); // frozen

    play.scene.SetActive(box, true); // re-created at the current pose, momentum cleared
    play.Step(240);
    CHECK(play.physics->World()->BodyCount() == 2u);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    CHECK(play.scene.GetWorldPosition(box).y == doctest::Approx(0.5f).epsilon(0.05)); // landed
}

TEST_CASE("physics.active: a joint drops when its explicit target deactivates and returns with it")
{
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    (void)play.AddFloor();
    const scene::EntityHandle left = play.AddBox(0.5f);
    const scene::EntityHandle right = play.AddBox(0.5f);
    play.scene.SetLocalPosition(left, Float3{4.0f, 0.5f, 0.0f});
    play.scene.SetLocalPosition(right, Float3{5.2f, 0.5f, 0.0f});
    JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(right);
    joint.kind = JointKind::Fixed;
    joint.targetEntity = play.scene.GetEntityId(left);

    play.Start();
    play.Step(1);
    REQUIRE(play.scene.GetSystem<JointComponentManager>()->Get(right)->joint.IsValid());

    play.scene.SetActive(left, false); // the target deactivates; `right` stays active
    play.Step(1);
    CHECK_FALSE(play.scene.GetSystem<JointComponentManager>()->Get(right)->joint.IsValid());
    CHECK(play.scene.GetSystem<RigidBodyComponentManager>()->Get(right)->body.IsValid());

    play.scene.SetActive(left, true); // the target returns, so the joint rebuilds
    // Two steps: joints reconcile before bodies (teardown dependency order), so the
    // reactivation tick recreates the body and the following tick rebuilds the joint
    // (a one-tick silent retry).
    play.Step(2);
    CHECK(play.scene.GetSystem<JointComponentManager>()->Get(right)->joint.IsValid());
}

// The navigation bake reads level geometry from the scene's static geometry sources. Physics'
// is its static, solid bodies (a compound with its child colliders), read in edit mode with no
// world: what moves (dynamic, kinematic), what lets things through (a trigger) and what has no
// body (an inactive entity) give nothing.
TEST_CASE("physics.scene: static geometry is the static, solid bodies, compounds included")
{
    PlayScene play;
    (void)play.AddFloor(); // its top at y 0
    const scene::EntityHandle solid = play.AddBox(0.5f, MotionKind::Static);
    play.scene.SetLocalPosition(solid, Float3{10.0f, 0.5f, 0.0f});
    scene::EntityHandle arm = play.scene.CreateEntity(u8"arm");
    play.scene.SetParent(arm, solid);
    play.scene.SetLocalPosition(arm, Float3{2.0f, 0.0f, 0.0f});
    play.scene.GetSystem<ColliderComponentManager>()->Add(arm).halfExtents = Float3{0.5f, 0.5f, 0.5f};
    play.scene.SetLocalPosition(play.AddBox(0.5f, MotionKind::Dynamic), Float3{-10.0f, 0.5f, 0.0f});
    play.scene.SetLocalPosition(play.AddBox(0.5f, MotionKind::Kinematic), Float3{-20.0f, 0.5f, 0.0f});
    const scene::EntityHandle trigger = play.AddBox(0.5f, MotionKind::Static);
    play.scene.SetLocalPosition(trigger, Float3{20.0f, 0.5f, 0.0f});
    play.scene.GetSystem<RigidBodyComponentManager>()->Edit(trigger)->isTrigger = true;
    const scene::EntityHandle off = play.AddBox(0.5f, MotionKind::Static);
    play.scene.SetLocalPosition(off, Float3{30.0f, 0.5f, 0.0f});
    play.scene.SetActive(off, false);
    play.scene.UpdateTransforms(); // edit mode: no Start, no world

    scene::IStaticGeometrySource* source =
        play.scene.GetSystem<RigidBodyComponentManager>()->AsStaticGeometrySource();
    REQUIRE(source != nullptr);
    CHECK(play.scene.GetSystem<ColliderComponentManager>()->AsStaticGeometrySource() == nullptr);
    Array<Float3> triangles;
    source->CollectStaticGeometry(play.scene, AABB{Float3{-40, -5, -40}, Float3{40, 5, 40}}, 0.3f,
                                  triangles);
    REQUIRE(triangles.Size() % 3 == 0);
    usize floor = 0, raised = 0;
    for (usize i = 0; i < triangles.Size(); i += 3)
    {
        const Float3 centre = (triangles[i] + triangles[i + 1] + triangles[i + 2]) * (1.0f / 3.0f);
        if (centre.y < 0.01f)
        {
            ++floor; // the floor's faces, and the bottoms of the boxes standing on it
            continue;
        }
        ++raised;
        CHECK(centre.x > 9.4f); // only the compound: its body at 10 and its arm at 12
        CHECK(centre.x < 12.6f);
    }
    CHECK(floor > 0);
    CHECK(raised == 20); // two boxes' tops and sides
}

TEST_CASE("physics.scene: the scene ray query finds solid ground and passes through a trigger")
{
    // What foot IK asks: the ground under a foot. A checkpoint trigger
    // standing on the floor is not a floor.
    PlayScene play;
    (void)play.AddFloor(); // top at y = 0
    const scene::EntityHandle checkpoint = play.AddBox(0.5f, MotionKind::Static);
    RigidBodyComponent* sensor = play.scene.GetSystem<RigidBodyComponentManager>()->Edit(checkpoint);
    sensor->isTrigger = true;
    sensor->halfExtents = Float3{1.0f, 0.5f, 1.0f}; // y 0 to 1, right under the probe
    const scene::EntityHandle crate = play.AddBox(0.5f, MotionKind::Static);
    play.scene.SetLocalPosition(crate, Float3{4.0f, 0.5f, 0.0f}); // a solid box beside it, top at 1
    play.Start();

    scene::ISceneRayQuery* rays = play.physics->AsRayQuery();
    REQUIRE(rays != nullptr);
    scene::SceneRayHit hit;
    REQUIRE(rays->CastRay(Float3{0, 3, 0}, Float3{0, -1, 0}, 10.0f, 0xFFFFFFFFu, hit));
    CHECK(hit.position.y == doctest::Approx(0.0f).epsilon(1e-3)); // through the trigger, onto the floor
    CHECK(hit.distance == doctest::Approx(3.0f).epsilon(1e-3));
    CHECK(hit.normal.y == doctest::Approx(1.0f).epsilon(1e-3));

    REQUIRE(rays->CastRay(Float3{4, 3, 0}, Float3{0, -1, 0}, 10.0f, 0xFFFFFFFFu, hit));
    CHECK(hit.position.y == doctest::Approx(1.0f).epsilon(1e-3)); // a solid box is ground

    CHECK_FALSE(rays->CastRay(Float3{0, 3, 0}, Float3{0, -1, 0}, 2.0f, 0xFFFFFFFFu, hit)); // out of reach

    // The script ray still sees triggers (what a game may ask for on purpose).
    RayHit raw;
    REQUIRE(play.physics->World()->RayCast(Float3{0, 3, 0}, Float3{0, -1, 0}, 10.0f, raw));
    CHECK(raw.position.y == doctest::Approx(1.0f).epsilon(1e-3));
}

// ---- static capsules from a source ----

namespace
{
    // A stand-in for the vegetation: a system with trunks to make solid, ready when told.
    class TrunkSource final : public scene::SceneSystem, public scene::IStaticColliderSource
    {
    public:
        bool ready = true;
        Array<scene::StaticCapsule> trunks;
        u32 asked = 0;

        [[nodiscard]] scene::IStaticColliderSource* AsStaticColliderSource() noexcept override { return this; }
        bool CollectStaticCapsules(scene::Scene&, Array<scene::StaticCapsule>& out) override
        {
            ++asked;
            if (!ready)
            {
                return false;
            }
            for (const scene::StaticCapsule& t : trunks)
            {
                out.PushBack(t);
            }
            return true;
        }
    };
}

TEST_CASE("physics.scene: a source's static capsules are solid, in their group, found with no entity")
{
    PlayScene play;
    play.scene.AddSystem<CharacterComponentManager>();
    play.AddFloor();
    TrunkSource* source = play.scene.AddSystem<TrunkSource>();
    scene::StaticCapsule trunk;
    trunk.foot = Float3{6.0f, 0.0f, 0.0f};
    trunk.radius = 0.4f;
    trunk.height = 5.0f;
    trunk.group = 2;
    source->trunks.PushBack(trunk);
    scene::EntityHandle rider = play.scene.CreateEntity(u8"rider");
    play.scene.SetLocalPosition(rider, Float3{0.0f, 1.0f, 0.0f});
    CharacterComponent& character = play.scene.GetSystem<CharacterComponentManager>()->Add(rider);
    play.Start();
    play.Step(30); // settles on the floor

    // The overlap in the trunks' group finds it: no entity, its centre (foot + height / 2).
    ScenePhysicsFacade physics{&play.scene};
    const RayCastHit found = physics.nearestOverlap(6.0f, 1.0f, 0.0f, 1.0f, 1 << 2);
    CHECK(found.hit);
    CHECK_FALSE(found.entity().isValid());
    CHECK(found.position.x == doctest::Approx(6.0f).epsilon(0.01));
    CHECK(found.position.y == doctest::Approx(2.5f).epsilon(0.01));
    CHECK_FALSE(physics.nearestOverlap(6.0f, 1.0f, 0.0f, 1.0f, 1 << 3).hit); // another group
    CHECK_FALSE(physics.nearestOverlap(9.0f, 1.0f, 0.0f, 1.0f, 1 << 2).hit); // beside it

    // Its body carries the invalid entity outright, not the default word 0 a query would have to
    // know no live entity packs to.
    RayHit trunkHit;
    REQUIRE(play.physics->World()->RayCast(Float3{3.0f, 3.0f, 0.0f}, Float3{1.0f, 0.0f, 0.0f}, 10.0f,
                                           trunkHit));
    CHECK(trunkHit.position.x == doctest::Approx(5.6f).epsilon(0.01));
    CHECK(trunkHit.userData == PackEntity(scene::EntityHandle::Invalid()));

    // Driven at it, the character stops at the trunk instead of passing through.
    for (int i = 0; i < 120; ++i)
    {
        character.drive(Float3{5.0f, -1.0f, 0.0f});
        play.Step();
    }
    CHECK(character.currPosition.x < 6.0f - 0.4f);
    CHECK(character.currPosition.x > 4.5f);
}

TEST_CASE("physics.scene: a source not ready at the start is asked again, and its capsules are solid once ready")
{
    PlayScene play;
    TrunkSource* source = play.scene.AddSystem<TrunkSource>();
    scene::StaticCapsule trunk;
    trunk.foot = Float3{0.0f, 0.0f, 0.0f};
    trunk.radius = 0.5f;
    trunk.height = 0.6f; // shorter than its width: a sphere sitting on its foot
    source->trunks.PushBack(trunk);
    source->ready = false;
    play.Start();
    play.Step(3);
    ScenePhysicsFacade physics{&play.scene};
    CHECK_FALSE(physics.nearestOverlap(0.0f, 0.5f, 0.0f, 0.3f, ~0).hit);
    CHECK(source->asked >= 3u);

    source->ready = true;
    play.Step(1);
    const RayCastHit found = physics.nearestOverlap(0.0f, 0.5f, 0.0f, 0.3f, ~0);
    CHECK(found.hit);
    CHECK(found.position.y == doctest::Approx(0.5f).epsilon(0.01)); // a sphere of 0.5 on the foot
    const u32 asked = source->asked;
    play.Step(5);
    CHECK(source->asked == asked); // ready once, never asked again
}

TEST_CASE("physics: bodies and colliders measure their entities by their authored shapes")
{
    scene::Scene scene(DefaultAllocator(), u8"bounds");
    auto* bodies = scene.AddSystem<RigidBodyComponentManager>();
    auto* colliders = scene.AddSystem<ColliderComponentManager>();

    // A box body, moved and scaled: its half extents through the world matrix.
    const scene::EntityHandle crate = scene.CreateEntity(u8"crate");
    Transform t;
    t.position = Float3{0.0f, 2.0f, 0.0f};
    t.scale = Float3{2.0f, 1.0f, 1.0f};
    scene.SetLocalTransform(crate, t);
    RigidBodyComponent& body = bodies->Add(crate);
    body.shape = ShapeKind::Box;
    body.halfExtents = Float3{1.0f, 0.5f, 0.25f};

    // A capsule collider: radius across, half height plus radius along y.
    const scene::EntityHandle post = scene.CreateEntity(u8"post");
    scene.SetLocalPosition(post, Float3{5.0f, 0.0f, 0.0f});
    ColliderComponent& capsule = colliders->Add(post);
    capsule.shape = ShapeKind::Capsule;
    capsule.radius = 0.3f;
    capsule.halfHeight = 1.0f;

    // A plane is endless: it measures nothing.
    const scene::EntityHandle ground = scene.CreateEntity(u8"ground");
    bodies->Add(ground).shape = ShapeKind::Plane;
    scene.UpdateTransforms();

    AABB out;
    REQUIRE(scene::EntityWorldBounds(scene, crate, out));
    CHECK(out.min.x == doctest::Approx(-2.0f));
    CHECK(out.max.x == doctest::Approx(2.0f));
    CHECK(out.min.y == doctest::Approx(1.5f));
    CHECK(out.max.z == doctest::Approx(0.25f));

    REQUIRE(scene::EntityWorldBounds(scene, post, out));
    CHECK(out.min.x == doctest::Approx(4.7f));
    CHECK(out.max.y == doctest::Approx(1.3f));

    CHECK_FALSE(scene::EntityWorldBounds(scene, ground, out));
}

TEST_CASE("physics.scene: a dynamic body moved by its entity's transform goes there")
{
    // The body owned its pose: a script or the editor moving the entity was overwritten by the
    // next step's write-back.
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle box = play.AddBox(0.5f);
    play.Start();
    play.Step(30);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();

    play.scene.SetLocalPosition(box, Float3{10.0f, 0.5f, -3.0f});
    play.scene.UpdateTransforms();
    play.Step(2);
    const RigidBodyComponent* body = play.scene.GetSystem<RigidBodyComponentManager>()->Get(box);
    REQUIRE(body != nullptr);
    Float3 position;
    Quaternion rotation;
    play.physics->World()->GetBodyTransform(body->body, position, rotation);
    CHECK(position.x == doctest::Approx(10.0f).epsilon(0.01));
    CHECK(position.z == doctest::Approx(-3.0f).epsilon(0.01));

    // Left alone, it stays where the physics put it: no teleport from its own write-back.
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    play.Step(30);
    play.physics->World()->GetBodyTransform(body->body, position, rotation);
    CHECK(position.x == doctest::Approx(10.0f).epsilon(0.01));
    CHECK(position.y == doctest::Approx(0.5f).epsilon(0.05));
}

TEST_CASE("physics.scene: a body edited while live is built again; primitives take the entity's scale")
{
    PlayScene play;
    (void)play.AddFloor();
    const scene::EntityHandle crate = play.AddBox(5.0f, MotionKind::Static);
    {
        Transform t = play.scene.GetLocalTransform(crate);
        t.scale = Float3{2.0f, 2.0f, 2.0f}; // a unit box drawn 2 m on a side
        play.scene.SetLocalTransform(crate, t);
    }
    play.Start();
    play.Step(1);

    // Scaled x2, the box's top is at 5 + 1.
    RayHit hit;
    REQUIRE(play.physics->World()->RayCast(Float3{0.0f, 20.0f, 0.0f}, Float3{0.0f, -1.0f, 0.0f}, 30.0f, hit));
    CHECK(hit.position.y == doctest::Approx(6.0f).epsilon(0.01));

    // Its half extents edited in play: the body follows (top at 5 + 2 * 1.5).
    play.scene.GetSystem<RigidBodyComponentManager>()->Edit(crate)->halfExtents = Float3{1.5f, 1.5f, 1.5f};
    play.Step(1);
    REQUIRE(play.physics->World()->RayCast(Float3{0.0f, 20.0f, 0.0f}, Float3{0.0f, -1.0f, 0.0f}, 30.0f, hit));
    CHECK(hit.position.y == doctest::Approx(8.0f).epsilon(0.01));
    CHECK(play.physics->World()->BodyCount() == 2u); // rebuilt, not added

    // Rescaled in play: the body follows again.
    {
        Transform t = play.scene.GetLocalTransform(crate);
        t.scale = Float3{1.0f, 1.0f, 1.0f};
        play.scene.SetLocalTransform(crate, t);
    }
    play.scene.UpdateTransforms();
    play.Step(1);
    REQUIRE(play.physics->World()->RayCast(Float3{0.0f, 20.0f, 0.0f}, Float3{0.0f, -1.0f, 0.0f}, 30.0f, hit));
    CHECK(hit.position.y == doctest::Approx(6.5f).epsilon(0.01));
}

TEST_CASE("physics.scene: a jointed body edited while live keeps its joint, on the new body")
{
    // The joint pass runs before the body pass and found the joint wanted and present, so the body
    // pass destroyed the body under it: the joint stayed on the destroyed body and the new one
    // fell free.
    PlayScene play;
    play.scene.AddSystem<JointComponentManager>();
    scene::EntityHandle door = play.scene.CreateEntity(u8"door");
    play.scene.SetLocalPosition(door, Float3{0.0f, 2.0f, 0.0f});
    {
        RigidBodyComponent& body = play.scene.GetSystem<RigidBodyComponentManager>()->Add(door);
        body.halfExtents = Float3{1.0f, 1.0f, 0.05f};
        JointComponent& joint = play.scene.GetSystem<JointComponentManager>()->Add(door);
        joint.kind = JointKind::Hinge; // no ancestor body: hinged to the world
        joint.localAxis = Float3{0.0f, 1.0f, 0.0f};
    }
    play.Start();
    play.Step(10);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    const BodyId before = play.scene.GetSystem<RigidBodyComponentManager>()->Get(door)->body;
    REQUIRE(before.IsValid());

    play.scene.GetSystem<RigidBodyComponentManager>()->Edit(door)->halfExtents = Float3{1.0f, 1.0f, 0.1f};
    play.Step(120);
    play.physics->ApplyInterpolation(1.0f);
    play.scene.UpdateTransforms();
    const BodyId after = play.scene.GetSystem<RigidBodyComponentManager>()->Get(door)->body;
    REQUIRE(after.IsValid());
    CHECK(after != before); // rebuilt
    const JointId joint = play.scene.GetSystem<JointComponentManager>()->Get(door)->joint;
    REQUIRE(joint.IsValid());
    CHECK(play.physics->World()->JointHolds(joint, after)); // on the new body
    CHECK(play.scene.GetWorldPosition(door).y == doctest::Approx(2.0f).epsilon(0.05)); // still held
}

namespace
{
    // A flat 65x65 heightfield (1 m cells over 64 m, centred) at world Y = 2.
    RefPtr<foundation::heightfield::Heightfield> FlatHeightfield()
    {
        RefPtr<foundation::heightfield::Heightfield> hf = MakeRef<foundation::heightfield::Heightfield>(
            DefaultAllocator(), 65, Float2{64.0f, 64.0f}, 0.0f, 4.0f);
        const foundation::heightfield::Height flat = hf->WorldYToSample(2.0f);
        Span<foundation::heightfield::Height> samples = hf->Samples();
        for (usize i = 0; i < samples.Size(); ++i)
        {
            samples[i] = flat;
        }
        return hf;
    }

    scene::EntityHandle AddHeightfieldGround(PlayScene& play, const RefPtr<foundation::heightfield::Heightfield>& hf)
    {
        scene::EntityHandle ground = play.scene.CreateEntity(u8"heightfield");
        RigidBodyComponent& gb = play.scene.GetSystem<RigidBodyComponentManager>()->Add(ground);
        gb.motion = MotionKind::Static;
        gb.layer = PhysicsLayer::Static;
        gb.shape = ShapeKind::Heightfield;
        gb.heightfield = hf;
        return ground;
    }

    bool GroundAt(PlayScene& play, f32 x, f32 z, f32& y)
    {
        RayHit hit;
        if (!play.physics->World()->RayCast(Float3{x, 50.0f, z}, Float3{0.0f, -1.0f, 0.0f}, 100.0f, hit))
        {
            return false;
        }
        y = hit.position.y;
        return true;
    }
}

TEST_CASE("physics.scene: a hole's drawn rim collides; the cut itself does not")
{
    // Physics dropped every triangle at a cut sample, while the terrain draws a cell until all
    // its samples are cut, shaping the rim at the bilinear mask's half: around one cut sample,
    // ground was drawn where nothing collided.
    RefPtr<foundation::heightfield::Heightfield> hf = FlatHeightfield();
    hf->SetHole(32, 32, true); // the sample at the origin
    PlayScene play;
    (void)AddHeightfieldGround(play, hf);
    play.Start();
    play.Step(1);

    f32 y = 0.0f;
    // In each of the four cells around the cut, the corner away from it is drawn ground.
    const f32 corners[4][2] = {{0.75f, 0.75f}, {-0.75f, 0.75f}, {0.75f, -0.75f}, {-0.75f, -0.75f}};
    for (const auto& c : corners)
    {
        CAPTURE(c[0]);
        CAPTURE(c[1]);
        REQUIRE(GroundAt(play, c[0], c[1], y));
        CHECK(y == doctest::Approx(2.0f).epsilon(0.01));
    }
    // At the cut sample, and close to it (the mask above one half), there is nothing.
    CHECK_FALSE(GroundAt(play, 0.0f, 0.0f, y));
    CHECK_FALSE(GroundAt(play, 0.15f, 0.15f, y));
    // Far from it, the heightfield as ever.
    REQUIRE(GroundAt(play, 10.0f, 10.0f, y));
    CHECK(y == doctest::Approx(2.0f).epsilon(0.01));
}

TEST_CASE("physics.scene: a heightfield takes its entity's scale")
{
    // A terrain entity scaled up collided at its unscaled size.
    PlayScene play;
    const scene::EntityHandle ground = AddHeightfieldGround(play, FlatHeightfield());
    Transform t = play.scene.GetLocalTransform(ground);
    t.scale = Float3{2.0f, 3.0f, 2.0f};
    play.scene.SetLocalTransform(ground, t);
    play.Start();
    play.Step(1);

    f32 y = 0.0f;
    REQUIRE(GroundAt(play, 50.0f, 50.0f, y)); // past the unscaled 32 m half extent
    CHECK(y == doctest::Approx(6.0f).epsilon(0.01)); // 2 m surface, 3x tall
}

TEST_CASE("physics.scene: the scene's settings set the world's body budget, and a version 1 block keeps the default")
{
    // The world's budgets were constants the scene could not change: a level with more bodies
    // than 4096 lost the rest whatever its author wanted.
    PlayScene play;
    play.physics->Settings().maxBodies = 2;
    (void)play.AddFloor();
    (void)play.AddBox(2.0f);
    (void)play.AddBox(4.0f);
    play.Start();
    REQUIRE(play.physics->World() != nullptr);
    CHECK(play.physics->World()->BodyCount() == 2u); // the third refused, and logged

    // A block written before the budgets (data version 1) is read, and keeps the defaults.
    const TypeInfo& type = TypeOf<PhysicsSceneSettings>();
    CHECK(type.dataVersion == 2u);
    CHECK(type.minReadDataVersion == 1u);
    foundation::xml::XmlDocument doc(DefaultAllocator());
    REQUIRE(doc.Parse(u8"<root><Float3 name=\"gravity\"><f32 name=\"x\">0</f32><f32 name=\"y\">-9.81</f32>"
                      u8"<f32 name=\"z\">0</f32></Float3><i32 name=\"collisionSteps\">1</i32>"
                      u8"<bool name=\"debugDraw\">false</bool><array name=\"groupNames\" count=\"0\"/>"
                      u8"<array name=\"groupCollides\" count=\"0\"/></root>") == foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(doc);
    const SerializedDataVersion chain[] = {{type.id, 1}};
    reader.PushVersionScope(chain, 1);
    PhysicsSceneSettings got;
    got.maxBodies = 7;
    SerializePhysicsSceneSettings(reader, got);
    reader.PopVersionScope();
    CHECK(reader.IsOk()); // no budgets asked of a version 1 block
    CHECK(got.maxBodies == 7u); // untouched: a version 1 block has no budgets
}

TEST_CASE("physics: the domain registers the heightfield resource a heightfield collider names")
{
    // A heightfield collider's surface is a Ref<Heightfield>: physics owns its resource module, so
    // it resolves in a project without terrain.
    // Compare by id, as the composition tells modules apart. In a shared build the test and
    // Engine.Physics each have their own copy of the module's record, at different addresses.
    bool found = false;
    for (const foundation::resource::ResourceModule* module : engine::physics::PhysicsDomain().resources)
    {
        found = found || module->id == foundation::heightfield::kHeightfieldResourceModule.id;
    }
    CHECK(found);
}
