// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// engine.render:mesh_feed's out-of-line definitions (see MeshSceneFeeder.cppm).
module;
#include "Core/Prelude.h"
#include "Profiler/Profiler.h"

module engine.render;

import foundation.core;
import foundation.scene;
import foundation.render;
import foundation.resource; // ResourceManager: its product generation
import foundation.materials;
import foundation.geometry;
import foundation.profiler;

using namespace foundation::core;
using namespace foundation::render;

namespace engine::render
{
    MeshSceneFeeder::MeshSceneFeeder(IAllocator& allocator, scene::Scene& scene, MeshScene& meshes,
                                     const foundation::resource::ResourceManager* resources)
        : m_allocator(&allocator), m_scene(&scene), m_meshes(&meshes), m_resources(resources), m_held(allocator),
          m_skinned(allocator),
          m_pending(allocator), m_itemMeshes(allocator), m_slots(allocator),
          m_toPlace(allocator), m_placements(allocator), m_poses(allocator)
    {
        m_moved = scene.AddMovedList();
        m_activity = scene.AddActivityList();
    }

    MeshSceneFeeder::~MeshSceneFeeder()
    {
        m_scene->RemoveMovedList(m_moved);
        m_scene->RemoveActivityList(m_activity);
        if (m_manager != nullptr && m_scene->GetSystem<MeshComponentManager>() == m_manager)
        {
            m_manager->SetMarking(false);
        }
    }

    void MeshSceneFeeder::Sync()
    {
        MeshComponentManager* manager = m_scene->GetSystem<MeshComponentManager>();
        if (manager == nullptr)
        {
            return;
        }
        if (manager != m_manager)
        {
            Start(*manager);
            return;
        }
        // Each mesh is placed once a sync: one placed when described is not placed again below (a
        // second placement would take its new world as the previous one, and lose its motion).
        ++m_syncSerial;
        // Removals first: a component removed and added again is in both lists, dropped then added;
        // and an entity whose index was taken by another is dropped before the other is described.
        for (const scene::EntityHandle entity : manager->Removed())
        {
            Drop(entity);
        }
        // A product swapped behind a reference (a reload, a late load) marks no component: when the
        // resources say any product changed, every mesh is described again, on that frame alone.
        if (m_resources != nullptr && m_resources->ProductGeneration() != m_productGeneration)
        {
            m_productGeneration = m_resources->ProductGeneration();
            manager->ForEach([&](const MeshComponent& component, scene::EntityHandle entity)
                             { AddOrSet(entity, component); });
        }
        PROFILE_SCOPE("MeshFeed.Marked");
        for (const scene::EntityHandle entity : manager->Marked())
        {
            if (const MeshComponent* component = manager->Get(entity))
            {
                AddOrSet(entity, *component);
            }
        }
        // An animator that starts or stops posing a mesh writes nothing of the mesh's: when any
        // palette source says the meshes it poses changed, each mesh whose being posed differs from
        // its description is described again.
        const u64 posedVersion = scene::SkinningPaletteVersion(*m_scene);
        if (posedVersion != m_posedVersion)
        {
            m_posedVersion = posedVersion;
            for (u32 i = 0; i < m_held.Size(); ++i)
            {
                const scene::EntityHandle entity = m_held[i].entity;
                const MeshComponent* component =
                    (entity.IsAssigned() && m_scene->IsValid(entity)) ? manager->Get(entity) : nullptr;
                scene::SkinningPalette palette;
                if (component != nullptr && scene::FindSkinningPalette(*m_scene, entity, palette) != m_held[i].skinned)
                {
                    AddOrSet(entity, *component);
                }
            }
        }
        // The frame's moved meshes and every skinned one (its posed bounds follow its pose, which
        // changes every frame), each once, placed together.
        PROFILE_SCOPE("MeshFeed.Place");
        m_toPlace.Clear();
        const auto toPlace = [&](scene::EntityHandle entity, const MeshComponent& component)
        {
            Held* held = Find(entity);
            if (held != nullptr && held->placed != m_syncSerial && component.mesh.Get() != nullptr)
            {
                held->placed = m_syncSerial;
                m_toPlace.PushBack(Placing{entity, &component, held->object, held->skinned});
            }
        };
        for (const scene::EntityHandle entity : m_scene->Moved(m_moved))
        {
            if (const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr)
            {
                toPlace(entity, *component);
            }
        }
        usize keptSkinned = 0;
        for (usize i = 0; i < m_skinned.Size(); ++i)
        {
            const scene::EntityHandle entity = m_skinned[i];
            const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr;
            const Held* held = component != nullptr ? Find(entity) : nullptr;
            if (held == nullptr || !held->skinned)
            {
                continue; // no longer skinned, or gone: off the list
            }
            toPlace(entity, *component);
            m_skinned[keptSkinned++] = entity;
        }
        m_skinned.Resize(keptSkinned);
        PlaceAll();
        for (const scene::EntityHandle entity : m_scene->ActivityChanged(m_activity))
        {
            const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr;
            if (Held* held = component != nullptr ? Find(entity) : nullptr)
            {
                m_meshes->SetVisible(held->object, Visible(entity, *component));
            }
        }
        // Meshes not resolved yet are tried again until they are.
        Array<scene::EntityHandle> pending = Move(m_pending);
        m_pending = Array<scene::EntityHandle>(*m_allocator);
        for (const scene::EntityHandle entity : pending)
        {
            m_pendingOf[entity.index] = scene::EntityHandle::Invalid(); // listed again if still unresolved
            if (const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr)
            {
                AddOrSet(entity, *component);
            }
        }
        manager->ClearMarked();
        m_scene->ClearMoved(m_moved);
        m_scene->ClearActivityChanged(m_activity);
    }

