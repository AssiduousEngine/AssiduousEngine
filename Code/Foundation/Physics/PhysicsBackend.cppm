// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics - :backend partition.
//
// A physics backend is a library that runs worlds (Jolt, Box3D): it says what it supports and
// makes IPhysicsWorlds. The engine asks a backend's features, never its id, before it relies on
// something only some backends have. Backends register with PhysicsBackends; a scene's world comes
// from the active one.

module;
#include "Core/Prelude.h"

export module foundation.physics:backend;

import foundation.core;
import :world;

using namespace foundation::core;

export namespace foundation::physics
{
    /// What a backend's worlds support. Anything not listed is what every backend has: bodies of
    /// the three motion kinds, boxes, spheres, capsules, cooked hulls and meshes, compounds,
    /// triggers, the queries and contact events.
    struct PhysicsFeatures
    {
        bool characterController = false; // CreateCharacter and the calls on a character
        u32 jointKinds = 0;               // bit JointKind = that kind of joint
        bool continuousCollision = false; // BodyDesc::continuousCollision
        bool heightfields = false;        // ShapeKind::Heightfield
        bool planes = false;              // ShapeKind::Plane
        u32 maxHullPoints = 0;            // a convex hull's most corners; 0 = no limit
        u32 maxMaterialSlots = 0;         // a mesh's most material slots; 0 = no limit

        [[nodiscard]] bool HasJoint(JointKind kind) const noexcept
        {
            return ((jointKinds >> static_cast<u32>(kind)) & 1u) != 0u;
        }
        [[nodiscard]] static constexpr u32 AllJoints() noexcept
        {
            return (1u << (static_cast<u32>(JointKind::Distance) + 1u)) - 1u;
        }
    };

    class IPhysicsBackend
    {
    public:
        virtual ~IPhysicsBackend() = default;

        /// Its id ("jolt", "box3d"): what its worlds' BackendId and its cooked caches name.
        [[nodiscard]] virtual StringView Id() const = 0;
        [[nodiscard]] virtual PhysicsFeatures Features() const = 0;
        /// A new world; the allocator (the owner's) backs it.
        [[nodiscard]] virtual UniquePtr<IPhysicsWorld> CreateWorld(const PhysicsWorldSettings& settings,
                                                                    IAllocator& allocator) = 0;

        // ---- cooking (the collision cook asks the project's backend; its id is in the cook key) ----
        /// A convex hull of `points`, within this backend's limits: the hull's corners and faces as
        /// the geometry, and the backend's own prepared form as the cache. `tolerance` trades
        /// corners for fidelity (points may sit this far outside; larger = simpler). False on
        /// degenerate input (fewer than 4 points not in one plane).
        [[nodiscard]] virtual bool CookConvexHull(Span<const Float3> points, f32 tolerance, CookedShape& out) = 0;
        /// A static triangle mesh: its triangles with area (a material slot each, `slots` empty = all
        /// 0) as the geometry, and the backend's prepared form as the cache. False on empty or
        /// malformed input, or when no triangle has area.
        [[nodiscard]] virtual bool CookTriangleMesh(Span<const Float3> positions, Span<const u32> indices,
                                                    Span<const u32> slots, CookedShape& out) = 0;
    };

    /// The backends registered. Defined in PhysicsBackendImpl.cpp, not inline: a backend's library
    /// registers and the engine's reads, one registry in a shared-library build.
    class PhysicsBackends
    {
    public:
        [[nodiscard]] static PhysicsBackends& Get();

        /// Adds `backend`, replacing one with its id. The first registered is active until another
        /// is chosen.
        void Register(UniquePtr<IPhysicsBackend> backend);
        /// Removes the backend `id`; false when there is none. When it was active, the first left
        /// becomes active.
        bool Unregister(StringView id);
        /// The backend `id`, or null.
        [[nodiscard]] IPhysicsBackend* Find(StringView id) const;
        /// Makes `id` the backend new worlds come from; false (nothing changes) when it is not
        /// registered.
        bool SetActive(StringView id);
        /// The backend new worlds come from, or null when none is registered.
        [[nodiscard]] IPhysicsBackend* Active() const;

    private:
        Array<UniquePtr<IPhysicsBackend>> m_backends;
        String m_active;
    };

    /// Registers the Jolt backend (idempotent): PhysicsWorld's worlds, every feature. The allocator
    /// (the host's) backs the backend object.
    void RegisterJoltPhysicsBackend(IAllocator& allocator);
    /// Takes it out again.
    void UnregisterJoltPhysicsBackend();
}
