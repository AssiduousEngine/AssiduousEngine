// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics.Jolt - the Jolt backend: what it supports, its worlds and its cook.

module;
#include "Core/Prelude.h"

module foundation.physics.jolt;

import foundation.core;
import foundation.physics;

using namespace foundation::core;

namespace foundation::physics
{
    namespace
    {
        class JoltPhysicsBackend final : public IPhysicsBackend
        {
        public:
            [[nodiscard]] StringView Id() const override { return kJoltBackendId; }

            [[nodiscard]] PhysicsFeatures Features() const override
            {
                PhysicsFeatures features;
                features.characterController = true;
                features.jointKinds = PhysicsFeatures::AllJoints();
                features.continuousCollision = true;
                features.heightfields = true;
                features.planes = true;
                return features;
            }

            [[nodiscard]] UniquePtr<IPhysicsWorld> CreateWorld(const PhysicsWorldSettings& settings,
                                                                IAllocator& allocator) override
            {
                return MakeUnique<PhysicsWorld>(allocator, allocator, settings);
            }

            [[nodiscard]] bool CookConvexHull(Span<const Float3> points, f32 tolerance, CookedShape& out) override
            {
                return foundation::physics::CookConvexHull(points, out, tolerance);
            }

            [[nodiscard]] bool CookTriangleMesh(Span<const Float3> positions, Span<const u32> indices, Span<const u32> slots,
                                                CookedShape& out) override
            {
                return foundation::physics::CookTriangleMesh(positions, indices, slots, out);
            }
        };
    }

    void RegisterJoltPhysicsBackend(IAllocator& allocator)
    {
        if (PhysicsBackends::Get().Find(kJoltBackendId) == nullptr)
            PhysicsBackends::Get().Register(MakeUnique<JoltPhysicsBackend>(allocator));
    }

    void UnregisterJoltPhysicsBackend()
    {
        (void)PhysicsBackends::Get().Unregister(kJoltBackendId);
    }
}
