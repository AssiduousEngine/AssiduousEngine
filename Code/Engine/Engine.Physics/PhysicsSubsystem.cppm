// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::Physics - the `engine.physics` module.
//
// Scene integration: a PhysicsSceneSystem per scene owns its world (from the active backend); bodies build from
// RigidBodyComponents (with descendant ColliderComponents compounding) at OnSceneStarted and tear
// down at OnSceneStopped. Per fixed step: kinematic bodies follow the scene transforms
// (MoveKinematic, velocity-correct), then the coalesced world step, the contact drain, and dynamic
// poses into the component pose double-buffer. Every render frame the subsystem writes scene
// transforms as lerp(prev, curr, FixedAlpha()). Transform ownership: for a dynamic body physics
// owns position and rotation (scene edits are ignored mid-simulation); for a kinematic one the
// scene owns them; a static one is immutable while simulating.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h" // RTTI_OBJECT (the Physics facade)
#include "Profiler/Profiler.h"       // PROFILE_SCOPE (compiles to nothing when disabled)
#include <cmath>

export module engine.physics;

export import :components;

import foundation.core;
import engine.domain;
import foundation.profiler;
import foundation.runtime;
import foundation.scene;
import engine.scene;
import foundation.script;
import foundation.script.facades; // foundation::script::Entity (the raycast/contact hit entity)
import foundation.physics;
import foundation.heightfield;
// No render imports here: the debug-draw path lives in PhysicsSubsystemImpl.cpp (a module
// implementation unit). Keeping heavyweight imports out of the interface matters for GCC's module
// loader (-fno-module-lazy consumers force-load the whole import graph).

using namespace foundation::core;
using namespace foundation::physics;
using namespace engine::scene;
using foundation::heightfield::Heightfield;

export namespace engine::physics
{
    // Foundation aliases (sibling engine::* namespaces would otherwise shadow these).
    namespace scene = foundation::scene;

    // The body user word carries the owning entity handle. EntityHandle is {u32 index, u32
    // generation}, exactly 64 bits and unique by construction (the generation rejects a reused
    // slot), so it packs losslessly, unlike the entity guid's low 64 bits, a lossy projection of
    // the 128-bit guid that two distinct entities can share. This subsystem is the only place that
    // packs and unpacks the word (the World-level u64 stays an opaque handle), so the helpers live
    // here.
    [[nodiscard]] inline u64 PackEntity(scene::EntityHandle handle) noexcept
    {
        return (static_cast<u64>(handle.index) << 32) | static_cast<u64>(handle.generation);
    }
    [[nodiscard]] inline scene::EntityHandle UnpackEntity(u64 value) noexcept
    {
        return scene::EntityHandle{static_cast<u32>(value >> 32),
                                   static_cast<u32>(value & 0xFFFFFFFFu)};
    }

    [[nodiscard]] inline bool IsDescendantOf(scene::Scene& scene, scene::EntityHandle child,
                                             scene::EntityHandle ancestor)
    {
        for (scene::EntityHandle e = child; e.IsAssigned(); e = scene.GetParent(e))
        {
            if (e == ancestor)
            {
                return true;
            }
        }
        return false;
    }

    /// What a described body points into (heightfield samples, the rim of a holed heightfield): it
    /// must outlive the description, until the body is made.
    struct BodyBuffers
    {
        Array<Array<f32>> heights;
        Array<Array<Float3>> rimPoints;
        Array<Array<u32>> rimIndices;
    };

    /// The backend a scene's world comes from: the active one. Physics is part of the engine, so
    /// with none registered the engine's own, Jolt, is registered (backed by `allocator`) and used.
    [[nodiscard]] IPhysicsBackend* ActivePhysicsBackend(IAllocator& allocator);

    /// What the backend `backend` (with `features`) cannot run of a component as authored, said for the log and the inspector, or
    /// empty when it runs all of it. A shape kind it lacks leaves the body (or the collider) out; a
    /// body asking continuous collision of a backend without it runs without; a character or a joint
    /// kind it lacks is not made, so the component does nothing and its script calls return their
    /// failure values.
    [[nodiscard]] String RigidBodyUnsupported(StringView backend, const PhysicsFeatures& features, const RigidBodyComponent& c);
    [[nodiscard]] String ColliderUnsupported(StringView backend, const PhysicsFeatures& features, const ColliderComponent& c);
    [[nodiscard]] String JointUnsupported(StringView backend, const PhysicsFeatures& features, const JointComponent& c);
    [[nodiscard]] String CharacterUnsupported(StringView backend, const PhysicsFeatures& features);

    /// The shapes a world shares among the bodies whose colliders name one collision shape resource.
    class ISharedCookedShapes
    {
    public:
        virtual ~ISharedCookedShapes() = default;
        /// The world's shape for `shape`, prepared on first ask; invalid when it builds nothing.
        [[nodiscard]] virtual ShapeHandle ShapeFor(CollisionShape& shape) = 0;
    };

    /// The body a RigidBodyComponent makes on `entity`: its settings, the entity's world pose, its
    /// own shape and the ColliderComponents under it (a compound at their offsets). Heightfield
    /// samples and a holed heightfield's rim are kept in `buffers`, which the desc points into and
    /// which must outlive it. False (logged) when the transform does not decompose or a shape's
    /// resource is missing. Body creation and the static geometry the navigation bake reads both
    /// describe bodies here. With `shared`, a cooked shape also names the world's shared shape for
    /// its resource (a body uses that); its geometry is described either way (the bake reads it).
    /// With `features`, a collider of a shape kind the backend lacks is left out (said in the log).
    [[nodiscard]] bool DescribeBody(scene::Scene& scene, const RigidBodyComponent& c, scene::EntityHandle entity,
                                    BodyDesc& out, BodyBuffers& buffers, ISharedCookedShapes* shared = nullptr,
                                    const PhysicsFeatures* features = nullptr);

    /// The entity events physics posts to its scene (Scene::PostEntityEvent), one to each side of a
    /// contact, which an entity's behaviors hear as on<Name>. A collision's arguments are the other
    /// entity, the point, the normal and the speed (an f64); a trigger's, the other entity alone. The
    /// other entity is an EntityHandle, unassigned when its body no longer maps to a live entity
    /// (an end after the body was destroyed).
    inline constexpr StringView kContactBeginEvent = u8"contactBegin";
    inline constexpr StringView kContactEndEvent = u8"contactEnd";
    inline constexpr StringView kTriggerEnterEvent = u8"triggerEnter";
    inline constexpr StringView kTriggerExitEvent = u8"triggerExit";

