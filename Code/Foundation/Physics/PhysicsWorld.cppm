// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics - :world partition.
//
// IPhysicsWorld: what a physics backend's world does; PhysicsWorld is the Jolt backend's. JPH
// types never appear here: this interface unit is Jolt-free (all Jolt code lives in
// PhysicsWorldImpl.cpp, a module implementation unit), both to keep the API clean and because
// GCC's C++20 module serializer chokes on Jolt's headers in an interface unit's global fragment. Bodies are BodyId handles; shapes, queries and events use engine types; the per-body
// u64 user data carries the scene-entity reverse map. One world per scene; stepping is driven
// from the engine's fixed-update lane.
//
// Layers: a fixed semantic table (Static, Dynamic, Kinematic, Trigger) with a hard-coded
// collision matrix. Triggers are Jolt sensors: overlap events, no response.

module;
#include "Core/Prelude.h"

export module foundation.physics:world;

import foundation.core;

using namespace foundation::core;

export namespace foundation::physics
{
    // ---- public vocabulary (engine types only) ----

    enum class PhysicsLayer : u8
    {
        Static = 0, // immovable level geometry
        Dynamic,    // simulated bodies
        Kinematic,  // scene-driven movers (platforms)
        Trigger,    // sensors: overlap events, no collision response
        Count,
    };

    enum class MotionKind : u8
    {
        Static,
        Kinematic,
        Dynamic
    };

    enum class ShapeKind : u8
    {
        Box,
        Sphere,
        Capsule,
        Cooked,
        Plane,
        Heightfield // appended: keeps existing wire values stable
    };

    /// ShapeDesc::kNoCollisionHeight, at namespace scope for another library to read (MSVC exports no class's
    /// static constexpr member from a shared library).
    inline constexpr f32 kShapeDescNoCollisionHeight = 3.402823466e38f;

    /// A cooked shape's geometry, in no backend's terms: the truth every backend builds its shape
    /// from. A convex hull is its corner points with its faces as triangles over them; a triangle
    /// mesh is its vertices, its triangles and a material slot per triangle.
    struct ShapeGeometry
    {
        bool convex = false;
        Array<Float3> points;
        Array<u32> indices;       // 3 per triangle, counter-clockwise seen from outside
        Array<u32> triangleSlots; // a mesh's material slot per triangle (empty = all 0); a hull has none
    };

    /// A ShapeGeometry as a body description carries it: spans over arrays the caller keeps.
    struct ShapeGeometryView
    {
        bool convex = false;
        Span<const Float3> points;
        Span<const u32> indices;
        Span<const u32> triangleSlots;
    };

    [[nodiscard]] inline ShapeGeometryView ViewOf(const ShapeGeometry& geometry) noexcept
    {
        return ShapeGeometryView{geometry.convex, Span<const Float3>(geometry.points.Data(), geometry.points.Size()),
                                 Span<const u32>(geometry.indices.Data(), geometry.indices.Size()),
                                 Span<const u32>(geometry.triangleSlots.Data(), geometry.triangleSlots.Size())};
    }

    /// What a cook makes: the geometry, and the backend's prepared form of it (Jolt's saved shape),
    /// which loads faster than building from the geometry. `cacheBackend` names the backend that
    /// made the cache.
    struct CookedShape
    {
        ShapeGeometry geometry;
        String cacheBackend;
        Array<byte> cache;
    };

    /// The Jolt backend's id, as its worlds and the caches its cook makes name it.
    inline constexpr const char8_t* kJoltBackendId = u8"jolt";

    /// A shape a world prepared once from a cooked shape's data (PhysicsWorld::CreateShape), for
    /// any number of bodies to use: stale once destroyed, as a joint's.
    struct ShapeTag;
    using ShapeHandle = core::Handle<ShapeTag>;