    u32 MeshSceneFeeder::Compare(const ExtractedScene& extracted, String* first) const
    {
        u32 differing = 0;
        const auto differ = [&](scene::EntityHandle entity, const char8_t* what)
        {
            if (differing++ == 0 && first != nullptr)
            {
                *first = Format(u8"entity {}:{}: {}", entity.index, entity.generation, what);
            }
        };
        const auto near = [](f32 a, f32 b) { return Abs(a - b) <= 1e-3f * Max(1.0f, Abs(a)); };
        u32 drawn = 0;
        u64 lastEntity = ~u64{0}; // a split mesh's items sit together: its object is checked once
        for (const RenderData* data : extracted.Items())
        {
            if (data == nullptr || !DrawnFromMeshScene(*data))
            {
                continue;
            }
            const auto& item = static_cast<const MeshRenderData&>(*data);
            const scene::EntityHandle entity{EntityTag::Index(item.entityId), EntityTag::Generation(item.entityId)};
            const MeshObjectHandle object = ObjectOf(entity);
            if (!m_meshes->IsValid(object))
            {
                differ(entity, u8"drawn by extraction, missing from the mesh scene");
                continue;
            }
            if (item.entityId == lastEntity)
            {
                continue; // another item of the same split mesh
            }
            lastEntity = item.entityId;
            ++drawn;
            const Float4 sphere = m_meshes->Spheres()[object.index];
            const MeshBatchView batch = m_meshes->Batch(m_meshes->BatchOf(object));
            const GpuInstance& record = m_meshes->Records()[m_meshes->SlotOf(object)];
            const MeshObjectDescription& description = m_meshes->Description(object.index);
            if (sphere.w < 0.0f)
            {
                differ(entity, u8"drawn by extraction, hidden in the mesh scene");
            }
            else if (!near(sphere.x, item.worldCenter.x) || !near(sphere.y, item.worldCenter.y) ||
                     !near(sphere.z, item.worldCenter.z) || !near(sphere.w, item.worldRadius))
            {
                differ(entity, u8"bounds differ");
            }
            else if (batch.mesh != item.mesh || batch.materials.IsEmpty() ||
                     (batch.materials[0].Get() != nullptr && batch.materials[0].Get() != item.material))
            {
                differ(entity, u8"mesh or material differs");
            }
            else if (!BatchDrawsIn(batch, item.category))
            {
                differ(entity, u8"category differs");
            }
            else if (!near(record.tint.r, item.color.r) || !near(record.tint.g, item.color.g) ||
                     !near(record.tint.b, item.color.b) || !near(record.tint.a, item.color.a) ||
                     !near(description.fade, item.fade))
            {
                differ(entity, u8"colour or fade differs");
            }
            else if (description.castShadows != item.castShadows)
            {
                differ(entity, u8"shadow casting differs");
            }
        }
        // Nothing drawn that extraction does not draw.
        u32 visible = 0;
        for (u32 b = 0; b < m_meshes->BatchIndexEnd(); ++b)
        {
            if (!m_meshes->IsBatch(b) || !BatchPathDraws(m_meshes->Batch(b)))
            {
                continue;
            }
            for (const u32 member : m_meshes->BatchMembers(b))
            {
                visible += m_meshes->Spheres()[member].w >= 0.0f ? 1u : 0u;
            }
        }
        if (visible > drawn)
        {
            differ(scene::EntityHandle::Invalid(), u8"the mesh scene shows meshes extraction does not");
        }
        return differing;
    }

    MeshObjectHandle MeshSceneFeeder::ObjectOf(scene::EntityHandle entity) const noexcept
    {
        if (entity.index >= m_held.Size() || m_held[entity.index].entity != entity)
        {
            return MeshObjectHandle{};
        }
        return m_held[entity.index].object;
    }