    class PhysicsSceneSystem final : public scene::SceneSystem, public scene::ISceneRayQuery, public IPhysicsReleaser,
                                     public ISharedCookedShapes
    {
    public:
        // ISharedCookedShapes: one world shape per collision shape resource, which every collider
        // naming it uses. The entry holds the resource, so a reloaded one (a new product) is a new
        // entry and never the old one's address reused; an entry only it still holds is let go at
        // the next reconcile.
        [[nodiscard]] ShapeHandle ShapeFor(CollisionShape& shape) override
        {
            for (const SharedShape& entry : m_sharedShapes)
            {
                if (entry.resource.Get() == &shape)
                {
                    return entry.handle;
                }
            }
            if (m_world.Get() == nullptr)
            {
                return {};
            }
            ShapeDesc data;
            data.kind = ShapeKind::Cooked;
            data.geometry = ViewOf(shape.geometry);
            data.cache = shape.CacheFor(m_world->BackendId());
            const ShapeHandle handle = m_world->CreateShape(data);
            m_sharedShapes.PushBack(SharedShape{RefPtr<CollisionShape>(&shape), handle});
            return handle;
        }
        [[nodiscard]] usize SharedShapeCount() const noexcept { return m_sharedShapes.Size(); }

        // IPhysicsReleaser: what a removed component held, dropped at the next reconcile.
        void ReleaseBody(BodyId body) override { m_releasedBodies.PushBack(body); }
        void ReleaseCharacter(CharacterId character) override { m_releasedCharacters.PushBack(character); }
        void ReleaseJoint(JointId joint) override { m_releasedJoints.PushBack(joint); }

        [[nodiscard]] bool IsSimulationOnly() const noexcept override { return true; }

        // Rays against the world's solid bodies for systems that do not depend on physics (foot IK
        // finds the ground under a foot): triggers are skipped, a checkpoint is not a floor.
        [[nodiscard]] scene::ISceneRayQuery* AsRayQuery() noexcept override { return this; }
        [[nodiscard]] bool CastRay(Float3 origin, Float3 direction, f32 maxDistance, u32 groupMask,
                                   scene::SceneRayHit& out) override
        {
            RayHit hit;
            if (m_world.Get() == nullptr ||
                !m_world->RayCast(origin, direction, maxDistance, hit, groupMask, true))
            {
                return false;
            }
            out.distance = hit.fraction * maxDistance;
            out.position = hit.position;
            out.normal = hit.normal;
            return true;
        }

        void OnSceneCreate(scene::Scene& scene) override { m_scene = &scene; }

        // Scene settings (edited in the scene inspector, persisted with the scene).
        [[nodiscard]] const TypeInfo* SettingsType() const noexcept override
        {
            return &TypeOf<PhysicsSceneSettings>();
        }
        [[nodiscard]] void* SettingsInstance() noexcept override { return &m_settings; }
        [[nodiscard]] StringView SettingsId() const noexcept override { return u8"physics"; }
        void SerializeSettings(ISerializer& ar) override
        {
            SerializePhysicsSceneSettings(ar, m_settings);
        }

        [[nodiscard]] PhysicsSceneSettings& Settings() noexcept { return m_settings; }
        [[nodiscard]] IPhysicsWorld* World() noexcept { return m_world.Get(); }
        [[nodiscard]] Span<const ContactEvent> Events() const noexcept
        {
            return Span<const ContactEvent>{m_events.Data(), m_events.Size()};
        }


        // ---- play lifecycle ----

        void OnSceneStarted() override
        {
            // Scene::Start guarantees world matrices are current before this fires, so bodies build
            // from the authored layout, never from identity matrices before the first update.
            PhysicsWorldSettings settings;
            settings.gravity = m_settings.gravity;
            settings.maxBodies = Max(m_settings.maxBodies, 1u);
            settings.maxBodyPairs = Max(m_settings.maxBodyPairs, 1u);
            settings.maxContactConstraints = Max(m_settings.maxContactConstraints, 1u);
            for (usize i = 0; i < m_settings.groupCollides.Size() && i < kCollisionGroupCount; ++i)
            {
                settings.groupCollides[i] = m_settings.groupCollides[i];
            }
            IPhysicsBackend* backend = ActivePhysicsBackend(DefaultAllocator());
            if (backend == nullptr)
            {
                LOG_ERROR(u8"Physics", u8"no physics backend is registered: the scene runs without physics");
                return;
            }
            m_world = backend->CreateWorld(settings, DefaultAllocator());
            if (m_world.Get() == nullptr)
            {
                LOG_ERROR(u8"Physics", u8"the '{}' physics backend made no world: the scene runs without physics", backend->Id());
                return;
            }
            m_backendId = String(backend->Id());
            m_features = backend->Features();
            SetReleasers(this); // a component removed while the world runs gives its body back
            BuildBodies();
            BuildStaticCapsules();
            BuildJoints();
            BuildCharacters();
        }

        void OnSceneStopped() override
        {
            SetReleasers(nullptr); // what the world held goes with it
            m_releasedBodies.Clear();
            m_releasedCharacters.Clear();
            m_releasedJoints.Clear();
            auto* bodies = m_scene->GetSystem<RigidBodyComponentManager>();
            if (bodies != nullptr)
            {
                bodies->ForEachEdit(
                    [](RigidBodyComponent& c, scene::EntityHandle)
                    {
                        c.body = BodyId{};
                        c.simActive = false;
                        // The queue is run-scoped: an impulse queued in the last frame before Stop
                        // must not fire as an unexplained kick at the next Play.
                        c.pendingImpulse = Float3{0, 0, 0};
                        c.hasPendingVelocity = false;
                        c.heldForce = Float3{0, 0, 0};
                    });
            }
            if (auto* joints = m_scene->GetSystem<JointComponentManager>())
            {
                joints->ForEachEdit(
                    [](JointComponent& c, scene::EntityHandle)
                    {
                        c.joint = JointId{};
                        c.simActive = false;
                    });
            }
            if (auto* characters = m_scene->GetSystem<CharacterComponentManager>())
            {
                characters->ForEachEdit(
                    [](CharacterComponent& c, scene::EntityHandle)
                    {
                        c.character = CharacterId{};
                        c.simActive = false;
                    });
            }
            m_events.Clear();
            m_pendingCapsuleSources.Clear(); // the capsule bodies drop with the world
            m_capsuleWait = 0.0f;
            m_warnedCapsules = false;
            m_sharedShapes.Clear(); // the world's shapes go with it
            m_world = nullptr;
        }

        void OnFixedUpdate(f32 fixedDeltaTime) override
        {
            if (m_world.Get() == nullptr)
            {
                return;
            }
            scene::Scene& scene = *m_scene;
            auto* bodies = scene.GetSystem<RigidBodyComponentManager>();
            if (bodies == nullptr)
            {
                return;
            }
            PROFILE_SCOPE("Physics.Step");

            RetryStaticCapsules(fixedDeltaTime); // a source still resolving at start, solid once ready

            ReconcileActiveState(); // active edges settle before this step simulates

            // A dynamic body whose entity was moved by someone else since the last write (a script,
            // the editor's gizmo) is moved there: a teleport, its velocity kept.
            bodies->ForEachEdit(
                [&](RigidBodyComponent& c, scene::EntityHandle e)
                {
                    if (!c.body.IsValid() || c.effectiveMotion != MotionKind::Dynamic)
                    {
                        return;
                    }
                    Float3 position, scale;
                    Quaternion rotation;
                    if (!Decompose(scene.GetWorldMatrix(e), position, rotation, scale))
                    {
                        return;
                    }
                    const Float3 d = position - c.writtenPosition;
                    const f32 turn = Abs(Dot(rotation, c.writtenRotation)); // 1: the same rotation
                    if (Dot(d, d) <= 1e-6f && turn >= 0.99999f)
                    {
                        return;
                    }
                    m_world->SetBodyTransform(c.body, position, rotation);
                    c.prevPosition = c.currPosition = c.writtenPosition = position;
                    c.prevRotation = c.currRotation = c.writtenRotation = rotation;
                });

            // Kinematics follow the scene (a velocity-correct move toward this step's target).
            bodies->ForEachEdit(
                [&](RigidBodyComponent& c, scene::EntityHandle e)
                {
                    if (!c.body.IsValid() || c.effectiveMotion != MotionKind::Kinematic)
                    {
                        return;
                    }
                    Float3 position;
                    Quaternion rotation;
                    Float3 scale;
                    if (Decompose(scene.GetWorldMatrix(e), position, rotation, scale))
                    {
                        m_world->MoveKinematic(c.body, position, rotation, fixedDeltaTime);
                    }
                });

            // Held forces (ScenePhysics.setForce): Jolt clears a force after each step, so a force
            // a script holds is added again before every step it should act in.
            bodies->ForEachEdit(
                [&](RigidBodyComponent& c, scene::EntityHandle)
                {
                    if (c.body.IsValid() && c.effectiveMotion == MotionKind::Dynamic &&
                        (c.heldForce.x != 0.0f || c.heldForce.y != 0.0f || c.heldForce.z != 0.0f))
                    {
                        m_world->AddForce(c.body, c.heldForce);
                    }
                });

            // Motor sync: component fields are live (inspector and gameplay edits apply next step).
            if (auto* joints = scene.GetSystem<JointComponentManager>())
            {
                joints->ForEachEdit(
                    [&](JointComponent& c, scene::EntityHandle)
                    {
                        if (c.joint.IsValid())
                        {
                            m_world->SetJointMotor(c.joint, c.motorEnabled, c.motorTargetVelocity);
                        }
                    });
            }

            m_world->Step(fixedDeltaTime,
                          m_settings.collisionSteps < 1 ? 1 : m_settings.collisionSteps);

            m_events.Clear();
            m_world->DrainContacts(m_events);
            // Post each drained batch at the physics tick: m_events is cleared every substep, so a
            // frame with several substeps would lose all but the last if they were read once per
            // frame. Posted here (a safe top level, not nested in any script call); sinks only queue.
            PostContacts();

            // Characters: the standard velocity recipe (grounded: planar move and a one-shot jump;
            // airborne: keep the gravity-integrated fall, steer planar), then sweep.
            if (auto* characters = scene.GetSystem<CharacterComponentManager>())
            {
                const Float3 gravity = m_world->Gravity();
                characters->ForEachEdit(
                    [&](CharacterComponent& c, scene::EntityHandle)
                    {
                        if (!c.character.IsValid())
                        {
                            return;
                        }
                        // Teleport or respawn (setPosition): snap the CharacterVirtual, drop
                        // momentum, and skip this step's integration so the snap is exact
                        // (interpolation snaps too: prev == curr). Ground re-evaluates on the next
                        // step.
                        if (c.teleportPending)
                        {
                            m_world->SetCharacterPosition(c.character, c.teleportTo);
                            m_world->SetCharacterVelocity(c.character, Float3{0, 0, 0});
                            c.moveVelocity = Float3{0, 0, 0};
                            c.driveVelocity = Float3{0, 0, 0};
                            c.velocity = Float3{0, 0, 0};
                            c.groundNormal = Float3{0, 1, 0};
                            c.jumpSpeed = 0.0f;
                            c.launchPending = false;
                            c.prevPosition = c.teleportTo;
                            c.currPosition = c.teleportTo;
                            c.ground = CharacterGround::InAir;
                            c.teleportPending = false;
                            return;
                        }
                        const Float3 current = m_world->CharacterVelocity(c.character);
                        Float3 velocity{c.moveVelocity.x, 0.0f, c.moveVelocity.z};
                        if (c.driving)
                        {
                            velocity = c.driveVelocity;
                            c.launchPending = false;
                            c.jumpSpeed = 0.0f;
                        }
                        else if (c.launchPending)
                        {
                            // A launch sets the vertical speed wherever the character is.
                            velocity.y = c.launchSpeed;
                            c.launchPending = false;
                            c.jumpSpeed = 0.0f;
                        }
                        else if (c.ground == CharacterGround::OnGround)
                        {
                            if (c.jumpSpeed > 0.0f)
                            {
                                velocity.y = c.jumpSpeed;
                                c.jumpSpeed = 0.0f;
                            }
                        }
                        else
                        {
                            velocity.y = current.y + gravity.y * fixedDeltaTime;
                        }
                        m_world->SetCharacterStrength(c.character, c.maxStrength); // live push force
                        m_world->SetCharacterVelocity(c.character, velocity);
                        m_world->UpdateCharacter(c.character, fixedDeltaTime);
                        c.ground = m_world->GetCharacterGround(c.character);
                        c.prevPosition = c.currPosition;
                        c.currPosition = m_world->CharacterPosition(c.character);
                        c.groundNormal = m_world->CharacterGroundNormal(c.character);
                        // The motion the sweep allowed, not the velocity asked for: a wall or a
                        // slope bends it, and a script integrating momentum needs what happened.
                        const Float3 moved = c.currPosition - c.prevPosition;
                        c.velocity = moved * (1.0f / fixedDeltaTime);
                    });
            }

            // Dynamic poses into the double-buffer (prev <- curr <- world).
            bodies->ForEachEdit(
                [&](RigidBodyComponent& c, scene::EntityHandle)
                {
                    if (!c.body.IsValid() || c.effectiveMotion != MotionKind::Dynamic)
                    {
                        return;
                    }
                    c.prevPosition = c.currPosition;
                    c.prevRotation = c.currRotation;
                    m_world->GetBodyTransform(c.body, c.currPosition, c.currRotation);
                });
        }

        /// Render-frame interpolation (driven by the subsystem with the engine's fixed alpha):
        /// dynamic entities' scene transforms become lerp(prev, curr, alpha). Writes world poses
        /// converted to local against the current parent.
        void ApplyInterpolation(f32 alpha)
        {
            if (m_world.Get() == nullptr || m_scene == nullptr || !m_scene->SimulationEnabled())
            {
                return;
            }
            scene::Scene& scene = *m_scene;
            auto* bodies = scene.GetSystem<RigidBodyComponentManager>();
            if (bodies == nullptr)
            {
                return;
            }
            bodies->ForEachEdit(
                [&](RigidBodyComponent& c, scene::EntityHandle e)
                {
                    if (!c.body.IsValid() || c.effectiveMotion != MotionKind::Dynamic)
                    {
                        return;
                    }
                    const Float3 position{
                        c.prevPosition.x + (c.currPosition.x - c.prevPosition.x) * alpha,
                        c.prevPosition.y + (c.currPosition.y - c.prevPosition.y) * alpha,
                        c.prevPosition.z + (c.currPosition.z - c.prevPosition.z) * alpha};
                    const Quaternion rotation = Slerp(c.prevRotation, c.currRotation, alpha);
                    c.writtenPosition = position; // what the entity holds now: the teleport check's base
                    c.writtenRotation = rotation;

                    // World -> local against the parent (scale preserved from the current local).
                    Transform local = scene.GetLocalTransform(e);
                    scene::EntityHandle parent = scene.GetParent(e);
                    if (parent.IsAssigned())
                    {
                        const Float4x4 world =
                            Transform{position, rotation, Float3{1, 1, 1}}.ToMatrix();
                        const Float4x4 parentInverse = Inverse(scene.GetWorldMatrix(parent));
                        Float3 lp, ls;
                        Quaternion lr;
                        if (Decompose(world * parentInverse, lp, lr, ls))
                        {
                            local.position = lp;
                            local.rotation = lr;
                        }
                    }
                    else
                    {
                        local.position = position;
                        local.rotation = rotation;
                    }
                    scene.SetLocalTransform(e, local);
                });

            if (auto* characters = scene.GetSystem<CharacterComponentManager>())
            {
                characters->ForEachEdit(
                    [&](CharacterComponent& c, scene::EntityHandle e)
                    {
                        if (!c.character.IsValid())
                        {
                            return;
                        }
                        const Float3 position{
                            c.prevPosition.x + (c.currPosition.x - c.prevPosition.x) * alpha,
                            c.prevPosition.y + (c.currPosition.y - c.prevPosition.y) * alpha,
                            c.prevPosition.z + (c.currPosition.z - c.prevPosition.z) * alpha};
                        Transform local = scene.GetLocalTransform(e);
                        scene::EntityHandle parent = scene.GetParent(e);
                        if (parent.IsAssigned())
                        {
                            const Float4x4 world =
                                Transform{position, local.rotation, Float3{1, 1, 1}}.ToMatrix();
                            Float3 lp, ls;
                            Quaternion lr;
                            if (Decompose(world * Inverse(scene.GetWorldMatrix(parent)), lp, lr,
                                          ls))
                            {
                                local.position = lp;
                            }
                        }
                        else
                        {
                            local.position = position;
                        }
                        scene.SetLocalTransform(e, local); // rotation untouched (scene-owned)
                    });
            }
        }

        [[nodiscard]] scene::Scene* ScenePtr() const noexcept { return m_scene; }

    private:
        // After BuildBodies: joints reference the already-created bodies.
        void BuildJoints()
        {
            scene::Scene& scene = *m_scene;
            auto* joints = scene.GetSystem<JointComponentManager>();
            auto* bodies = scene.GetSystem<RigidBodyComponentManager>();
            if (joints == nullptr || bodies == nullptr)
            {
                return;
            }
            joints->ForEachEdit(
                [&](JointComponent& c, scene::EntityHandle e)
                {
                    if (!scene.IsEffectivelyActive(e))
                    {
                        c.simActive = false; // reconciled on the activation edge
                        return;
                    }
                    c.simActive = true;
                    CreateJointForEntity(c, e, /*logFailures=*/true);
                });
        }

        // One entity's joint build (scene start and reconcile). `logFailures` is set only on the
        // scene-start path: the reconcile retries silently, since a missing or invalid endpoint
        // there usually means the target is inactive for now, which is a state, not a mistake. A
        // joint re-created on reactivation anchors at the entity's current pose.
        void CreateJointForEntity(JointComponent& c, scene::EntityHandle e, bool logFailures)
        {
            scene::Scene& scene = *m_scene;
            const String unsupported = JointUnsupported(m_backendId.AsView(), m_features, c);
            if (!unsupported.IsEmpty())
            {
                if (logFailures)
                {
                    LOG_WARNING(u8"Physics", u8"'{}': {}", scene.GetEntityName(e), unsupported.AsView());
                }
                return;
            }
            auto* bodies = scene.GetSystem<RigidBodyComponentManager>();
            if (bodies == nullptr)
            {
                return;
            }
            {
                {
                    const RigidBodyComponent* own = bodies->Get(e);
                    if (own == nullptr)
                    {
                        if (logFailures)
                        {
                            LOG_WARNING(u8"Physics",
                                                 u8"'{}': joint needs a rigid body on its entity",
                                                 scene.GetEntityName(e));
                        }
                        return;
                    }
                    if (!own->body.IsValid())
                    {
                        return; // body pending (inactive at start, or failed); the reconcile retries
                    }
                    BodyId target; // invalid = world attachment
                    if (!c.targetEntity.IsNil())
                    {
                        scene::EntityHandle t = scene.FindEntity(c.targetEntity.id);
                        const RigidBodyComponent* targetBody = t.IsAssigned() ? bodies->Get(t) : nullptr;
                        if (targetBody == nullptr)
                        {
                            if (logFailures)
                            {
                                LOG_WARNING(u8"Physics",
                                                     u8"'{}': joint target entity has no rigid "
                                                     u8"body - joint skipped",
                                                     scene.GetEntityName(e));
                            }
                            return;
                        }
                        if (!targetBody->body.IsValid())
                        {
                            return; // target inactive right now; rebuilt when it returns
                        }
                        target = targetBody->body;
                    }
                    else
                    {
                        for (scene::EntityHandle p = scene.GetParent(e); p.IsAssigned();
                             p = scene.GetParent(p))
                        {
                            const RigidBodyComponent* parentBody = bodies->Get(p);
                            if (parentBody != nullptr && parentBody->body.IsValid())
                            {
                                target = parentBody->body;
                                break;
                            }
                        }
                    }

                    JointDesc desc;
                    desc.kind = c.kind;
                    desc.bodyA = own->body;
                    desc.bodyB = target;
                    const Float4x4 world = scene.GetWorldMatrix(e);
                    desc.anchor = TransformPoint(c.localAnchor, world);
                    Float3 position, scale;
                    Quaternion rotation;
                    desc.axis = Decompose(world, position, rotation, scale)
                                    ? RotateVector(rotation, c.localAxis)
                                    : c.localAxis;
                    desc.limitMin = c.limitMin;
                    desc.limitMax = c.limitMax;
                    desc.minDistance = c.minDistance;
                    desc.maxDistance = c.maxDistance;
                    desc.motorEnabled = c.motorEnabled;
                    desc.motorTargetVelocity = c.motorTargetVelocity;
                    desc.motorLimit = c.motorLimit;
                    c.joint = m_world->CreateJoint(desc);
                    if (!c.joint.IsValid() && logFailures)
                    {
                        LOG_WARNING(u8"Physics", u8"'{}': joint creation failed",
                                             scene.GetEntityName(e));
                    }
                }
            }
        }

        // The joint's own body is there and live (its rigid body may have been taken off).
        [[nodiscard]] bool JointBodyReady(scene::EntityHandle e)
        {
            auto* bodies = m_scene->GetSystem<RigidBodyComponentManager>();
            const RigidBodyComponent* own = (bodies != nullptr) ? bodies->Get(e) : nullptr;
            return own != nullptr && own->body.IsValid();
        }

        // A joint holding a body released this reconcile lets go now, before that body is destroyed:
        // one with no named target is bound to the nearest body above it, which JointTargetReady
        // does not see leave (its rigid body taken off). It is rebuilt at the next reconcile, on the
        // next body above it or the world.
        [[nodiscard]] bool HoldsReleasedBody(JointId joint) const
        {
            if (!joint.IsValid())
            {
                return false;
            }
            for (BodyId body : m_releasedBodies)
            {
                if (m_world->JointHolds(joint, body))
                {
                    return true;
                }
            }
            return false;
        }

        // Destroys every joint holding `body` and clears its component's handle, before the body
        // itself is destroyed: the next reconcile's joint pass finds the joint wanted and not there,
        // and makes it again on whatever body the entity has then.
        void DropJointsHolding(BodyId body)
        {
            auto* joints = (m_scene != nullptr) ? m_scene->GetSystem<JointComponentManager>() : nullptr;
            if (joints == nullptr || !body.IsValid())
            {
                return;
            }
            joints->ForEachEdit(
                [&](JointComponent& c, scene::EntityHandle)
                {
                    if (c.joint.IsValid() && m_world->JointHolds(c.joint, body))
                    {
                        m_world->DestroyJoint(c.joint);
                        c.joint = JointId{};
                    }
                });
        }

        // The managers hand back what removed components held to `releaser` (this while the world
        // runs; null when there is none).
        void SetReleasers(IPhysicsReleaser* releaser)
        {
            if (m_scene == nullptr)
            {
                return;
            }
            if (auto* bodies = m_scene->GetSystem<RigidBodyComponentManager>())
            {
                bodies->SetReleaser(releaser);
            }
            if (auto* characters = m_scene->GetSystem<CharacterComponentManager>())
            {
                characters->SetReleaser(releaser);
            }
            if (auto* joints = m_scene->GetSystem<JointComponentManager>())
            {
                joints->SetReleaser(releaser);
            }
        }

        // Explicit-target readiness: a nil target (world or ancestor attachment) is always ready;
        // otherwise the target entity must resolve, be effectively active, and have a live body.
        // The effective-active term matters because joints reconcile before bodies: on the tick a
        // target deactivates, its body is still alive during the joint pass, so gating on body
        // validity alone would keep the joint one tick past its dying body (a Jolt constraint
        // referencing a removed body). Activation is symmetric: the rebuilt body appears a pass
        // later, so the joint returns on the following tick through the silent-retry path.
        [[nodiscard]] bool JointTargetReady(JointComponent& c)
        {
            if (c.targetEntity.IsNil())
            {
                return true;
            }
            scene::EntityHandle t = m_scene->FindEntity(c.targetEntity.id);
            if (!t.IsAssigned() || !m_scene->IsEffectivelyActive(t))
            {
                return false;
            }
            auto* bodies = m_scene->GetSystem<RigidBodyComponentManager>();
            const RigidBodyComponent* tb = (bodies != nullptr) ? bodies->Get(t) : nullptr;
            return tb != nullptr && tb->body.IsValid();
        }

        // Reconcile the Jolt world against effective-active edges (a per-component latch:
        // independent of order, self-correcting, and unaffected by entities loading before their
        // components). Deactivation destroys the body, character or joint (Jolt steps everything in
        // its world, so merely skipping the sync would not stop it); activation rebuilds from the
        // current pose with cleared momentum.
        void ReconcileActiveState()
        {
            scene::Scene& scene = *m_scene;
            // What removed components held (their entities destroyed, or the components taken
            // off): the joints now, the bodies and characters after the joint pass below has let go
            // of any joint still holding one (HoldsReleasedBody).
            for (JointId joint : m_releasedJoints)
            {
                m_world->DestroyJoint(joint);
            }
            m_releasedJoints.Clear();
            // Joints first (teardown in dependency order, the reverse of scene start's
            // bodies-then-joints build): a joint referencing an entity whose body dies in this
            // reconcile must be destroyed while both bodies are still alive, so the surviving side
            // gets its release wake. The foundation DestroyJoint is safe by id in any order; this
            // order keeps the semantics right.
            if (auto* joints = scene.GetSystem<JointComponentManager>())
            {
                // Joints reconcile on the full want/have compare, not just their own entity's edge:
                // an active entity's joint must also drop when its explicit target deactivates
                // (that body is gone) and return when the target does.
                joints->ForEachEdit(
                    [&](JointComponent& c, scene::EntityHandle e)
                    {
                        const bool eff = scene.IsEffectivelyActive(e);
                        c.simActive = eff;
                        // A joint kind the backend lacks is never made (said once, at start).
                        const bool want = eff && m_features.HasJoint(c.kind) && JointBodyReady(e) &&
                                          JointTargetReady(c) && !HoldsReleasedBody(c.joint);
                        const bool have = c.joint.IsValid();
                        if (want == have)
                        {
                            return;
                        }
                        if (!want)
                        {
                            m_world->DestroyJoint(c.joint);
                            c.joint = JointId{};
                        }
                        else
                        {
                            CreateJointForEntity(c, e, /*logFailures=*/false);
                        }
                    });
            }
            for (BodyId body : m_releasedBodies)
            {
                m_world->DestroyBody(body);
            }
            m_releasedBodies.Clear();
            for (CharacterId character : m_releasedCharacters)
            {
                m_world->DestroyCharacter(character);
            }
            m_releasedCharacters.Clear();
            ReleaseUnheldShapes();
            if (auto* bodies = scene.GetSystem<RigidBodyComponentManager>())
            {
                bodies->ForEachEdit(
                    [&](RigidBodyComponent& c, scene::EntityHandle e)
                    {
                        const bool eff = scene.IsEffectivelyActive(e);
                        if (eff == c.simActive && c.body.IsValid() &&
                            (BuiltSignature(c) != c.builtSignature || Rescaled(scene, c, e)))
                        {
                            // Edited while live (an inspector field, a script, a rescale): built
                            // again from what it is now, keeping its motion. A joint holding it lets
                            // go first: the joint pass ran before this one and found it wanted and
                            // present, so it would stay on the destroyed body, the new one free.
                            const Float3 velocity = m_world->LinearVelocity(c.body);
                            DropJointsHolding(c.body);
                            m_world->DestroyBody(c.body);
                            c.body = BodyId{};
                            CreateBodyForEntity(c, e);
                            if (c.body.IsValid() && c.effectiveMotion == MotionKind::Dynamic)
                            {
                                m_world->SetLinearVelocity(c.body, velocity);
                            }
                            return;
                        }
                        if (eff == c.simActive)
                        {
                            // A queued impulse lives only until the assembly right after it was
                            // queued (spawn, then launch). If the body is still not valid here (the
                            // build failed, or the entity is inactive), drop the queue; otherwise a
                            // script calling applyImpulse every frame accumulates an unbounded
                            // launch that fires whenever the body finally appears.
                            if (!c.body.IsValid())
                            {
                                c.pendingImpulse = Float3{0, 0, 0};
                                c.hasPendingVelocity = false;
                            }
                            return;
                        }
                        c.simActive = eff;
                        if (!eff)
                        {
                            if (c.body.IsValid())
                            {
                                m_world->DestroyBody(c.body);
                                c.body = BodyId{};
                            }
                            // Impulses queued while active die with the body; re-activation must
                            // not launch a sum accumulated across the inactive window.
                            c.pendingImpulse = Float3{0, 0, 0};
                            c.hasPendingVelocity = false;
                        }
                        else if (!c.body.IsValid())
                        {
                            CreateBodyForEntity(c, e);
                        }
                    });
            }
            if (auto* characters = scene.GetSystem<CharacterComponentManager>())
            {
                characters->ForEachEdit(
                    [&](CharacterComponent& c, scene::EntityHandle e)
                    {
                        const bool eff = scene.IsEffectivelyActive(e);
                        if (eff == c.simActive)
                        {
                            return;
                        }
                        c.simActive = eff;
                        if (!eff)
                        {
                            if (c.character.IsValid())
                            {
                                m_world->DestroyCharacter(c.character);
                                c.character = CharacterId{};
                            }
                        }
                        else if (!c.character.IsValid())
                        {
                            CreateCharacterForEntity(c, e);
                        }
                    });
            }
        }

        void BuildCharacters()
        {
            scene::Scene& scene = *m_scene;
            auto* characters = scene.GetSystem<CharacterComponentManager>();
            if (characters == nullptr)
            {
                return;
            }
            characters->ForEachEdit(
                [&](CharacterComponent& c, scene::EntityHandle e)
                {
                    if (!scene.IsEffectivelyActive(e))
                    {
                        c.simActive = false; // built on the activation edge instead
                        return;
                    }
                    c.simActive = true;
                    CreateCharacterForEntity(c, e);
                });
        }

        // One entity's CharacterVirtual build (scene start and the activation edge; a re-created
        // character starts at the current pose with cleared momentum).
        void CreateCharacterForEntity(CharacterComponent& c, scene::EntityHandle e)
        {
            scene::Scene& scene = *m_scene;
            const String unsupported = CharacterUnsupported(m_backendId.AsView(), m_features);
            if (!unsupported.IsEmpty())
            {
                LOG_WARNING(u8"Physics", u8"'{}': {}", scene.GetEntityName(e), unsupported.AsView());
                return;
            }
            {
                {
                    Float3 position, scale;
                    Quaternion rotation;
                    if (!Decompose(scene.GetWorldMatrix(e), position, rotation, scale))
                    {
                        return;
                    }
                    CharacterDesc desc;
                    desc.capsuleRadius = c.radius;
                    desc.capsuleHalfHeight = c.halfHeight;
                    desc.maxSlopeDegrees = c.maxSlopeDegrees;
                    desc.mass = c.mass;
                    desc.maxStrength = c.maxStrength;
                    desc.stepUp = c.stepUp;
                    desc.stepDown = c.stepDown;
                    desc.position = position;
                    desc.userData = PackEntity(e); // lossless entity reverse-map (see PackEntity)
                    c.character = m_world->CreateCharacter(desc);
                    c.ground = CharacterGround::InAir;
                    c.prevPosition = c.currPosition = position;
                    c.moveVelocity = Float3{0, 0, 0};
                    c.jumpSpeed = 0.0f;
                    c.launchPending = false;
                    c.teleportPending = false;
                }
            }
        }

        // Static content without an entity per piece (a forest's trunks): every system that is an
        // IStaticColliderSource gives its capsules, one static body each in its group, owned by no
        // entity. A source not ready yet is asked again each step.
        void BuildStaticCapsules()
        {
            m_scene->ForEachSystem(
                [&](scene::SceneSystem& system)
                {
                    if (scene::IStaticColliderSource* source = system.AsStaticColliderSource())
                    {
                        CollectCapsules(*source);
                    }
                });
        }

        void CollectCapsules(scene::IStaticColliderSource& source)
        {
            Array<scene::StaticCapsule> capsules;
            if (!source.CollectStaticCapsules(*m_scene, capsules))
            {
                m_pendingCapsuleSources.PushBack(&source);
                return;
            }
            for (const scene::StaticCapsule& capsule : capsules)
            {
                CreateCapsuleBody(capsule);
            }
        }

        void RetryStaticCapsules(f32 dt)
        {
            if (m_pendingCapsuleSources.IsEmpty())
            {
                return;
            }
            Array<scene::IStaticColliderSource*> pending = Move(m_pendingCapsuleSources);
            m_pendingCapsuleSources.Clear();
            for (scene::IStaticColliderSource* source : pending)
            {
                CollectCapsules(*source);
            }
            m_capsuleWait += dt;
            if (!m_pendingCapsuleSources.IsEmpty() && m_capsuleWait > 5.0f && !m_warnedCapsules)
            {
                m_warnedCapsules = true;
                LOG_WARNING(u8"Physics",
                            u8"{} static collider source(s) still not ready after 5 s: their content "
                            u8"is not solid until it is",
                            m_pendingCapsuleSources.Size());
            }
        }

        // An upright capsule from `foot` up `height` (the whole capsule; the cylinder between the
        // caps is height - 2 radius, at least 0: a short one is a sphere sitting on the foot).
        void CreateCapsuleBody(const scene::StaticCapsule& capsule)
        {
            if (capsule.radius <= 0.0f)
            {
                return;
            }
            BodyDesc desc;
            desc.motion = MotionKind::Static;
            desc.layer = PhysicsLayer::Static;
            desc.group = capsule.group;
            ShapeDesc shape;
            const f32 cylinder = Max(capsule.height - 2.0f * capsule.radius, 0.0f);
            shape.kind = cylinder > 0.0f ? ShapeKind::Capsule : ShapeKind::Sphere;
            shape.radius = capsule.radius;
            shape.halfHeight = cylinder * 0.5f;
            desc.shapes.PushBack(shape);
            desc.position = capsule.foot + Float3{0.0f, capsule.radius + cylinder * 0.5f, 0.0f};
            // Owned by no entity, said explicitly: the default word 0 unpacks as (index 0,
            // generation 0), which a live entity never is (a slot's generation starts at 1), but a
            // query reading it should not lean on that.
            desc.userData = PackEntity(scene::EntityHandle::Invalid());
            (void)m_world->CreateBody(desc);
        }

        void BuildBodies()
        {
            scene::Scene& scene = *m_scene;
            auto* bodies = scene.GetSystem<RigidBodyComponentManager>();
            if (bodies == nullptr)
            {
                return;
            }

            bodies->ForEachEdit(
                [&](RigidBodyComponent& c, scene::EntityHandle e)
                {
                    // Effectively inactive entities enter the world with no body: the reconcile
                    // pass creates it on the activation edge (a scene that starts with the entity
                    // inactive never simulates it).
                    if (!scene.IsEffectivelyActive(e))
                    {
                        c.simActive = false;
                        return;
                    }
                    c.simActive = true;
                    CreateBodyForEntity(c, e);
                });
        }

        // One entity's body build (shared by scene start and the activation edge). Reads the
        // entity's current world transform: a body re-created on reactivation starts from where the
        // entity is now, with zero velocity.
        // The entity's world scale, the body built at.
        [[nodiscard]] static Float3 WorldScale(scene::Scene& scene, scene::EntityHandle e)
        {
            Float3 position, scale;
            Quaternion rotation;
            return Decompose(scene.GetWorldMatrix(e), position, rotation, scale) ? scale : Float3{1, 1, 1};
        }

        // Whether the entity's scale moved off the one the body was built at. Compared with a
        // tolerance: a decomposed matrix's scale wavers in its last bits from frame to frame (1.0, then
        // 0.9999999), and a body rebuilt for that lost its joints, made again at the body's pose then,
        // so a hinged flag slid down its pole a little each time.
        [[nodiscard]] static bool Rescaled(scene::Scene& scene, const RigidBodyComponent& c, scene::EntityHandle e)
        {
            const Float3 scale = WorldScale(scene, e);
            const auto moved = [](f32 now, f32 built) { return Abs(now - built) > 1e-4f * Max(Abs(built), 1.0f); };
            return moved(scale.x, c.builtScale.x) || moved(scale.y, c.builtScale.y) || moved(scale.z, c.builtScale.z);
        }

        // What a body is built from besides its entity's scale: its authored fields and resources.
        [[nodiscard]] static u64 BuiltSignature(const RigidBodyComponent& c)
        {
            u64 h = 1469598103934665603ull;
            const auto mix = [&h](const void* data, usize size)
            {
                const u8* bytes = static_cast<const u8*>(data);
                for (usize i = 0; i < size; ++i)
                {
                    h = (h ^ bytes[i]) * 1099511628211ull;
                }
            };
            const auto value = [&mix](const auto& v) { mix(&v, sizeof(v)); };
            value(c.motion);
            value(c.layer);
            value(c.shape);
            value(c.halfExtents);
            value(c.radius);
            value(c.halfHeight);
            value(c.planeHalfExtent);
            value(c.friction);
            value(c.restitution);
            value(c.linearDamping);
            value(c.angularDamping);
            value(c.isTrigger);
            value(c.continuousCollision);
            value(c.mass);
            value(c.collisionGroup);
            const void* resources[] = {c.collisionShape.Get(), c.heightfield.Get(), c.material.Get()};
            mix(resources, sizeof(resources));
            return h;
        }

        // Lets go of shared shapes whose resource nothing else holds (released, or replaced by a
        // reload): the bodies made with them keep theirs.
        void ReleaseUnheldShapes()
        {
            for (usize i = m_sharedShapes.Size(); i-- > 0;)
            {
                if (m_sharedShapes[i].resource->RefCount() == 1)
                {
                    m_world->DestroyShape(m_sharedShapes[i].handle);
                    m_sharedShapes.RemoveAt(i);
                }
            }
        }

        void CreateBodyForEntity(RigidBodyComponent& c, scene::EntityHandle e)
        {
            scene::Scene& scene = *m_scene;
            {
                {
                    // Heightfield samples and rims kept alive until CreateBody, where Jolt copies them.
                    BodyBuffers buffers;
                    BodyDesc desc;
                    const String unsupported = RigidBodyUnsupported(m_backendId.AsView(), m_features, c);
                    if (!unsupported.IsEmpty())
                    {
                        LOG_WARNING(u8"Physics", u8"'{}': {}", scene.GetEntityName(e), unsupported.AsView());
                        if (c.shape == ShapeKind::Plane || c.shape == ShapeKind::Heightfield)
                        {
                            return; // its own shape is one the backend lacks
                        }
                    }
                    if (!DescribeBody(scene, c, e, desc, buffers, this, &m_features))
                    {
                        return;
                    }
                    if (!m_features.continuousCollision)
                    {
                        desc.continuousCollision = false;
                    }
                    const Float3 position = desc.position;
                    const Quaternion rotation = desc.rotation;

                    c.body = m_world->CreateBody(desc);
                    c.effectiveMotion = m_world->MotionOf(c.body); // static for a moving body over a static-only shape
                    c.prevPosition = c.currPosition = c.writtenPosition = position;
                    c.prevRotation = c.currRotation = c.writtenRotation = rotation;
                    c.builtSignature = BuiltSignature(c);
                    c.builtScale = WorldScale(scene, e);
                    // Flush an impulse queued before the body existed (spawn, then launch, such as
                    // a thrown paper): applyImpulse accumulated it on the component; apply it once
                    // now.
                    if (c.body.IsValid() &&
                        (c.pendingImpulse.x != 0.0f || c.pendingImpulse.y != 0.0f ||
                         c.pendingImpulse.z != 0.0f))
                    {
                        m_world->AddImpulse(c.body, c.pendingImpulse);
                        c.pendingImpulse = Float3{0, 0, 0};
                    }
                    if (c.body.IsValid() && c.hasPendingVelocity)
                    {
                        m_world->SetLinearVelocity(c.body, c.pendingVelocity);
                        c.hasPendingVelocity = false;
                    }
                    if (!c.body.IsValid())
                    {
                        LOG_WARNING(u8"Physics", u8"body creation failed for '{}'",
                                             scene.GetEntityName(e));
                    }
                }
            }
        }

        // Resolves every drained contact's packed user words back to live entities and posts it to
        // each side as an entity event. A side that does not resolve (destroyed body, stale slot)
        // gets none and is the other side's unassigned entity; a contact with neither side live is
        // dropped. At the physics tick, a safe top level: the sinks only queue.
        void PostContacts()
        {
            if (m_scene == nullptr || !m_scene->WantsEntityEvents())
            {
                return;
            }
            for (const ContactEvent& event : m_events)
            {
                const scene::EntityHandle unpackedA = UnpackEntity(event.userA);
                const scene::EntityHandle unpackedB = UnpackEntity(event.userB);
                const scene::EntityHandle a = m_scene->IsValid(unpackedA) ? unpackedA : scene::EntityHandle::Invalid();
                const scene::EntityHandle b = m_scene->IsValid(unpackedB) ? unpackedB : scene::EntityHandle::Invalid();
                StringView name;
                bool trigger = false;
                switch (event.kind)
                {
                case ContactKind::Begin: name = kContactBeginEvent; break;
                case ContactKind::End: name = kContactEndEvent; break;
                case ContactKind::TriggerEnter: name = kTriggerEnterEvent; trigger = true; break;
                case ContactKind::TriggerExit: name = kTriggerExitEvent; trigger = true; break;
                }
                const auto post = [&](scene::EntityHandle self, scene::EntityHandle other)
                {
                    if (!self.IsAssigned())
                        return;
                    const Variant args[] = {Variant::From<scene::EntityHandle>(other), Variant::From<Float3>(event.point),
                                            Variant::From<Float3>(event.normal),
                                            Variant::From<f64>(static_cast<f64>(event.speed))};
                    m_scene->PostEntityEvent(scene::EntityEvent{self, name, Span<const Variant>(args, trigger ? 1u : 4u)});
                };
                post(a, b);
                post(b, a);
            }
        }

        scene::Scene* m_scene = nullptr; // set by OnSceneCreate
        PhysicsSceneSettings m_settings;
        UniquePtr<IPhysicsWorld> m_world;
        String m_backendId;         // the backend the world came from
        PhysicsFeatures m_features; // and what it supports
        Array<ContactEvent> m_events;
        struct SharedShape
        {
            RefPtr<CollisionShape> resource;
            ShapeHandle handle;
        };
        Array<SharedShape> m_sharedShapes;
        Array<BodyId> m_releasedBodies;           // removed components' bodies, dropped at the next reconcile
        Array<CharacterId> m_releasedCharacters;
        Array<JointId> m_releasedJoints;
        Array<scene::IStaticColliderSource*> m_pendingCapsuleSources; // not ready at the last ask
        f32 m_capsuleWait = 0.0f;   // how long they have been waited for (s)
        bool m_warnedCapsules = false;
    };