    // One shape (a body carries one or more; more than one makes a compound).
    struct ShapeDesc
    {
        ShapeKind kind = ShapeKind::Box;
        Float3 halfExtents{0.5f, 0.5f, 0.5f};   // Box
        f32 radius = 0.5f;                      // Sphere, Capsule
        f32 halfHeight = 0.5f;                  // Capsule (cylinder half-length)
        /// Placement within the body: honoured for a lone shape too (a lone shape with an
        /// offset or a rotation is built as a one-child compound).
        Float3 localPosition{0.0f, 0.0f, 0.0f};
        Quaternion localRotation = Quaternion::Identity;
        /// ShapeKind::Cooked: the geometry a cook made (convex hulls may be dynamic, triangle meshes
        /// must be static or kinematic), and the cache beside it when this backend made one (empty =
        /// build from the geometry; a cache that does not load is built from the geometry too).
        /// Both are only read during CreateBody; the caller keeps ownership (resource memory).
        ShapeGeometryView geometry;
        Span<const byte> cache;
        /// ShapeKind::Cooked: a shape the world prepared from this data before (CreateShape), used
        /// in place of building it again; `geometry` and `cache` are then not read by the world.
        /// Scale and placement are still this description's.
        ShapeHandle shape;
        /// Non-uniform shape scale (cooked level and prop geometry authored at unit scale);
        /// {1,1,1} = none. Triangle meshes accept any scale, convex hulls only near-uniform ones.
        Float3 scale{1.0f, 1.0f, 1.0f};
        /// ShapeKind::Plane: dot(planeNormal, p) + planeDistance = 0, the negative half
        /// space solid; infinite in principle but only collidable within +-planeHalfExtent
        /// of the shape origin (keep it as tight as the scene allows: it costs broad phase).
        /// Planes must be static or kinematic, never dynamic.
        Float3 planeNormal{0.0f, 1.0f, 0.0f};
        f32 planeDistance = 0.0f;
        f32 planeHalfExtent = 1000.0f;
        /// ShapeKind::Heightfield: a square grid of world-Y height floats (row-major,
        /// heightSampleCount^2), spanning heightWorldSize over XZ centred on the shape origin.
        /// Jolt builds a HeightFieldShape and self-pads the sample count to its block size with
        /// no-collision values (the footprint stays exactly heightWorldSize). Like `cooked`, the
        /// span is only read during CreateBody; the caller keeps ownership. Static or kinematic only.
        Span<const f32> heightSamples;
        u32 heightSampleCount = 0;
        Float2 heightWorldSize{0.0f, 0.0f};
        /// A height sample with no surface (Jolt's cNoCollisionValue, FLT_MAX): no triangle
        /// touching it is collidable, which is how terrain holes are cut.
        static constexpr f32 kNoCollisionHeight = kShapeDescNoCollisionHeight;
    };

    struct BodyDesc
    {
        MotionKind motion = MotionKind::Dynamic;
        PhysicsLayer layer = PhysicsLayer::Dynamic;
        Array<ShapeDesc> shapes; // >= 1; several = compound
        Float3 position{0.0f, 0.0f, 0.0f};
        Quaternion rotation = Quaternion::Identity;
        f32 density = 1000.0f; // kg/m^3 (Jolt convention)
        f32 friction = 0.5f;
        f32 restitution = 0.0f;
        f32 linearDamping = 0.05f;
        f32 angularDamping = 0.05f;
        bool isTrigger = false; // sensor (forces layer Trigger)
        /// Continuous collision (Jolt LinearCast): fast small dynamic bodies stop tunneling
        /// through thin geometry. Opt-in: it costs an extra cast per fast body per step.
        bool continuousCollision = false;
        /// Explicit mass in kg for dynamic bodies (for feel: a light-looking prop that shoves
        /// hard). <= 0 derives it from density; > 0 overrides the scalar mass while inertia
        /// stays density-derived.
        f32 massOverride = 0.0f;
        /// Designer collision group [0, 32): pairs collide only when the world matrix
        /// allows both directions' bits (PhysicsWorldSettings::groupCollides). The
        /// semantic layer rules (static-static never, trigger sensing) still apply.
        u8 group = 0;
        u64 userData = 0; // scene-entity reverse map (guid low bits)
    };

    inline constexpr u32 kCollisionGroupCount = 32;

    /// A body the world made. Opaque: only the backend that made it reads its bits (Jolt keeps its
    /// index and sequence number in the low 32, Box3D an index, a world and a generation).
    struct BodyId
    {
        u64 value = ~0ull;
        [[nodiscard]] bool IsValid() const noexcept { return value != ~0ull; }
        friend bool operator==(BodyId a, BodyId b) noexcept { return a.value == b.value; }
    };

    struct RayHit
    {
        BodyId body;
        u64 userData = 0;
        Float3 position{0, 0, 0};
        Float3 normal{0, 0, 0};
        f32 fraction = 1.0f;
        /// Material-slot index of the hit face for cooked triangle-mesh shapes (whatever
        /// the cooker stored per triangle: the source mesh's material slot); 0 otherwise.
        u32 surface = 0;
    };

