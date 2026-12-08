// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Physics.Pipeline's entry. Load registers the collision shape's and physical material's asset and
// cooked types and physics' part of a model import (its collision shapes, their kind of part and the
// colliders they put on the prefab), and, where the host offers its pipeline registries, adds the two
// builders and File > New's creators, each recorded and taken out again when the plugin unloads.
// Unload takes back the model import's part, which the recording does not hold.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import foundation.physics.resource;
import pipeline.core;
import pipeline.importer; // PipelinePluginServices
import physics.pipeline;

namespace
{
    void Load(foundation::runtime::PluginContext& context)
    {
        pipeline::RegisterPhysicsAssets();
        foundation::physics::RegisterPhysicsResource();
        pipeline::RegisterPhysicsModelContributors(context.Allocator());
        pipeline::PipelinePluginServices* services = context.Find<pipeline::PipelinePluginServices>();
        if (services == nullptr)
        {
            return;
        }
        (void)services->AddBuilder(foundation::core::MakeUnique<pipeline::CollisionShapeAssetBuilder>(context.Allocator()));
        (void)services->AddBuilder(foundation::core::MakeUnique<pipeline::PhysicalMaterialAssetBuilder>(context.Allocator()));
        pipeline::AddPhysicsCreators(*services);
    }

    void Unload(foundation::runtime::PluginContext&)
    {
        pipeline::UnregisterPhysicsModelContributors();
    }
}

PLUGIN_PART(&Load, &Unload)
