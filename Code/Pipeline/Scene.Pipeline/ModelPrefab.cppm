// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Scene - :model_prefab partition.
//
// Model-to-prefab generation: a model import's manifest (node hierarchy and cooked
// leaf guids) becomes a spawnable PrefabDocument named "Prefab" inside the model's group. The
// wiring matches the runtime model spawn: one entity per node, MeshComponents with
// mesh/material refs by guid (per-submesh refs for multi-material models), and, when the model
// brought a skeleton, one SkeletalAnimationComponent on the root whose meshEntities (EntityRefs,
// prefab-remapped per spawn) feed every skinned mesh node: its resting clip when the model has
// clips, else none, the rig's rest pose (a skinned mesh fed nothing draws its raw vertices). An
// unskinned mesh under a bone (a weapon in a hand) gets a bone attachment on the nearest bone node
// above it (foundation::model::RigidMeshBone), so it moves with the animation.
//
// Re-import regenerates: the "Prefab" instance is found by name and reused (same guid), so
// placed instances rebuild through the standard prefab machinery, and each entity keeps the guid
// it had wherever the node still sits in the same place (KeptEntityIds): a scene's instance of the
// prefab refers to its members by those guids, and a fresh set would leave every placed instance
// referring to nothing (a character's animator driving no meshes). This lives in the scene
// domain's pipeline library, not the importer, because it needs scene and component machinery
// that the importer library (linked by the headless cooker) does not link. Every host runs
// it once an import has landed (GenerateForImport): the editor through its import listener,
// which adds its own effects, the stdio MCP host through pipeline::AfterImport.
//
// GenerateModelScene saves the same BuildModelScene hierarchy as a standalone SceneDocument
// named "Scene" (a bare scene: model nodes only, no default camera or light) when the import's
// "Generate scene" toggle is on. The prefab and scene toggles are independent.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module scene.pipeline:model_prefab;

import foundation.core;
import foundation.content;
import foundation.resource;
import foundation.materials;
import foundation.scene;
import foundation.scene.resource;
import engine.render;
import engine.animation;
import modelimporter;
import animation.pipeline;
import pipeline.importer;
import :model_contributors;

using namespace foundation::core;

export namespace pipeline
{
    namespace scene = foundation::scene;
    namespace render = foundation::render;

    struct ModelPrefabResult
    {
        foundation::content::Instance* instance = nullptr;
        bool regenerated = false; // an existing prefab was refreshed (re-import)
    };

    /// The clip a model's animator starts on: its idle when it has one (a clip named Idle, any
    /// case, else one whose name contains it), else its first. The clips are the manifest's
    /// siblings; their names are the importer's, from the source's animation names. A kit
    /// exported in name order starts on 'Death' or 'Bite_Front' otherwise.
    [[nodiscard]] inline usize RestingClip(foundation::content::Instance& manifestInstance,
                                           const foundation::model::ModelManifestSource& manifest)
    {
        usize containing = manifest.animationGuids.Size();
        for (usize i = 0; i < manifest.animationGuids.Size(); ++i)
        {
            for (foundation::content::Instance* sibling : manifestInstance.OwningGroup().Instances())
            {
                if (sibling->Id() != manifest.animationGuids[i])
                {
                    continue;
                }
                const StringView name = sibling->Name();
                if (name.Size() == 4 && name.ContainsIgnoreCase(u8"idle"))
                {
                    return i;
                }
                if (containing == manifest.animationGuids.Size() && name.ContainsIgnoreCase(u8"idle"))
                {
                    containing = i;
                }
            }
        }
        return containing < manifest.animationGuids.Size() ? containing : 0;
    }