    // The physics manager set for a scene, injected by the subsystem at runtime and by headless
    // scene consumers (Engine.Composition). Runtime wiring (contact listeners) stays with the
    // subsystem. A manager added here reaches the composition (Engine.Composition) automatically.
    inline void AddPhysicsSceneManagers(scene::Scene& scene)
    {
        scene.AddSystem<RigidBodyComponentManager>();
        scene.AddSystem<ColliderComponentManager>();
        scene.AddSystem<JointComponentManager>();
        scene.AddSystem<CharacterComponentManager>();
        scene.AddSystem<PhysicsSceneSystem>(); // carries the per-scene settings block
    }

    // The runtime subsystem: contributes the managers and system to the scene composition and
    // drives render-frame interpolation and debug draw with the engine's fixed alpha.
    class PhysicsSubsystem final : public foundation::runtime::Subsystem, public scene::ISceneObserver
    {
    public:
        // Before the scene subsystem (-500): the interpolation's local-transform writes must land
        // before Scene::Update recomputes world matrices, or rendering (which extracts world
        // matrices) would lag the physics poses by a frame.
        [[nodiscard]] i32 UpdateOrder() const noexcept override { return -600; }

        void OnSystemsReady(scene::Scene& scene) override
        {
            PhysicsSceneSystem* system = scene.GetSystem<PhysicsSceneSystem>();
            m_systems.PushBack(SceneEntry{&scene, system});
        }
        void OnDestroying(scene::Scene& scene) override
        {
            for (usize i = 0; i < m_systems.Size(); ++i)
            {
                if (m_systems[i].scene == &scene)
                {
                    m_systems.RemoveAt(i);
                    return;
                }
            }
        }

