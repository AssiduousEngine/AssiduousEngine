// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// engine.render:mesh_feed's out-of-line definitions (see MeshSceneFeeder.cppm).
module;
#include "Core/Prelude.h"

module engine.render;

import foundation.core;
import foundation.scene;
import foundation.render;
import foundation.resource; // ResourceManager: its product generation
import foundation.materials;
import foundation.geometry;

using namespace foundation::core;
using namespace foundation::render;

namespace engine::render
{
    MeshSceneFeeder::MeshSceneFeeder(IAllocator& allocator, scene::Scene& scene, MeshScene& meshes,
                                     const foundation::resource::ResourceManager* resources)
        : m_allocator(&allocator), m_scene(&scene), m_meshes(&meshes), m_resources(resources), m_held(allocator),
          m_skinned(allocator),
          m_pending(allocator), m_itemMeshes(allocator), m_slots(allocator)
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
        // A product swapped behind a reference (a reload, a late load) marks no component: when the
        // resources say any product changed, every mesh is described again, on that frame alone.
        if (m_resources != nullptr && m_resources->ProductGeneration() != m_productGeneration)
        {
            m_productGeneration = m_resources->ProductGeneration();
            manager->ForEach([&](const MeshComponent& component, scene::EntityHandle entity)
                             { AddOrSet(entity, component); });
        }
        // Removals first: a component removed and added again is in both lists, dropped then added.
        for (const scene::EntityHandle entity : manager->Removed())
        {
            Drop(entity);
        }
        for (const scene::EntityHandle entity : manager->Marked())
        {
            if (const MeshComponent* component = manager->Get(entity))
            {
                AddOrSet(entity, *component);
            }
        }
        for (const scene::EntityHandle entity : m_scene->Moved(m_moved))
        {
            const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr;
            if (component != nullptr && Find(entity) != nullptr)
            {
                Place(entity, *component);
            }
        }
        for (const scene::EntityHandle entity : m_scene->ActivityChanged(m_activity))
        {
            const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr;
            if (Held* held = component != nullptr ? Find(entity) : nullptr)
            {
                m_meshes->SetVisible(held->object, Visible(entity, *component));
            }
        }
        // A skinned mesh's posed bounds follow its pose, which changes every frame.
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
            Place(entity, *component);
            m_skinned[keptSkinned++] = entity;
        }
        m_skinned.Resize(keptSkinned);
        // Meshes not resolved yet are tried again until they are.
        Array<scene::EntityHandle> pending = Move(m_pending);
        m_pending = Array<scene::EntityHandle>(*m_allocator);
        for (const scene::EntityHandle entity : pending)
        {
            if (const MeshComponent* component = m_scene->IsValid(entity) ? manager->Get(entity) : nullptr)
            {
                AddOrSet(entity, *component);
            }
        }
        manager->ClearMarked();
        m_scene->ClearMoved(m_moved);
        m_scene->ClearActivityChanged(m_activity);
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
        m_itemMeshes.Clear();
        m_manager = &manager;
        m_productGeneration = m_resources != nullptr ? m_resources->ProductGeneration() : 0;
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
            // Not resolved yet (a late cook, an async load): tried again next frame.
            Drop(entity);
            m_pending.PushBack(entity);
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
            ListItems(held, false); // a stale holder of the index (never dropped) leaves the list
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

    void MeshSceneFeeder::Place(scene::EntityHandle entity, const MeshComponent& component)
    {
        Held* held = Find(entity);
        geometry::StaticMesh* mesh = component.mesh.Get();
        if (held == nullptr || mesh == nullptr)
        {
            return;
        }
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