    /// The skeleton's bone names, read from the skeleton asset beside the manifest (empty when the
    /// model has none or it does not read back).
    [[nodiscard]] inline Array<String> SkeletonBoneNames(foundation::content::Instance& manifestInstance,
                                                         const foundation::model::ModelManifestSource& manifest)
    {
        Array<String> names;
        if (manifest.skeletonGuid.IsNil())
        {
            return names;
        }
        for (foundation::content::Instance* sibling : manifestInstance.OwningGroup().Instances())
        {
            if (sibling->Id() != manifest.skeletonGuid)
            {
                continue;
            }
            RefPtr<ISerializable> object = sibling->ReadObject();
            if (const auto* skeleton = Cast<pipeline::SkeletonAsset>(object.Get()))
            {
                for (const String& name : skeleton->source.boneNames)
                {
                    names.PushBack(name);
                }
            }
            break;
        }
        return names;
    }

    /// The skinned mesh entity under the skeleton's parent node at identity, or left where the file
    /// put it (foundation::model::SkinnedMeshParent says which).
    inline void PlaceInSkeletonSpace(scene::Scene& scene,
                                     const foundation::model::ModelManifestSource& manifest,
                                     const Array<scene::EntityHandle>& entities,
                                     scene::EntityHandle root, usize meshNode)
    {
        const i32 parent = foundation::model::SkinnedMeshParent(manifest.nodes.AsSpan(), manifest.skeletonParentNode, meshNode);
        if (parent == foundation::model::kSkinnedMeshKeepsPlace)
        {
            return;
        }
        scene.SetParent(entities[meshNode], parent >= 0 ? entities[static_cast<usize>(parent)] : root);
        scene.SetLocalTransform(entities[meshNode], Transform{});
    }

    /// The guids a regenerated model hierarchy gives its entities: the root's and one per manifest
    /// node, nil for a fresh one.
    struct ModelEntityIds
    {
        Guid root;
        Array<Guid> nodes;
    };