        // Defined in PhysicsSubsystemImpl.cpp: interpolation and debug wireframes (the render
        // dependency).
        void Update(f32 deltaTime) override;

    protected:
        void OnInit() override { RegisterPhysicsComponentReflection(); }
        void OnReady() override
        {
            if (foundation::runtime::SubsystemManager* context = Manager())
            {
            if (auto* scenes = context->GetSubsystem<engine::scene::SceneSubsystem>())
            {
                scenes->RegisterObserver(this, scene::SceneLifecycleStage::SystemsReady);
                scenes->RegisterObserver(this, scene::SceneLifecycleStage::Destroying);
            }
            }
        }
        void OnShutdown() override
        {
            if (foundation::runtime::SubsystemManager* context = Manager())
            {
            if (auto* scenes = context->GetSubsystem<engine::scene::SceneSubsystem>())
            {
                scenes->UnregisterObserver(this);
            }
            }
        }

        struct SceneEntry
        {
            scene::Scene* scene = nullptr;
            PhysicsSceneSystem* system = nullptr;
        };
        [[nodiscard]] Span<const SceneEntry> Systems() const noexcept
        {
            return Span<const SceneEntry>{m_systems.Data(), m_systems.Size()};
        }

    private:
        Array<SceneEntry> m_systems;
    };