    /// A primitive query volume for ShapeCast and ShapeOverlap (sphere, box or capsule; cooked,
    /// plane and heightfield are body shapes, not query shapes). Convex, so no mass or density.
    struct QueryShape
    {
        ShapeKind kind = ShapeKind::Sphere;
        f32 radius = 0.5f;                    // Sphere, Capsule
        Float3 halfExtents{0.5f, 0.5f, 0.5f}; // Box
        f32 halfHeight = 0.5f;                // Capsule (cylinder half-length)
    };

    enum class ContactKind : u8
    {
        Begin,
        End,
        TriggerEnter,
        TriggerExit
    };

    struct ContactEvent
    {
        ContactKind kind = ContactKind::Begin;
        BodyId bodyA;
        BodyId bodyB;
        u64 userA = 0;
        u64 userB = 0;
        /// Contact geometry (Begin and TriggerEnter only; zero for End and TriggerExit, which
        /// have no manifold). `point` and `normal` are world-space (normal points from body B
        /// toward body A). `speed` is the impact approach speed: the magnitude of the two
        /// bodies' relative velocity projected onto the contact normal, or how hard they hit.
        /// It is not a solver impulse: Jolt does not surface the true impulse cleanly in
        /// OnContactAdded, so approach speed is the physically meaningful value available
        /// (see OnContactAdded in WorldImpl.cpp).
        Float3 point{0, 0, 0};
        Float3 normal{0, 0, 0};
        f32 speed = 0.0f;
    };

    // ---- joints ----

    enum class JointKind : u8
    {
        Fixed,
        Point,
        Hinge,
        Slider,
        Distance
    };

    struct JointDesc
    {
        JointKind kind = JointKind::Fixed;
        BodyId bodyA;                    // required
        BodyId bodyB;                    // invalid = anchored to the world
        Float3 anchor{0.0f, 0.0f, 0.0f}; // world-space pivot (hinge, point or slider origin)
        Float3 axis{0.0f, 1.0f, 0.0f};   // world-space hinge rotation / slider travel axis
        /// Hinge: radians (min in [-pi,0], max in [0,pi]); Slider: meters around the rest
        /// point. min > max = unlimited.
        f32 limitMin = 1.0f;
        f32 limitMax = -1.0f;
        /// Distance joints: negative = keep the starting distance.
        f32 minDistance = -1.0f;
        f32 maxDistance = -1.0f;
        /// Velocity motor (hinge: rad/s and a torque limit; slider: m/s and a force limit).
        bool motorEnabled = false;
        f32 motorTargetVelocity = 0.0f;
        f32 motorLimit = 3.4e38f;
    };

    /// A joint the world made: stale once destroyed, so a kept copy never names the next joint in
    /// its slot.
    struct JointTag;
    using JointId = core::Handle<JointTag>;

    // ---- character controller: Jolt CharacterVirtual ----
    // Not a rigid body: a kinematic capsule swept by UpdateCharacter with slope and step
    // handling; pushes dynamic bodies up to maxStrength. The caller owns the velocity
    // policy (gravity and jump folded into SetCharacterVelocity each step; the component
    // layer implements the usual approach).

    struct CharacterDesc
    {
        f32 capsuleRadius = 0.35f;
        f32 capsuleHalfHeight = 0.55f; // cylinder half-length (total height = 2*(hh+r))
        f32 maxSlopeDegrees = 50.0f;
        f32 mass = 70.0f;         // kg (impulses given to pushed bodies)
        f32 maxStrength = 100.0f; // max push force (N)
        f32 stepUp = 0.4f;        // stair climb per step
        f32 stepDown = 0.5f;      // stick-to-floor scan below
        Float3 position{0.0f, 0.0f, 0.0f};
        u64 userData = 0;
    };

    /// A character the world made: stale once destroyed, as a joint's.
    struct CharacterTag;
    using CharacterId = core::Handle<CharacterTag>;

    enum class CharacterGround : u8
    {
        OnGround,
        OnSteepGround,
        NotSupported,
        InAir
    };

    struct PhysicsWorldSettings
    {
        Float3 gravity{0.0f, -9.81f, 0.0f};
        u32 maxBodies = 4096;
        u32 maxBodyPairs = 4096;
        u32 maxContactConstraints = 2048;
        /// Group matrix: bit j of entry i means "group i collides with group j" (kept
        /// symmetric by writers; the filter tests only i against j). Default: everything
        /// collides with everything.
        u32 groupCollides[kCollisionGroupCount] = {
            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
            0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
            0xFFFFFFFFu, 0xFFFFFFFFu};
    };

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

    /// The triangles of a geometry, 3 positions each, appended to `outTriangles`: what an outline
    /// or a thumbnail draws.
    void GeometryTriangles(const ShapeGeometry& geometry, Array<Float3>& outTriangles);