    /// Build the model's node hierarchy into `scene` (one entity per node with mesh/material/
    /// skeletal-anim components, and what its contributors add: physics' colliders and the root's
    /// static body when the model carries collision), returning its root. Shared by the prefab and
    /// scene generators. `ids` gives the entities their guids (KeptEntityIds); `outNodes` receives
    /// the entity made for each manifest node.
    [[nodiscard]] inline bool BuildModelScene(foundation::content::Instance& manifestInstance,
                                              scene::Scene& scene, scene::EntityHandle& outRoot,
                                              const ModelEntityIds* ids = nullptr,
                                              Array<scene::EntityHandle>* outNodes = nullptr)
    {
        RefPtr<ISerializable> object = manifestInstance.ReadObject();
        auto* asset = Cast<pipeline::ModelManifestAsset>(object.Get());
        if (asset == nullptr)
        {
            LOG_ERROR(u8"Import", u8"model prefab/scene: manifest '{}' failed to read back",
                      manifestInstance.Name());
            return false;
        }
        const foundation::model::ModelManifestSource& manifest = asset->manifest;

        auto* meshes = scene.AddSystem<engine::render::MeshComponentManager>();
        auto* anims = scene.AddSystem<engine::animation::SkeletalAnimationComponentManager>();

        auto create = [&](const Guid& id, StringView name)
        {
            return id.IsNil() ? scene.CreateEntity(name) : scene.CreateEntity(id, name);
        };
        scene::EntityHandle root =
            create(ids != nullptr ? ids->root : Guid{}, manifestInstance.Name());
        Array<scene::EntityHandle> entities;
        entities.Reserve(manifest.nodes.Size());
        for (usize i = 0; i < manifest.nodes.Size(); ++i)
        {
            const foundation::model::ModelNode& node = manifest.nodes[i];
            const bool kept = ids != nullptr && i < ids->nodes.Size();
            scene::EntityHandle e = create(kept ? ids->nodes[i] : Guid{}, node.name.AsView());
            scene.SetLocalTransform(e, node.localTransform);
            entities.PushBack(e);
        }
        const bool rigged = !manifest.skeletonGuid.IsNil();
        Array<scene::EntityHandle> skinnedEntities;
        Array<Guid> materialIds;
        for (usize i = 0; i < manifest.nodes.Size(); ++i)
        {
            const foundation::model::ModelNode& node = manifest.nodes[i];
            if (node.parentIndex >= 0 && static_cast<usize>(node.parentIndex) < entities.Size())
            {
                scene.SetParent(entities[i], entities[static_cast<usize>(node.parentIndex)]);
            }
            else
            {
                scene.SetParent(entities[i], root); // top-level node -> the prefab root
            }
            if (node.meshIndex < 0 ||
                static_cast<usize>(node.meshIndex) >= manifest.meshGuids.Size())
            {
                continue;
            }
            const usize meshIndex = static_cast<usize>(node.meshIndex);
            if (manifest.meshGuids[meshIndex].IsNil())
            {
                // A held slot: the mesh folded into a LOD chain or was deselected at import, and
                // an empty MeshComponent would only be noise.
                continue;
            }
            engine::render::MeshComponent& mc = meshes->Add(entities[i]);
            mc.mesh.SetId(manifest.meshGuids[meshIndex]);

            // The mesh's own material list (ModelManifestSource::MeshMaterialGuids); an
            // unresolvable slot stays an empty ref.
            manifest.MeshMaterialGuids(meshIndex, materialIds);
            for (const Guid& g : materialIds)
            {
                foundation::resource::Ref<foundation::materials::Material> r;
                if (!g.IsNil())
                {
                    r.SetId(g);
                }
                mc.materials.PushBack(r);
            }

            const bool skinned =
                (meshIndex < manifest.meshSkinned.Size()) && manifest.meshSkinned[meshIndex] != 0;
            if (skinned && rigged)
            {
                skinnedEntities.PushBack(entities[i]);
                PlaceInSkeletonSpace(scene, manifest, entities, root, i);
            }
        }

        // An unskinned mesh under a bone follows it: one attachment on the nearest bone node above.
        if (rigged)
        {
            const Array<String> bones = SkeletonBoneNames(manifestInstance, manifest);
            auto* attachments = scene.AddSystem<engine::animation::BoneAttachmentComponentManager>();
            for (usize i = 0; i < manifest.nodes.Size(); ++i)
            {
                const i32 meshIndex = manifest.nodes[i].meshIndex;
                if (meshIndex < 0 || static_cast<usize>(meshIndex) >= manifest.meshGuids.Size() ||
                    manifest.meshGuids[static_cast<usize>(meshIndex)].IsNil() ||
                    (static_cast<usize>(meshIndex) < manifest.meshSkinned.Size() && manifest.meshSkinned[static_cast<usize>(meshIndex)] != 0))
                {
                    continue;
                }
                const i32 bone = foundation::model::RigidMeshBone(manifest.nodes.AsSpan(), i,
                                                                  [&](StringView name)
                                                                  {
                                                                      for (const String& b : bones)
                                                                      {
                                                                          if (b.AsView() == name)
                                                                          {
                                                                              return true;
                                                                          }
                                                                      }
                                                                      return false;
                                                                  });
                if (bone >= 0 && attachments->Get(entities[static_cast<usize>(bone)]) == nullptr)
                {
                    attachments->Add(entities[static_cast<usize>(bone)]).bone = manifest.nodes[static_cast<usize>(bone)].name;
                }
            }
        }

        // One animator on the root drives every skinned mesh node via EntityRef (prefab
        // instancing remaps the guids per spawn): one player and one pose evaluation per frame,
        // where per-part animators would sample the same clip once per part.
        if (!skinnedEntities.IsEmpty())
        {
            engine::animation::SkeletalAnimationComponent& ac = anims->Add(root);
            ac.skeleton.SetId(manifest.skeletonGuid);
            if (!manifest.animationGuids.IsEmpty())
            {
                ac.clip.SetId(manifest.animationGuids[RestingClip(manifestInstance, manifest)]);
            }
            for (scene::EntityHandle e : skinnedEntities)
            {
                ac.meshEntities.PushBack(scene.GetEntityId(e));
            }
        }

        ModelSceneBuild build;
        build.scene = &scene;
        build.manifest = &manifest;
        build.nodes = entities.AsSpan();
        build.root = root;
        BuildModelContributions(build);

        outRoot = root;
        if (outNodes != nullptr)
        {
            *outNodes = Move(entities);
        }
        return true;
    }

