// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// PhysicsJolt.Engine's entry. Load registers the Jolt backend in every host, a cook as much as a
// player (the collision cook asks the project's backend), and makes it the active one; Unload takes
// it out again, as its code goes with the plugin.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import foundation.physics;
import foundation.physics.jolt;

namespace
{
    void Load(foundation::runtime::PluginContext& context)
    {
        foundation::physics::RegisterJoltPhysicsBackend(context.Allocator());
        (void)foundation::physics::PhysicsBackends::Get().SetActive(foundation::physics::kJoltBackendId);
    }

    void Unload(foundation::runtime::PluginContext&)
    {
        foundation::physics::UnregisterJoltPhysicsBackend();
    }
}

PLUGIN_PART(&Load, &Unload)