    /// The world-space triangles of bodies' collision shapes that touch `bounds`, appended to
    /// `outTriangles` (3 positions per triangle, counter-clockwise seen from outside). Each shape
    /// is placed as CreateBody places it (compounds, scale, cooked geometry, a plane as wide as its
    /// half extent, heightfields without their holes; spheres and capsules tessellated), with no
    /// backend in it, so a consumer such as the navigation bake sees what the bodies collide with
    /// whichever backend runs them. Triangles are not cut at `bounds`: one that
    /// touches it comes whole (Recast clips to its own bounds as it rasterizes). Needs no world.
    /// Returns the number of bodies whose shape did not build.
    usize AppendBodyTriangles(Span<const BodyDesc> bodies, const AABB& bounds,
                              Array<Float3>& outTriangles);

    /// A physics world: what a backend's world does, whatever library runs it. Bodies, shapes,
    /// joints and characters are handles the world made; only it reads their bits.
    class IPhysicsWorld
    {
    public:
        virtual ~IPhysicsWorld() = default;

        /// The id of the backend that made the world ("jolt"), as a cooked shape's cache names it.
        [[nodiscard]] virtual StringView BackendId() const = 0;

        virtual void SetGravity(Float3 gravity) = 0;
        [[nodiscard]] virtual Float3 Gravity() const = 0;

        // ---- shapes ----
        /// Prepares a Cooked `desc`'s data (its geometry, from the cache when it loads) once, for
        /// bodies to share through ShapeDesc::shape; its scale and placement are each body's own.
        /// The data is only read during the call. Invalid for another kind, or data that builds
        /// nothing.
        [[nodiscard]] virtual ShapeHandle CreateShape(const ShapeDesc& desc) = 0;
        /// Lets the shape go: a body made with it keeps it until the body is destroyed, and no new
        /// body may name it.
        virtual void DestroyShape(ShapeHandle id) = 0;
        [[nodiscard]] virtual usize ShapeCount() const = 0;

        // ---- bodies ----
        [[nodiscard]] virtual BodyId CreateBody(const BodyDesc& desc) = 0;
        virtual void DestroyBody(BodyId id) = 0;
        [[nodiscard]] virtual usize BodyCount() const = 0;

        // ---- stepping ----
        /// One fixed step. Contact events buffered during the step are available from
        /// DrainContacts() afterwards.
        virtual void Step(f32 deltaTime, i32 collisionSteps = 1) = 0;

        // ---- transforms and motion ----
        virtual void GetBodyTransform(BodyId id, Float3& outPosition, Quaternion& outRotation) const = 0;
        /// Whether the body is simulating: false once it has come to rest and fallen asleep (and for
        /// a static body or one that does not exist).
        [[nodiscard]] virtual bool IsBodyActive(BodyId id) const = 0;
        /// Teleport: snaps the body (velocities untouched). Dynamic bodies mid-sim should
        /// use this, never per-frame scene writes (transform ownership).
        virtual void SetBodyTransform(BodyId id, Float3 position, Quaternion rotation) = 0;
        /// Velocity-correct kinematic move over `deltaTime` (the fixed step). Refused for a body
        /// that is not kinematic (one asked kinematic over a static-only shape was made static).
        virtual void MoveKinematic(BodyId id, Float3 position, Quaternion rotation, f32 deltaTime) = 0;
        /// How the body moves as it was made, which can differ from what was asked: a moving body
        /// over a mesh, plane or heightfield shape is static (CreateBody). Static for an invalid id.
        [[nodiscard]] virtual MotionKind MotionOf(BodyId id) const = 0;
        virtual void SetLinearVelocity(BodyId id, Float3 velocity) = 0;
        /// The body's actual mass in kg (0 for static, kinematic or invalid bodies): the
        /// density-derived value, or the massOverride when one was set.
        [[nodiscard]] virtual f32 BodyMass(BodyId id) const = 0;
        [[nodiscard]] virtual Float3 LinearVelocity(BodyId id) const = 0;
        virtual void AddImpulse(BodyId id, Float3 impulse) = 0;
        virtual void AddForce(BodyId id, Float3 force) = 0;
        [[nodiscard]] virtual bool IsActive(BodyId id) const = 0;
        [[nodiscard]] virtual u64 UserData(BodyId id) const = 0;

