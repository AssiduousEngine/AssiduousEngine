// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics - the `foundation.physics` module.
//
// The rigid-body physics core: the world a backend runs (IPhysicsWorld), the backends and what each
// supports, bodies, primitive and compound shapes, the fixed layer matrix, queries, and buffered
// contact events. Jolt is the backend here (PhysicsWorld); JPH types never cross the public
// surface. Scene integration (components, transform sync, interpolation, settings) lives in
// engine.physics.

export module foundation.physics;

export import :world;
export import :backend;