    // An explicit ray-hit result: it travels by value from the rayCast that produced it, like every
    // other bound value handle. It carries the scene so entity()/impulse() resolve live state at
    // call time (never cached pointers).
    struct RayCastHit
    {
        scene::WeakSceneRef scene; // read through the scene's life: null once it is gone
        foundation::physics::BodyId body;
        u64 packedEntity = 0;
        bool hit = false;
        f32 distance = -1.0f; // world units to the hit; -1 on a miss
        Float3 position{0.0f, 0.0f, 0.0f};
        Float3 normal{0.0f, 0.0f, 0.0f};
        i32 surface = 0; // material slot of the hit face (cooked triangle meshes; 0 otherwise)

        // The entity the ray hit (unpacked from the body user word), or invalid on a miss or for a
        // body whose entity is no longer live.
        [[nodiscard]] foundation::script::Entity entity() const
        {
            if (!hit || scene == nullptr)
            {
                return foundation::script::Entity{};
            }
            const scene::EntityHandle handle = UnpackEntity(packedEntity);
            if (!scene->IsValid(handle))
            {
                return foundation::script::Entity{};
            }
            foundation::script::Entity e;
            e.scene = scene;
            e.entityIndex = handle.index;
            e.entityGeneration = handle.generation;
            return e;
        }