    /// Every entity of the hierarchy under `root` (itself included) keyed by where it sits: its
    /// parent's key, a slash and its name, a later sibling of the same name with "#n" after (the
    /// nth, in sibling order). The root's key is empty.
    inline void HierarchyKeys(scene::Scene& scene, scene::EntityHandle entity, const String& key,
                              HashMap<String, scene::EntityHandle>& out)
    {
        out.InsertOrAssign(key, entity);
        HashMap<String, u32> seen;
        for (scene::EntityHandle child = scene.GetFirstChild(entity); child.IsAssigned();
             child = scene.GetNextSibling(child))
        {
            String childKey = key;
            childKey += u8'/';
            childKey += scene.GetEntityName(child);
            u32* count = seen.Find(childKey);
            if (count == nullptr)
            {
                seen.InsertOrAssign(childKey, 1u);
            }
            else
            {
                const u32 n = (*count)++;
                childKey = Format(u8"{}#{}", childKey, n);
            }
            HierarchyKeys(scene, child, childKey, out);
        }
    }

    /// The guids a regenerated hierarchy keeps from the one it replaces: `previous` holds the old
    /// hierarchy's guid at each key (HierarchyKeys), and the model is built once to find each new
    /// node's key. A node whose place is new, or that a rename moved, gets a fresh guid. Empty
    /// `previous` leaves every guid fresh.
    [[nodiscard]] inline bool KeptEntityIds(IAllocator& allocator,
                                            foundation::content::Instance& manifestInstance,
                                            const HashMap<String, Guid>& previous,
                                            ModelEntityIds& out)
    {
        out = ModelEntityIds{};
        if (previous.IsEmpty())
        {
            return true;
        }
        scene::Scene probe(allocator, manifestInstance.Name());
        scene::EntityHandle root;
        Array<scene::EntityHandle> nodes;
        if (!BuildModelScene(manifestInstance, probe, root, nullptr, &nodes))
        {
            return false;
        }
        HashMap<String, scene::EntityHandle> keys;
        HierarchyKeys(probe, root, String(), keys);
        HashMap<Guid, Guid> byEntity; // the probe's guid -> the one to keep
        for (auto& [key, entity] : keys)
        {
            if (const Guid* id = previous.Find(key))
            {
                byEntity.InsertOrAssign(probe.GetEntityId(entity), *id);
            }
        }
        const Guid* rootId = byEntity.Find(probe.GetEntityId(root));
        out.root = rootId != nullptr ? *rootId : Guid{};
        out.nodes.Reserve(nodes.Size());
        for (scene::EntityHandle node : nodes)
        {
            const Guid* id = byEntity.Find(probe.GetEntityId(node));
            out.nodes.PushBack(id != nullptr ? *id : Guid{});
        }
        return true;
    }

    /// The guid of every entity in a model prefab, keyed as HierarchyKeys keys them: the payload's
    /// own guids (the instance's source ids), which a scene's placed instances refer to.
    [[nodiscard]] inline HashMap<String, Guid>
    PrefabEntityIds(IAllocator& allocator, foundation::content::Instance& prefab)
    {
        HashMap<String, Guid> ids;
        UniquePtr<IStream> payload = prefab.ReadData(u8"scene");
        if (!payload)
        {
            return ids;
        }
        scene::Scene scratch(allocator, prefab.Name());
        const scene::EntityHandle root = scene::SpawnPrefab(scratch, *payload, prefab.Id());
        if (!root.IsAssigned())
        {
            return ids;
        }
        const scene::Scene::PrefabInstanceState* state =
            scratch.FindPrefabInstanceByRoot(scratch.GetEntityId(root));
        if (state == nullptr)
        {
            return ids;
        }
        HashMap<String, scene::EntityHandle> keys;
        HierarchyKeys(scratch, root, String(), keys);
        for (auto& [key, entity] : keys)
        {
            const Guid live = scratch.GetEntityId(entity);
            for (usize i = 0; i < state->liveIds.Size() && i < state->sourceIds.Size(); ++i)
            {
                if (state->liveIds[i] == live)
                {
                    ids.InsertOrAssign(key, state->sourceIds[i]);
                    break;
                }
            }
        }
        return ids;
    }