    void MeshSceneFeeder::Start(MeshComponentManager& manager)
    {
        // A manager met for the first time (or a new one): what was held for an old one goes, and
        // every mesh it has is added; from now on only what changes is sent.
        for (const Held& held : m_held)
        {
            if (held.object.IsAssigned())
            {
                m_meshes->Remove(held.object);
            }
        }
        m_held.Clear();
        m_skinned.Clear();
        m_pending.Clear();
        m_pendingOf.Clear();
        m_itemMeshes.Clear();
        m_manager = &manager;
        m_productGeneration = m_resources != nullptr ? m_resources->ProductGeneration() : 0;
        m_posedVersion = scene::SkinningPaletteVersion(*m_scene); // each mesh is asked when described
        manager.SetMarking(true);
        manager.ForEach([&](const MeshComponent& component, scene::EntityHandle entity) { AddOrSet(entity, component); });
        manager.ClearMarked();
        m_scene->ClearMoved(m_moved);
        m_scene->ClearActivityChanged(m_activity);
    }

    void MeshSceneFeeder::AddOrSet(scene::EntityHandle entity, const MeshComponent& component)
    {
        geometry::StaticMesh* mesh = component.mesh.Get();
        if (mesh == nullptr)
        {
            // Not resolved yet (a late cook, an async load): tried again next frame, listed once
            // however often it is described meanwhile.
            Drop(entity);
            if (entity.index >= m_pendingOf.Size())
            {
                m_pendingOf.Resize(entity.index + 1u, scene::EntityHandle::Invalid());
            }
            if (m_pendingOf[entity.index] != entity)
            {
                m_pendingOf[entity.index] = entity;
                m_pending.PushBack(entity);
            }
            return;
        }
        // The description extraction gives the mesh's item (FillMeshRenderData).
        m_slots.Clear();
        for (const auto& material : component.materials)
        {
            m_slots.PushBack(material.Get());
        }
        if (m_slots.IsEmpty())
        {
            m_slots.PushBack(nullptr); // no material: the renderer's default draws it
        }
        scene::SkinningPalette palette;
        const bool skinned = scene::FindSkinningPalette(*m_scene, entity, palette);
        MeshObjectDescription description;
        description.mesh = mesh;
        description.materials = Span<materials::Material* const>{m_slots.Data(), m_slots.Size()};
        description.fade = Clamp(component.fade, 0.0f, 1.0f);
        description.castShadows = component.castShadows;
        description.category = MeshSlotCategory(m_slots[0], description.fade);
        description.skinned = skinned;
        description.overrides = Span<const MaterialPropertyOverride>{component.materialOverrides.Data(),
                                                                    component.materialOverrides.Size()};
        description.overrideVersion = component.materialOverrideVersion;
        description.scene = m_scene->Serial();
        description.color = ToLinear(component.color);
        description.lodBias = component.lodBias;
        description.forceLod = component.forceLod;
        description.entityId = PackEntity(entity);

        if (entity.index >= m_held.Size())
        {
            m_held.Resize(entity.index + 1u);
        }
        Held& held = m_held[entity.index];
        if (held.entity != entity || !m_meshes->IsValid(held.object))
        {
            // A stale holder of the index (its entity gone, never dropped) takes its object with it:
            // left in the mesh scene, nothing would ever remove it, and it would be drawn for good.
            if (held.entity != entity && m_meshes->IsValid(held.object))
            {
                m_meshes->Remove(held.object);
            }
            ListItems(held, false); // and leaves the list
            held = Held{};
            held.entity = entity;
            held.object = m_meshes->Add(description, m_scene->GetWorldMatrix(entity), mesh->bounds);
            held.mesh = mesh; // placed with this mesh's bounds
        }
        else
        {
            m_meshes->Set(held.object, description);
        }
        if (skinned && !held.skinned)
        {
            m_skinned.PushBack(entity);
        }
        held.skinned = skinned;
        if (skinned || held.mesh != mesh)
        {
            Place(entity, component); // its posed bounds, or a new mesh's, not those it was given
        }
        held.mesh = mesh;
        // A slot drawn in neither opaque nor masked (blended) stays an extracted item.
        bool items = false;
        for (materials::Material* slot : m_slots)
        {
            const RenderCategory category = MeshSlotCategory(slot != nullptr ? slot : m_slots[0], description.fade);
            items = items || (category != RenderCategories::Opaque && category != RenderCategories::Masked);
        }
        ListItems(held, items);
        if (!skinned)
        {
            m_meshes->SetPose(held.object, MeshPose{}); // no longer skinned: no bones to upload
        }
        m_meshes->SetVisible(held.object, Visible(entity, component));
    }