        // The physical material of the body the ray hit (its rigid body's `material`): what it is
        // made of, for a game deciding how a step on it sounds. Nil on a miss, for a body without
        // a material, and for one that is not a rigid body (a terrain's surface). Resolved at call
        // time, like entity().
        [[nodiscard]] Guid material() const
        {
            const foundation::script::Entity e = entity();
            if (!e.Live())
            {
                return Guid{};
            }
            auto* bodies = scene->GetSystem<RigidBodyComponentManager>();
            const RigidBodyComponent* rigid =
                bodies != nullptr ? bodies->Get(UnpackEntity(packedEntity)) : nullptr;
            return rigid != nullptr ? rigid->material.id : Guid{};
        }

        // Impulse on the hit body (no-op on a miss or a dead world). Resolves the world at call
        // time through the carried scene; the hit stores no world pointer.
        void impulse(f32 x, f32 y, f32 z) const
        {
            if (!hit || scene == nullptr)
            {
                return;
            }
            PhysicsSceneSystem* system = scene->GetSystem<PhysicsSceneSystem>();
            IPhysicsWorld* world = (system != nullptr) ? system->World() : nullptr;
            if (world != nullptr)
            {
                world->AddImpulse(body, Float3{x, y, z});
            }
        }
    };

    // Scene-bound physics handle, the reflected per-scene physics API. Shaped like
    // RigidBody.of(entity): `scene.physics` returns a handle whose operations act on that
    // scene's world (its PhysicsSceneSystem), not the first started scene. A plain value carrying
    // the scene pointer (returned by value: a concrete type, cross-backend, no hook slot); a null
    // scene, or a scene with no physics system, is a safe no-op.
    struct ScenePhysicsFacade
    {
        scene::WeakSceneRef scene; // read through the scene's life: null once it is gone