    /// The guid of every entity in a saved model scene, keyed from its first root as
    /// HierarchyKeys keys them.
    [[nodiscard]] inline HashMap<String, Guid>
    SceneEntityIds(IAllocator& allocator, foundation::content::Instance& sceneInstance)
    {
        HashMap<String, Guid> ids;
        scene::Scene scratch(allocator, sceneInstance.Name());
        if (!scene::LoadScene(sceneInstance, scratch).IsOk() ||
            !scratch.GetFirstRoot().IsAssigned())
        {
            return ids;
        }
        HashMap<String, scene::EntityHandle> keys;
        HierarchyKeys(scratch, scratch.GetFirstRoot(), String(), keys);
        for (auto& [key, entity] : keys)
        {
            ids.InsertOrAssign(key, scratch.GetEntityId(entity));
        }
        return ids;
    }

    /// Generate (or refresh) the hierarchy prefab for a model manifest instance. Pure
    /// content-DB work; the caller handles editor-side follow-ups (instance rebuild,
    /// open-page refresh, notices).
    [[nodiscard]] inline ModelPrefabResult
    GenerateModelPrefab(IAllocator& allocator, foundation::content::Instance& manifestInstance)
    {
        ModelPrefabResult result;

        // "Prefab" beside the manifest; an existing one is reused so its guid (and every
        // placed instance) survives re-import. A non-prefab squatting on the name loses to
        // a suffixed fallback rather than being clobbered.
        foundation::content::Group& group = manifestInstance.OwningGroup();
        foundation::content::Instance* prefab = group.GetInstance(u8"Prefab");
        bool squatted = false;
        if (prefab != nullptr && prefab->TypeName() != StringView(u8"PrefabDocument"))
        {
            squatted = true;
            prefab = group.GetInstance(u8"Prefab.2");
        }
        result.regenerated = prefab != nullptr;

        ModelEntityIds ids;
        if (result.regenerated &&
            !KeptEntityIds(allocator, manifestInstance, PrefabEntityIds(allocator, *prefab), ids))
        {
            result.regenerated = false;
            return result;
        }
        scene::Scene scene(allocator, manifestInstance.Name());
        scene::EntityHandle root;
        if (!BuildModelScene(manifestInstance, scene, root, &ids))
        {
            result.regenerated = false;
            return result;
        }

        if (prefab == nullptr)
        {
            prefab = group.CreateInstance(squatted ? u8"Prefab.2" : u8"Prefab",
                                          scene::PrefabDocument::StaticType());
        }
        if (prefab == nullptr)
        {
            LOG_ERROR(u8"Import",
                      u8"model prefab: could not create the 'Prefab' instance beside '{}'",
                      manifestInstance.Name());
            return result;
        }

        MemoryStream payload;
        if (!scene::CapturePrefab(scene, root, payload).IsOk())
        {
            LOG_ERROR(u8"Import", u8"model prefab: capture failed for '{}'",
                      manifestInstance.Name());
            result.regenerated = false;
            return result;
        }

        scene::PrefabDocument doc;
        doc.name = String(manifestInstance.Name());
        if (!prefab->WriteObject(doc).IsOk() ||
            !prefab->WriteData(u8"scene", payload.Bytes(),
                               foundation::content::StreamEncoding::Text)
                 .IsOk())
        {
            LOG_ERROR(u8"Import", u8"model prefab write failed for '{}'",
                               manifestInstance.Name());
            result.regenerated = false;
            return result;
        }
        result.instance = prefab;
        return result;
    }

