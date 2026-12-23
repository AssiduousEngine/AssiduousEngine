// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::Composition - scene export support: the scene stream
// transcode and the scene reference scan every exporting host shares, each over the full
// manager set so no component type is silently skipped.

module;
#include "Core/Prelude.h"

module engine.composition;

import foundation.core;
import foundation.content;
import foundation.scene;
import foundation.scene.resource;
import foundation.resource;
import foundation.script.resource; // BehaviorUse
import engine.behavior;            // the behaviors a scene names, by key

using namespace foundation::core;
namespace scene = foundation::scene;
namespace content = foundation::content;

namespace engine
{
    bool IsSceneLike(const content::Instance& instance)
    {
        const StringView name = instance.TypeName();
        return name == StringView(u8"SceneDocument") || name == StringView(u8"PrefabDocument");
    }

    void CollectSceneStreams(IAllocator& allocator, content::Group& group,
                             HashMap<Guid, Array<byte>>& outStreams)
    {
        for (content::Instance* instance : group.Instances())
        {
            if (!IsSceneLike(*instance))
            {
                continue;
            }
            UniquePtr<IStream> stream = instance->ReadData(kSceneStream);
            if (stream.Get() == nullptr)
            {
                continue;
            }
            scene::Scene scratch(allocator, u8"__export_transcode");
            AddAllSceneManagers(scratch);
            const bool isScene = instance->TypeName() == StringView(u8"SceneDocument");
            Result<Array<byte>> bytes =
                scene::TranscodeSceneStreamToBinary(*stream, scratch, /*includeSettings=*/isScene);
            if (bytes.HasValue())
            {
                outStreams.InsertOrAssign(instance->Id(), Move(bytes.Value()));
            }
        }
        for (content::Group* child : group.Groups())
        {
            CollectSceneStreams(allocator, *child, outStreams);
        }
    }

    bool ScanSceneReferences(IAllocator& allocator, content::Instance& instance,
                             content::IContentDatabase& db, Array<Guid>& outResources,
                             Array<Guid>& outPrefabs, Array<foundation::script::BehaviorUse>* outBehaviors)
    {
        scene::Scene scratch(allocator, u8"__export_scan");
        AddAllSceneManagers(scratch);
        if (!scene::LoadScene(instance, scratch).IsOk())
        {
            return false;
        }
        // The placed ids first: the spawn below takes the parked records.
        scratch.ForEachPendingPrefabInstance([&outPrefabs](scene::Scene::PendingPrefabInstance& pending)
                                             { outPrefabs.PushBack(pending.prefabId); });
        if (scratch.PendingPrefabInstanceCount() > 0)
        {
            // Spawned as a load spawns them, with the scene's overrides, so what one placement's
            // override names (a mesh swapped, a script property set) is bound and reported below.
            // A nested prefab resolves through the same reader, one level at a time.
            const scene::PrefabPayloadResolver resolver = [&db](const Guid& prefabId) -> UniquePtr<IStream>
            {
                content::Instance* prefab = db.GetInstance(prefabId);
                return prefab != nullptr ? prefab->ReadData(kSceneStream) : UniquePtr<IStream>{};
            };
            scene::ResolveScenePrefabs(scratch, resolver);
        }
        // The behaviors it names, by key: the entities' (a placed prefab's included), then the
        // scene's own.
        Array<foundation::script::BehaviorUse> behaviors;
        if (auto* components = scratch.GetSystem<behavior::BehaviorComponentManager>())
            components->ForEach([&behaviors, &scratch](const behavior::BehaviorComponent& component, scene::EntityHandle entity)
                                {
                                    for (const behavior::AttachedBehavior& attached : component.behaviors)
                                        if (!attached.classKey.IsEmpty())
                                            behaviors.PushBack(foundation::script::BehaviorUse{attached.classKey, String(scratch.GetEntityName(entity))});
                                });
        if (auto* sceneBehavior = scratch.GetSystem<behavior::SceneBehaviorSystem>(); sceneBehavior != nullptr && !sceneBehavior->Settings().classKey.IsEmpty())
            behaviors.PushBack(foundation::script::BehaviorUse{sceneBehavior->Settings().classKey, String{}});

        foundation::resource::ResourceManager collector(allocator, db);
        // Unresolved is the answer here: each bind would otherwise log a missing factory.
        collector.SetReportsMissingFactories(false);
        scene::ResolveSceneResources(scratch, collector);
        collector.CollectUnresolved(outResources);
        // And what its systems name without binding (a script property's asset).
        Array<Guid> unbound;
        scratch.ForEachSystem([&unbound](scene::SceneSystem& system) { system.CollectUnboundReferences(unbound); });
        for (const Guid& id : unbound)
        {
            bool listed = false;
            for (const Guid& known : outResources)
            {
                listed = listed || known == id;
            }
            if (!listed)
            {
                outResources.PushBack(id);
            }
        }
        // A behavior's class is code, named by its key, not an asset.
        for (const foundation::script::BehaviorUse& use : behaviors)
        {
            const Guid id = use.key.Id();
            for (usize i = outResources.Size(); i-- > 0;)
                if (outResources[i] == id)
                    outResources.RemoveAt(i);
        }
        if (outBehaviors != nullptr)
            for (foundation::script::BehaviorUse& use : behaviors)
                outBehaviors->PushBack(Move(use));
        return true;
    }
}