        [[nodiscard]] PhysicsSceneSystem* System() const
        {
            return scene != nullptr ? scene->GetSystem<PhysicsSceneSystem>() : nullptr;
        }
        [[nodiscard]] IPhysicsWorld* World() const
        {
            PhysicsSceneSystem* system = System();
            return (system != nullptr) ? system->World() : nullptr;
        }

        void setGravity(f32 x, f32 y, f32 z) { setGravity(Float3{x, y, z}); }
        void setGravity(Float3 gravity)
        {
            if (IPhysicsWorld* world = World())
            {
                world->SetGravity(gravity);
            }
        }
        [[nodiscard]] Float3 gravity() const
        {
            IPhysicsWorld* world = World();
            return world != nullptr ? world->Gravity() : Float3{0.0f, 0.0f, 0.0f};
        }
        [[nodiscard]] f32 gravityY() const { return gravity().y; }

        // The user word of `entity`'s bodies, to pass them over in a query; none for an invalid
        // entity or one of another scene.
        [[nodiscard]] Optional<u64> IgnoredWord(const foundation::script::Entity& entity) const
        {
            if (scene == nullptr || entity.scene.Get() != scene)
            {
                return {};
            }
            return PackEntity(entity.Handle());
        }

        // Ray against this scene's world, returning a RayCastHit
        // (hit/distance/position/normal/surface, entity() and impulse()); RayCastHit.hit is false
        // on a miss. `groupMask`: bit g considers collision group g. A ray that starts inside a
        // body (a character's own capsule) passes out of it; `ignore`'s bodies are passed over.
        [[nodiscard]] RayCastHit rayCast(Float3 from, Float3 direction, f32 maxDistance,
                                         u32 groupMask, foundation::script::Entity ignore) const
        {
            return RayCastIgnoring(from, direction, maxDistance, groupMask, IgnoredWord(ignore));
        }
        [[nodiscard]] RayCastHit rayCast(Float3 from, Float3 direction, f32 maxDistance,
                                         u32 groupMask) const
        {
            return RayCastIgnoring(from, direction, maxDistance, groupMask, {});
        }
        [[nodiscard]] RayCastHit RayCastIgnoring(Float3 from, Float3 direction, f32 maxDistance,
                                                 u32 groupMask, Optional<u64> ignore) const
        {
            RayCastHit result;
            result.scene = scene;
            IPhysicsWorld* world = World();
            if (world == nullptr)
            {
                return result;
            }
            RayHit hit;
            if (world->RayCast(from, direction, maxDistance, hit, groupMask, false, ignore))
            {
                result.hit = true;
                result.body = hit.body;
                result.packedEntity = hit.userData;
                result.distance = hit.fraction * maxDistance;
                result.position = hit.position;
                result.normal = hit.normal;
                result.surface = static_cast<i32>(hit.surface);
            }
            return result;
        }
        [[nodiscard]] RayCastHit rayCast(Float3 from, Float3 direction, f32 maxDistance) const
        {
            return rayCast(from, direction, maxDistance, 0xFFFFFFFFu);
        }
        [[nodiscard]] RayCastHit rayCast(f32 fromX, f32 fromY, f32 fromZ, f32 dirX, f32 dirY,
                                         f32 dirZ, f32 maxDistance) const
        {
            return rayCast(Float3{fromX, fromY, fromZ}, Float3{dirX, dirY, dirZ}, maxDistance,
                           0xFFFFFFFFu);
        }

        // A swept sphere (radius) from `from` along `direction` up to maxDistance, returning the
        // closest hit as a RayCastHit (hit is false on a miss). Like rayCast but with a volume: it
        // catches what a ray would slip past through a gap a fat projectile cannot pass.
        // `direction` must be unit length, as for rayCast, or `distance` scales by its length.
        [[nodiscard]] RayCastHit sphereCast(Float3 from, Float3 direction, f32 maxDistance,
                                            f32 radius, u32 groupMask,
                                            foundation::script::Entity ignore) const
        {
            return SphereCastIgnoring(from, direction, maxDistance, radius, groupMask, IgnoredWord(ignore));
        }
        [[nodiscard]] RayCastHit sphereCast(Float3 from, Float3 direction, f32 maxDistance,
                                            f32 radius, u32 groupMask) const
        {
            return SphereCastIgnoring(from, direction, maxDistance, radius, groupMask, {});
        }
        [[nodiscard]] RayCastHit SphereCastIgnoring(Float3 from, Float3 direction, f32 maxDistance,
                                                    f32 radius, u32 groupMask,
                                                    Optional<u64> ignore) const
        {
            RayCastHit result;
            result.scene = scene;
            IPhysicsWorld* world = World();
            if (world == nullptr)
            {
                return result;
            }
            QueryShape shape;
            shape.kind = ShapeKind::Sphere;
            shape.radius = radius;
            RayHit hit;
            if (world->ShapeCast(shape, from, Quaternion::Identity, direction, maxDistance, hit,
                                 groupMask, ignore))
            {
                result.hit = true;
                result.body = hit.body;
                result.packedEntity = hit.userData;
                result.distance = hit.fraction * maxDistance;
                result.position = hit.position;
                result.normal = hit.normal;
                result.surface = static_cast<i32>(hit.surface);
            }
            return result;
        }
        [[nodiscard]] RayCastHit sphereCast(Float3 from, Float3 direction, f32 maxDistance,
                                            f32 radius) const
        {
            return sphereCast(from, direction, maxDistance, radius, 0xFFFFFFFFu);
        }
        [[nodiscard]] RayCastHit sphereCast(f32 fromX, f32 fromY, f32 fromZ, f32 dirX, f32 dirY,
                                            f32 dirZ, f32 maxDistance, f32 radius) const
        {
            return sphereCast(Float3{fromX, fromY, fromZ}, Float3{dirX, dirY, dirZ}, maxDistance,
                              radius, 0xFFFFFFFFu);
        }