    /// Generate (or refresh) a scene of the model's node hierarchy: the same contents the prefab
    /// carries, saved as a standalone SceneDocument named "Scene" beside the manifest (a bare scene:
    /// model nodes only, no default camera/light). Re-import reuses the instance by name (same guid)
    /// so placed scene references survive.
    [[nodiscard]] inline ModelPrefabResult
    GenerateModelScene(IAllocator& allocator, foundation::content::Instance& manifestInstance)
    {
        ModelPrefabResult result;

        // "Scene" beside the manifest; an existing one is reused so its guid (and every placed
        // reference) survives re-import. A non-scene squatting on the name loses to a suffixed
        // fallback rather than being clobbered.
        foundation::content::Group& group = manifestInstance.OwningGroup();
        foundation::content::Instance* sceneInstance = group.GetInstance(u8"Scene");
        bool squatted = false;
        if (sceneInstance != nullptr &&
            sceneInstance->TypeName() != StringView(u8"SceneDocument"))
        {
            squatted = true;
            sceneInstance = group.GetInstance(u8"Scene.2");
        }
        result.regenerated = sceneInstance != nullptr;

        ModelEntityIds ids;
        if (result.regenerated &&
            !KeptEntityIds(allocator, manifestInstance, SceneEntityIds(allocator, *sceneInstance),
                           ids))
        {
            result.regenerated = false;
            return result;
        }
        scene::Scene scene(allocator, manifestInstance.Name());
        scene::EntityHandle root;
        if (!BuildModelScene(manifestInstance, scene, root, &ids))
        {
            result.regenerated = false;
            return result;
        }
        (void)root; // SaveScene captures the whole scene; the root is just its top entity

        if (sceneInstance == nullptr)
        {
            sceneInstance = group.CreateInstance(squatted ? u8"Scene.2" : u8"Scene",
                                                 scene::SceneDocument::StaticType());
        }
        if (sceneInstance == nullptr)
        {
            LOG_ERROR(u8"Import",
                      u8"model scene: could not create the 'Scene' instance beside '{}'",
                      manifestInstance.Name());
            return result;
        }

        if (!scene::SaveScene(scene, *sceneInstance).IsOk())
        {
            LOG_ERROR(u8"Import", u8"model scene write failed for '{}'",
                               manifestInstance.Name());
            result.regenerated = false;
            return result;
        }
        result.instance = sceneInstance;
        return result;
    }

    /// What a finished model import generates, by its options (null is the defaults): the
    /// prefab unless "Generate prefab" is off, the scene when "Generate scene" is on. Every host
    /// runs it once an import has landed, so a model imported anywhere gets the same assets; the
    /// editor adds its own effects (refreshing placed instances) around it. False, generating
    /// nothing, when `primary` is not a model manifest. A result's instance is null when that one
    /// was not asked for, or failed (logged).
    [[nodiscard]] inline bool GenerateForImport(IAllocator& allocator,
                                                foundation::content::Instance& primary,
                                                const ImportOptions* options,
                                                ModelPrefabResult& outPrefab,
                                                ModelPrefabResult& outScene)
    {
        outPrefab = ModelPrefabResult{};
        outScene = ModelPrefabResult{};
        const StringView manifestType(
            reinterpret_cast<const utf8char*>(ModelManifestAsset::StaticType().name));
        if (primary.TypeName() != manifestType)
        {
            return false;
        }
        bool wantPrefab = true;
        bool wantScene = false;
        if (const auto* model = Cast<ModelImportOptions>(const_cast<ImportOptions*>(options)))
        {
            wantPrefab = model->generatePrefab;
            wantScene = model->generateScene;
        }
        if (wantPrefab)
        {
            outPrefab = GenerateModelPrefab(allocator, primary);
        }
        if (wantScene)
        {
            outScene = GenerateModelScene(allocator, primary);
        }
        return true;
    }
}
