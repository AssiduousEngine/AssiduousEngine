// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics.Jolt - the `foundation.physics.jolt` module.
//
// The Jolt backend: PhysicsWorld (Jolt's IPhysicsWorld), Jolt's cook of hulls and meshes, and the
// backend that offers them. JPH types never appear here: this interface unit is Jolt-free (all
// Jolt code lives in JoltWorldImpl.cpp, a module implementation unit), both to keep the API clean
// and because GCC's C++20 module serializer chokes on Jolt's headers in an interface unit's global
// fragment.

module;
#include "Core/Prelude.h"

export module foundation.physics.jolt;

import foundation.core;
export import foundation.physics;

using namespace foundation::core;

export namespace foundation::physics
{
    /// The Jolt backend's id, as its worlds and the caches its cook makes name it.
    inline constexpr const char8_t* kJoltBackendId = u8"jolt";

    // ---- offline shape cooking (builder and editor side; feeds ShapeKind::Cooked) ----
    // The geometry is the cooked shape's truth; the cache is Jolt's binary shape state, versioned
    // by Jolt, so a Jolt upgrade recooks through the asset pipeline's builder-version bump.

    /// Convex hull from a point cloud: its corners and faces, and Jolt's shape as the cache.
    /// `hullTolerance` trades vertex count for fidelity (points may sit this far outside the hull;
    /// larger = simpler hull). False on degenerate input (< 4 non-coplanar points).
    [[nodiscard]] bool CookConvexHull(Span<const Float3> points, CookedShape& out,
                                      f32 hullTolerance = 1.0e-3f);

    /// Static triangle mesh. `triangleMaterialSlots` (optional: empty = all 0) carries one
    /// material-slot index per triangle, surfaced on ray hits as RayHit::surface. Triangles with
    /// no area are left out. `indices` size must be a multiple of 3. False on empty or malformed
    /// input, or when no triangle has area.
    [[nodiscard]] bool CookTriangleMesh(Span<const Float3> positions, Span<const u32> indices,
                                        Span<const u32> triangleMaterialSlots, CookedShape& out);

    /// The Jolt world: the `jolt` backend's IPhysicsWorld (see IPhysicsWorld for each call).
    class PhysicsWorld final : public IPhysicsWorld
    {
    public:
        // The allocator (required; the owner chooses it) backs the Jolt system,
        // temp allocator, and job system boxes.
        explicit PhysicsWorld(core::IAllocator& allocator,
                              const PhysicsWorldSettings& settings = {});
        ~PhysicsWorld();
        PhysicsWorld(const PhysicsWorld&) = delete;
        PhysicsWorld& operator=(const PhysicsWorld&) = delete;

        [[nodiscard]] StringView BackendId() const override;

        void SetGravity(Float3 gravity) override;
        [[nodiscard]] Float3 Gravity() const override;
        [[nodiscard]] ShapeHandle CreateShape(const ShapeDesc& desc) override;
        void DestroyShape(ShapeHandle id) override;
        [[nodiscard]] usize ShapeCount() const override;
        [[nodiscard]] BodyId CreateBody(const BodyDesc& desc) override;
        void DestroyBody(BodyId id) override;
        [[nodiscard]] usize BodyCount() const override;
        void Step(f32 deltaTime, i32 collisionSteps = 1) override;
        void GetBodyTransform(BodyId id, Float3& outPosition, Quaternion& outRotation) const override;
        [[nodiscard]] bool IsBodyActive(BodyId id) const override;
        void SetBodyTransform(BodyId id, Float3 position, Quaternion rotation) override;
        void MoveKinematic(BodyId id, Float3 position, Quaternion rotation, f32 deltaTime) override;
        [[nodiscard]] MotionKind MotionOf(BodyId id) const override;
        void SetLinearVelocity(BodyId id, Float3 velocity) override;
        [[nodiscard]] f32 BodyMass(BodyId id) const override;
        [[nodiscard]] Float3 LinearVelocity(BodyId id) const override;
        void AddImpulse(BodyId id, Float3 impulse) override;
        void AddForce(BodyId id, Float3 force) override;
        [[nodiscard]] bool IsActive(BodyId id) const override;
        [[nodiscard]] u64 UserData(BodyId id) const override;
        [[nodiscard]] bool RayCast(Float3 from, Float3 direction, f32 maxDistance, RayHit& out,
                                   u32 groupMask = 0xFFFFFFFFu, bool skipTriggers = false,
                                   Optional<u64> ignoreUserData = {}) const override;
        void QueryPoint(Float3 point, Array<BodyId>& out, u32 groupMask = 0xFFFFFFFFu) const override;
        [[nodiscard]] bool ShapeCast(const QueryShape& shape, Float3 from, Quaternion rotation,
                                     Float3 direction, f32 maxDistance, RayHit& out,
                                     u32 groupMask = 0xFFFFFFFFu,
                                     Optional<u64> ignoreUserData = {}) const override;
        void ShapeOverlap(const QueryShape& shape, Float3 position, Quaternion rotation,
                          Array<BodyId>& out, u32 groupMask = 0xFFFFFFFFu) const override;
        [[nodiscard]] JointId CreateJoint(const JointDesc& desc) override;
        void DestroyJoint(JointId id) override;
        void SetJointMotor(JointId id, bool enabled, f32 targetVelocity) override;
        [[nodiscard]] bool JointHolds(JointId id, BodyId body) const override;
        [[nodiscard]] CharacterId CreateCharacter(const CharacterDesc& desc) override;
        void DestroyCharacter(CharacterId id) override;
        void SetCharacterVelocity(CharacterId id, Float3 velocity) override;
        [[nodiscard]] Float3 CharacterVelocity(CharacterId id) const override;
        void SetCharacterStrength(CharacterId id, f32 strength) override;
        void UpdateCharacter(CharacterId id, f32 deltaTime) override;
        [[nodiscard]] Float3 CharacterPosition(CharacterId id) const override;
        void SetCharacterPosition(CharacterId id, Float3 position) override;
        [[nodiscard]] CharacterGround GetCharacterGround(CharacterId id) const override;
        [[nodiscard]] Float3 CharacterGroundNormal(CharacterId id) const override;
        void DrainContacts(Array<ContactEvent>& out) override;

    private:
        // After a character's sweep: the triggers it now stands inside against those of the last
        // sweep, as TriggerEnter and TriggerExit events in the contact stream (the trigger on side A,
        // the character's user word on side B).
        void SenseTriggers(CharacterId id);

        struct Impl;
        UniquePtr<Impl> m_impl;
    };

    /// Registers the Jolt backend (idempotent): PhysicsWorld's worlds, every feature, Jolt's cook.
    /// The allocator (the host's) backs the backend object.
    void RegisterJoltPhysicsBackend(IAllocator& allocator);
    /// Takes it out again.
    void UnregisterJoltPhysicsBackend();
}