        // ---- queries ----
        /// `groupMask`: bit g = consider bodies in group g (default: all groups). Triggers are hit
        /// unless `skipTriggers` (a probe for ground wants solid surfaces only). A ray that starts
        /// inside a body passes out of it without a hit (a character's own probe from within its
        /// capsule), and bodies whose user word is `ignoreUserData` are passed over.
        [[nodiscard]] virtual bool RayCast(Float3 from, Float3 direction, f32 maxDistance, RayHit& out,
                                           u32 groupMask = 0xFFFFFFFFu, bool skipTriggers = false,
                                           Optional<u64> ignoreUserData = {}) const = 0;
        /// Bodies whose shapes contain `point` (triggers included). `out` is filled (cleared
        /// first), like ShapeOverlap, so a reused array never mixes results across queries.
        virtual void QueryPoint(Float3 point, Array<BodyId>& out, u32 groupMask = 0xFFFFFFFFu) const = 0;
        /// Sweep `shape` (at `rotation`) from `from` along `direction` up to `maxDistance`; reports the
        /// closest hit (like RayCast, but with a volume). `out.fraction` is the sweep fraction.
        /// Like a ray, it passes out of the bodies it starts in, and over `ignoreUserData`'s.
        [[nodiscard]] virtual bool ShapeCast(const QueryShape& shape, Float3 from, Quaternion rotation,
                                             Float3 direction, f32 maxDistance, RayHit& out,
                                             u32 groupMask = 0xFFFFFFFFu,
                                             Optional<u64> ignoreUserData = {}) const = 0;
        /// Bodies overlapping `shape` placed at (`position`, `rotation`), triggers included. Each body
        /// appears once (sub-shape hits are de-duplicated). `out` is filled (cleared first), so a
        /// reused array never mixes results across queries.
        virtual void ShapeOverlap(const QueryShape& shape, Float3 position, Quaternion rotation,
                                  Array<BodyId>& out, u32 groupMask = 0xFFFFFFFFu) const = 0;

        // ---- joints ----
        [[nodiscard]] virtual JointId CreateJoint(const JointDesc& desc) = 0;
        virtual void DestroyJoint(JointId id) = 0;
        /// Velocity-motor control on hinge and slider joints (no-op on other kinds). The
        /// target is rad/s (hinge) or m/s (slider); `enabled` false turns the motor off.
        virtual void SetJointMotor(JointId id, bool enabled, f32 targetVelocity) = 0;
        /// Whether joint `id` holds `body`, as either of its two (a joint to the world holds only
        /// its own). False for an id with no joint. A caller about to destroy a body asks it of the
        /// joints that may hold one it did not name (a joint bound to whatever body is above it).
        [[nodiscard]] virtual bool JointHolds(JointId id, BodyId body) const = 0;

        // ---- character controllers ----
        [[nodiscard]] virtual CharacterId CreateCharacter(const CharacterDesc& desc) = 0;
        virtual void DestroyCharacter(CharacterId id) = 0;
        /// The full velocity for the coming update (the caller folds gravity and jump in).
        virtual void SetCharacterVelocity(CharacterId id, Float3 velocity) = 0;
        [[nodiscard]] virtual Float3 CharacterVelocity(CharacterId id) const = 0;
        /// Max push force (N) the character exerts on dynamic bodies. Set live from the component
        /// each step so authored, inspector and runtime changes take effect (creation seeds it too).
        virtual void SetCharacterStrength(CharacterId id, f32 strength) = 0;
        /// Sweeps the character (slide, stairs, stick-to-floor) against the world, then raises
        /// TriggerEnter / TriggerExit for the triggers it walked into or out of (a character is
        /// not a body in the solver, so no contact reports them otherwise). Call once per fixed
        /// step, after Step(); its trigger events are drained with the next step's contacts.
        virtual void UpdateCharacter(CharacterId id, f32 deltaTime) = 0;
        [[nodiscard]] virtual Float3 CharacterPosition(CharacterId id) const = 0;
        virtual void SetCharacterPosition(CharacterId id, Float3 position) = 0; // teleport
        [[nodiscard]] virtual CharacterGround GetCharacterGround(CharacterId id) const = 0;
        /// The normal of the ground the character stands on as of its last update (unit, world
        /// space): a board or a sled steers by it, gravity along a slope being gravity minus its
        /// part along the normal. Straight up when the character is in the air.
        [[nodiscard]] virtual Float3 CharacterGroundNormal(CharacterId id) const = 0;

        // ---- contact events ----
        /// Moves the events buffered since the last drain (worker-thread listeners append
        /// under a mutex; the fixed-step driver drains on the main thread).
        virtual void DrainContacts(Array<ContactEvent>& out) = 0;
    };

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
}