        // The body nearest to `center` whose shape overlaps a sphere (radius) there, filtered to
        // `groupMask` (bit g includes collision group g; ~0 is all), as a RayCastHit (hit is false
        // if none). The script surface returns one handle rather than a list, so this gives the
        // nearest, which is what "aim at or act on the closest thing in range" needs; the group
        // mask does the category filtering (for example, only delivery-zone triggers).
        // `result.position` is the body origin.
        [[nodiscard]] RayCastHit nearestOverlap(Float3 center, f32 radius, u32 groupMask) const
        {
            RayCastHit result;
            result.scene = scene;
            IPhysicsWorld* world = World();
            if (world == nullptr)
            {
                return result;
            }
            QueryShape shape;
            shape.kind = ShapeKind::Sphere;
            shape.radius = radius;
            Array<foundation::physics::BodyId> bodies;
            world->ShapeOverlap(shape, center, Quaternion::Identity, bodies, groupMask);
            f32 bestSq = kFloatMax; // best body-origin distance (see the note above)
            for (const foundation::physics::BodyId& b : bodies)
            {
                Float3 pos;
                Quaternion rot;
                world->GetBodyTransform(b, pos, rot);
                const f32 dx = pos.x - center.x, dy = pos.y - center.y, dz = pos.z - center.z;
                const f32 d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < bestSq)
                {
                    bestSq = d2;
                    result.hit = true;
                    result.body = b;
                    result.packedEntity = world->UserData(b);
                    result.position = pos;
                    result.normal = Float3{0.0f, 0.0f, 0.0f};
                    result.surface = 0;
                }
            }
            if (result.hit)
            {
                result.distance = Sqrt(bestSq);
            }
            return result;
        }
        [[nodiscard]] RayCastHit nearestOverlap(Float3 center, f32 radius) const
        {
            return nearestOverlap(center, radius, 0xFFFFFFFFu);
        }
        [[nodiscard]] RayCastHit nearestOverlap(f32 x, f32 y, f32 z, f32 radius, i32 groupMask) const
        {
            return nearestOverlap(Float3{x, y, z}, radius, static_cast<u32>(groupMask));
        }

        // All entities overlapping a sphere (radius) at `center`, filtered to `groupMask` (bit g
        // includes collision group g; ~0 is all), as a native array the script walks with
        // `.length`/`[]` (AngelScript) or `#`/`ipairs` (Luau). This is the full set (nearestOverlap
        // is the convenience for just the closest). It returns resolved Entities, not packed u64
        // words: a Lua table element is an f64 and a packed handle exceeds 2^53. Bodies destroyed
        // since are skipped, so every element is a live entity.
        [[nodiscard]] Array<foundation::script::Entity> overlapSphere(Float3 center, f32 radius,
                                                                     u32 groupMask) const
        {
            Array<foundation::script::Entity> result;
            IPhysicsWorld* world = World();
            if (world == nullptr || scene == nullptr)
            {
                return result;
            }
            QueryShape shape;
            shape.kind = ShapeKind::Sphere;
            shape.radius = radius;
            Array<foundation::physics::BodyId> bodies;
            world->ShapeOverlap(shape, center, Quaternion::Identity, bodies, groupMask);
            for (const foundation::physics::BodyId& b : bodies)
            {
                const scene::EntityHandle handle = UnpackEntity(world->UserData(b));
                if (!scene->IsValid(handle))
                {
                    continue;
                }
                foundation::script::Entity e;
                e.scene = scene;
                e.entityIndex = handle.index;
                e.entityGeneration = handle.generation;
                result.PushBack(e);
            }
            return result;
        }
        [[nodiscard]] Array<foundation::script::Entity> overlapSphere(Float3 center, f32 radius) const
        {
            return overlapSphere(center, radius, 0xFFFFFFFFu);
        }
        [[nodiscard]] Array<foundation::script::Entity> overlapSphere(f32 x, f32 y, f32 z, f32 radius,
                                                                     i32 groupMask) const
        {
            return overlapSphere(Float3{x, y, z}, radius, static_cast<u32>(groupMask));
        }

        [[nodiscard]] f32 bodyCount() const
        {
            IPhysicsWorld* world = World();
            return world != nullptr ? static_cast<f32>(world->BodyCount()) : 0.0f;
        }

        // Apply an impulse to `entity`'s rigid body in this scene. It is a world operation, so it
        // lives on scene.physics keyed by the entity, not on the component data, which cannot reach
        // the world. If the body is not yet created (a prefab spawned and launched this frame), the
        // impulse is queued on the component and applied at the next assembly; a queue that
        // survives an assembly without gaining a body is dropped (the reconcile pass clears it),
        // and Stop clears it too, so it never outlives the run.
        void applyImpulse(foundation::script::Entity entity, f32 x, f32 y, f32 z)
        {
            applyImpulse(entity, Float3{x, y, z});
        }
        void applyImpulse(foundation::script::Entity entity, Float3 impulse)
        {
            IPhysicsWorld* world = World();
            if (world == nullptr || scene == nullptr)
            {
                return;
            }
            RigidBodyComponent* body = (scene->GetSystem<RigidBodyComponentManager>() != nullptr)
                                           ? scene->GetSystem<RigidBodyComponentManager>()->Edit(
                                                 entity.Handle())
                                           : nullptr;
            if (body == nullptr)
            {
                return;
            }
            if (body->body.IsValid())
            {
                world->AddImpulse(body->body, impulse);
            }
            else
            {
                // Body not created yet (a prefab spawned and launched this frame): queue the
                // impulse on the component; CreateBodyForEntity applies it when the Jolt body is
                // made at the next assembly.
                body->pendingImpulse += impulse;
            }
        }

        // Set `entity`'s body moving at `velocity` (m/s) now: a launch, a dash, a hard stop. A body
        // not built yet (spawned this frame) takes it when it is, as an impulse does.
        void setVelocity(foundation::script::Entity entity, f32 x, f32 y, f32 z)
        {
            setVelocity(entity, Float3{x, y, z});
        }
        void setVelocity(foundation::script::Entity entity, Float3 velocity)
        {
            RigidBodyComponent* body = Body(entity);
            IPhysicsWorld* world = World();
            if (body == nullptr || world == nullptr)
            {
                return;
            }
            if (body->body.IsValid())
            {
                world->SetLinearVelocity(body->body, velocity);
            }
            else
            {
                body->pendingVelocity = velocity;
                body->hasPendingVelocity = true;
            }
        }
        // The body's velocity in m/s; zero without a built dynamic or kinematic body.
        [[nodiscard]] Float3 velocity(foundation::script::Entity entity) const
        {
            const RigidBodyComponent* body = Body(entity);
            IPhysicsWorld* world = World();
            return (body != nullptr && world != nullptr && body->body.IsValid())
                       ? world->LinearVelocity(body->body)
                       : Float3{0, 0, 0};
        }

        // Hold a steady force (newtons) on `entity`'s dynamic body, every physics step until it is
        // set again (zero lets go): thrust, wind, a tractor beam. Holding it is what makes it right
        // at any frame rate; a per-frame push would land on whichever step came next, or none.
        void setForce(foundation::script::Entity entity, f32 x, f32 y, f32 z)
        {
            setForce(entity, Float3{x, y, z});
        }
        void setForce(foundation::script::Entity entity, Float3 force)
        {
            if (RigidBodyComponent* body = Body(entity))
            {
                body->heldForce = force;
            }
        }

        // ---- the entity's character (the same operations as CharacterComponent.of(entity); no-ops
        // for an entity without a character) ----
        void moveCharacter(foundation::script::Entity entity, f32 velocityX, f32 velocityZ) const
        {
            if (CharacterComponent* character = Character(entity))
            {
                character->move(velocityX, velocityZ);
            }
        }
        void jumpCharacter(foundation::script::Entity entity, f32 speed) const
        {
            if (CharacterComponent* character = Character(entity))
            {
                character->jump(speed);
            }
        }
        void launchCharacter(foundation::script::Entity entity, f32 speed) const
        {
            if (CharacterComponent* character = Character(entity))
            {
                character->launch(speed);
            }
        }
        void setCharacterPosition(foundation::script::Entity entity, Float3 position) const
        {
            if (CharacterComponent* character = Character(entity))
            {
                character->setPosition(position);
            }
        }
        [[nodiscard]] bool isCharacterGrounded(foundation::script::Entity entity) const
        {
            CharacterComponent* character = Character(entity);
            return character != nullptr && character->grounded();
        }
        [[nodiscard]] CharacterComponent* Character(foundation::script::Entity entity) const
        {
            if (scene == nullptr || entity.scene != scene)
            {
                return nullptr;
            }
            auto* characters = scene->GetSystem<CharacterComponentManager>();
            return characters != nullptr ? characters->Edit(entity.Handle()) : nullptr;
        }
        [[nodiscard]] RigidBodyComponent* Body(foundation::script::Entity entity) const
        {
            if (scene == nullptr || entity.scene != scene)
            {
                return nullptr;
            }
            auto* bodies = scene->GetSystem<RigidBodyComponentManager>();
            return bodies != nullptr ? bodies->Edit(entity.Handle()) : nullptr;
        }

        // The scene's own, read by scripts as a property of the scene (ExtendScene).
        [[nodiscard]] static ScenePhysicsFacade ForScene(const foundation::script::Scene& sceneHandle)
        {
            return ScenePhysicsFacade{sceneHandle.scene};
        }
    };

    /// Registers the physics script surface (scene.physics and the reflected components) into the
    /// global registry and the behavior prelude. Despite the name, there is no static facade.
    void RegisterPhysicsScriptFacade();
}

export namespace engine::physics
{
    /// This domain's declaration: what it brings to a scene, to reflection and to the script
    /// surface, and which resource modules come with it. Defined in the implementation unit (one
    /// instance per process); Engine.Composition lists it once.
    [[nodiscard]] const engine::DomainModule& PhysicsDomain() noexcept;
}