    void MeshSceneFeeder::Drop(scene::EntityHandle entity)
    {
        if (entity.index >= m_held.Size() || m_held[entity.index].entity != entity)
        {
            return;
        }
        m_meshes->Remove(m_held[entity.index].object);
        ListItems(m_held[entity.index], false);
        m_held[entity.index] = Held{};
    }

    void MeshSceneFeeder::ListItems(Held& held, bool items)
    {
        if (held.items == items)
        {
            return;
        }
        held.items = items;
        if (items)
        {
            m_itemMeshes.PushBack(held.entity);
            return;
        }
        for (usize i = 0; i < m_itemMeshes.Size(); ++i)
        {
            if (m_itemMeshes[i] == held.entity)
            {
                m_itemMeshes[i] = m_itemMeshes.Back();
                m_itemMeshes.PopBack();
                return;
            }
        }
    }

    void MeshSceneFeeder::PlaceAll()
    {
        const u32 count = static_cast<u32>(m_toPlace.Size());
        m_placements.Resize(count);
        m_poses.Resize(count);
        // Each mesh's world, posed bounds and palettes, apart from every other's (extraction asks
        // the same of the scene across the job system).
        const bool simulating = m_scene->SimulationEnabled();
        const auto measure = [&](u32 k)
        {
            const Placing& p = m_toPlace[k];
            const geometry::StaticMesh* mesh = p.component->mesh.Get();
            AABB bounds = mesh->bounds;
            MeshPose pose;
            scene::SkinningPalette palette;
            if (p.skinned && scene::FindSkinningPalette(*m_scene, p.entity, palette))
            {
                AABB posed;
                if (mesh->PosedBounds(Span<const Float4x4>{palette.current, palette.boneCount}, posed))
                {
                    bounds = posed;
                }
                // A scene not simulating keeps no previous pose, as extraction: the animator's last two
                // poses stay a step apart, and drawn as motion they would shimmer under TAA.
                pose = MeshPose{palette.current, simulating ? palette.previous : nullptr, palette.boneCount};
            }
            m_placements[k] = MeshPlacement{p.object, m_scene->GetWorldMatrix(p.entity), bounds};
            m_poses[k] = pose;
        };
        if (HasGlobalJobSystem() && count >= MeshScene::kParallelPlacements)
        {
            GlobalJobs().ParallelFor(count, measure);
        }
        else
        {
            for (u32 k = 0; k < count; ++k)
            {
                measure(k);
            }
        }
        m_meshes->SetTransforms(Span<const MeshPlacement>{m_placements.Data(), m_placements.Size()});
        for (u32 k = 0; k < count; ++k)
        {
            if (m_toPlace[k].skinned)
            {
                m_meshes->SetPose(m_toPlace[k].object, m_poses[k]); // its palettes are this frame's
            }
        }
    }

    void MeshSceneFeeder::Place(scene::EntityHandle entity, const MeshComponent& component)
    {
        Held* held = Find(entity);
        geometry::StaticMesh* mesh = component.mesh.Get();
        if (held == nullptr || mesh == nullptr)
        {
            return;
        }
        held->placed = m_syncSerial; // not placed again this sync
        // The bounds extraction culls by: the bind pose's, or a pose reaching past it (an arm raised).
        AABB bounds = mesh->bounds;
        scene::SkinningPalette palette;
        AABB posed;
        const bool posedNow = held->skinned && scene::FindSkinningPalette(*m_scene, entity, palette);
        if (posedNow && mesh->PosedBounds(Span<const Float4x4>{palette.current, palette.boneCount}, posed))
        {
            bounds = posed;
        }
        // Its palettes are this frame's: the frame's bone upload reads them. A scene not simulating
        // (a paused Game tab) keeps no previous pose, as extraction does: the animator's last two
        // poses stay a step apart, and drawn as motion they would shimmer under TAA.
        const Float4x4* previous = m_scene->SimulationEnabled() ? palette.previous : nullptr;
        m_meshes->SetPose(held->object, posedNow ? MeshPose{palette.current, previous, palette.boneCount} : MeshPose{});
        m_meshes->SetTransform(held->object, m_scene->GetWorldMatrix(entity), bounds);
    }

    bool MeshSceneFeeder::Visible(scene::EntityHandle entity, const MeshComponent& component) const
    {
        return component.visible && m_scene->IsEffectivelyActive(entity);
    }

    MeshSceneFeeder::Held* MeshSceneFeeder::Find(scene::EntityHandle entity) noexcept
    {
        if (entity.index >= m_held.Size() || m_held[entity.index].entity != entity)
        {
            return nullptr;
        }
        return &m_held[entity.index];
    }
}
