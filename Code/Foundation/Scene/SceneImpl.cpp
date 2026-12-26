// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Scene - foundation.scene:scene implementation unit.
//
// Out-of-line definitions for Scene's non-trivial member functions.
// The class declaration and trivial inline accessors stay in Scene.cppm; the substantial
// method bodies live here so the interface partition stays small.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"
#include "Core/Debug/Assert.h"
#include "Profiler/Profiler.h"
#include <type_traits>

module foundation.scene;

import foundation.core;
import foundation.profiler; // the update's scopes

using namespace foundation::core;

namespace foundation::scene
{
    EntityHandle Scene::CreateEntity(StringView name)
    {
        return CreateEntityInternal(NewEntityId(), name);
    }

    Guid Scene::NewEntityId()
    {
        // An id already in the scene is rolled again: the generator is not advanced past the
        // entities a load brings in, and a scene seeded with SeedIds repeats its sequence
        // (entities sharing a guid corrupt saves).
        Guid id = Guid::Generate(m_rng);
        while (FindEntity(id).IsAssigned())
        {
            id = Guid::Generate(m_rng);
        }
        return id;
    }

    EntityHandle Scene::CreateEntity(const Guid& id, StringView name)
    {
        return CreateEntityInternal(id, name);
    }

    SceneTable& SceneTable::Get() noexcept
    {
        static SceneTable table; // one for the process, never destroyed before a scene that frees in it
        return table;
    }

    SceneTable::Slot SceneTable::Take(Scene* scene) noexcept
    {
        ScopedLock lock(m_lock);
        u32 index = m_freeHead;
        if (index != kNoFree)
        {
            m_freeHead = m_entries[index].nextFree;
        }
        else if (m_used < kCapacity)
        {
            index = m_used++;
        }
        else
        {
            DIAGNOSTIC_ASSERT(false && "more scenes alive at once than SceneTable::kCapacity");
            return Slot{}; // the scene works; what holds it past a call reads it gone
        }
        Entry& entry = m_entries[index];
        entry.scene.store(scene, MemoryOrder::Release);
        ++m_live;
        return Slot{index, entry.generation.load(MemoryOrder::Relaxed)};
    }

    void SceneTable::Free(Slot slot) noexcept
    {
        if (slot.generation == 0 || slot.index >= kCapacity)
        {
            return;
        }
        ScopedLock lock(m_lock);
        Entry& entry = m_entries[slot.index];
        if (entry.generation.load(MemoryOrder::Relaxed) != slot.generation)
        {
            return;
        }
        u32 next = slot.generation + 1;
        entry.generation.store(next == 0 ? 1 : next, MemoryOrder::Release); // stale names read null first
        entry.scene.store(nullptr, MemoryOrder::Release);
        entry.nextFree = m_freeHead;
        m_freeHead = slot.index;
        --m_live;
    }

    u32 SceneTable::LiveCount() const noexcept
    {
        ScopedLock lock(m_lock);
        return m_live;
    }

    Scene::~Scene()
    {
        SceneTable::Get().Free(m_tableSlot); // what scripts hold reads gone from here
        m_life->m_scene = nullptr;           // and a re-resolving handle anchored on it
        if (m_run != nullptr)
        {
            m_run->Mutations().Cancel(this); // its queued destroys go with it
        }
    }

    void Scene::DestroyEntity(EntityHandle entity)
    {
        if (!IsValid(entity))
        {
            return;
        }
        if (m_isUpdating)
        {
            m_pendingDestroys.PushBack(entity);
            return;
        }
        if (m_run != nullptr && m_run->Mutations().IsDeferring())
        {
            m_pendingDestroys.PushBack(entity);
            QueueRunFlush();
            return;
        }
        // Now, through the queue, so the hooks of what goes destroy after it, not inside it.
        m_pendingDestroys.PushBack(entity);
        ProcessPendingDestroys();
    }

    bool Scene::IsValid(EntityHandle entity) const noexcept
    {
        if (!entity.IsAssigned() || entity.index >= m_entities.Size())
        {
            return false;
        }
        const EntitySlot& slot = m_entities[entity.index];
        return slot.alive && slot.generation == entity.generation;
    }

    Guid Scene::GetEntityId(EntityHandle entity) const
    {
        return IsValid(entity) ? m_entities[entity.index].persistentId : Guid{};
    }

    EntityHandle Scene::FindEntity(const Guid& id)
    {
        EntityHandle* found = m_idMap.Find(id);
        if (found == nullptr)
        {
            return EntityHandle::Invalid();
        }
        if (IsValid(*found))
        {
            return *found;
        }
        m_idMap.Remove(id);
        return EntityHandle::Invalid();
    }

    StringView Scene::GetEntityName(EntityHandle entity) const
    {
        return IsValid(entity) ? m_entities[entity.index].name.AsView() : StringView{};
    }

    void Scene::SetEntityName(EntityHandle entity, StringView name)
    {
        if (!IsValid(entity))
        {
            return;
        }
        m_entities[entity.index].name = String(name);
        ++m_revision;
    }

    bool Scene::IsActive(EntityHandle entity) const noexcept
    {
        return IsValid(entity) && m_entities[entity.index].active;
    }

    bool Scene::IsEffectivelyActive(EntityHandle entity) const noexcept
    {
        return IsValid(entity) && m_entities[entity.index].effectiveActive;
    }

    void Scene::SetActive(EntityHandle entity, bool active)
    {
        if (!IsValid(entity))
        {
            return;
        }
        if (m_entities[entity.index].active == active)
        {
            return;
        }
        m_entities[entity.index].active = active;
        // Settle the effective cache before notifying, so a listener that queries
        // IsEffectivelyActive from the hook sees the new state. The hook itself is an own-flag
        // change notification only, not the gating mechanism: consumers poll
        // IsEffectivelyActive in their own loops.
        RefreshEffectiveActive(entity);
        ++m_revision;
        for (SceneSystem* s : m_sortedSystems)
        {
            s->OnEntityActiveChanged(entity, active);
        }
    }

    void Scene::RefreshEffectiveActive(EntityHandle entity)
    {
        if (!IsValid(entity))
        {
            return;
        }
        const EntityHandle parent = m_transforms[entity.index].parent;
        const bool parentEffective =
            parent.IsAssigned() ? m_entities[parent.index].effectiveActive : true;

        // Iterative subtree walk: (slot index, ancestors-effective-through-parent).
        struct Item
        {
            u32 index;
            bool parentEffective;
        };
        Array<Item> stack;
        stack.PushBack(Item{entity.index, parentEffective});
        while (!stack.IsEmpty())
        {
            const Item item = stack.Back();
            stack.PopBack();
            EntitySlot& slot = m_entities[item.index];
            const bool effective = slot.active && item.parentEffective;
            if (slot.effectiveActive == effective && !slot.active)
            {
                // Own flag false and already cached false: every descendant is false too
                // (their chain runs through this node), so nothing below can change.
                continue;
            }
            if (slot.effectiveActive != effective && m_activityLists.Any())
            {
                m_activityLists.Note(EntityHandle{item.index, slot.generation}, m_entities.Size());
            }
            slot.effectiveActive = effective;
            for (EntityHandle c = m_transforms[item.index].firstChild; c.IsAssigned();
                 c = m_transforms[c.index].nextSibling)
            {
                stack.PushBack(Item{c.index, effective});
            }
        }
    }

    void Scene::AddPrefabInstance(UniquePtr<PrefabInstanceState> state)
    {
        if (state)
        {
            if (!m_prefabInstanceByRoot.Contains(state->rootEntityId))
            {
                m_prefabInstanceByRoot.InsertOrAssign(state->rootEntityId, state.Get());
            }
            m_prefabInstances.PushBack(static_cast<UniquePtr<PrefabInstanceState>&&>(state));
        }
    }

    Scene::PrefabInstanceState* Scene::FindPrefabInstanceByRoot(const Guid& rootEntityId)
    {
        PrefabInstanceState** found = m_prefabInstanceByRoot.Find(rootEntityId);
        return found != nullptr ? *found : nullptr;
    }

    void Scene::RemovePrefabInstance(const Guid& rootEntityId)
    {
        PrefabInstanceState** found = m_prefabInstanceByRoot.Find(rootEntityId);
        if (found == nullptr)
        {
            return;
        }
        // The list keeps its order (the scene saves in it), so the removal is a scan.
        const PrefabInstanceState* state = *found;
        for (usize i = 0; i < m_prefabInstances.Size(); ++i)
        {
            if (m_prefabInstances[i].Get() == state)
            {
                UnindexPrefabInstance(*state);
                m_prefabInstances.RemoveAt(i);
                return;
            }
        }
    }

    void Scene::UnindexPrefabInstance(const PrefabInstanceState& state)
    {
        PrefabInstanceState** found = m_prefabInstanceByRoot.Find(state.rootEntityId);
        if (found == nullptr || *found != &state)
        {
            return;
        }
        for (const UniquePtr<PrefabInstanceState>& other : m_prefabInstances)
        {
            if (other.Get() != &state && other->rootEntityId == state.rootEntityId)
            {
                *found = other.Get();
                return;
            }
        }
        m_prefabInstanceByRoot.Remove(state.rootEntityId);
    }

    usize Scene::PrefabInstanceCount() const noexcept { return m_prefabInstances.Size(); }

    void Scene::AddPendingPrefabInstance(UniquePtr<PendingPrefabInstance> pending)
    {
        if (pending)
        {
            m_pendingPrefabs.PushBack(static_cast<UniquePtr<PendingPrefabInstance>&&>(pending));
        }
    }

    Array<UniquePtr<Scene::PendingPrefabInstance>> Scene::TakePendingPrefabInstances()
    {
        Array<UniquePtr<PendingPrefabInstance>> out =
            static_cast<Array<UniquePtr<PendingPrefabInstance>>&&>(m_pendingPrefabs);
        m_pendingPrefabs = Array<UniquePtr<PendingPrefabInstance>>{};
        return out;
    }

    usize Scene::PendingPrefabInstanceCount() const noexcept { return m_pendingPrefabs.Size(); }

    void Scene::AddPendingParent(const Guid& child, const Guid& parent)
    {
        m_pendingParents.InsertOrAssign(child, parent);
    }

    Guid Scene::PendingParent(const Guid& child) const
    {
        const Guid* parent = m_pendingParents.Find(child);
        return (parent != nullptr) ? *parent : Guid{};
    }

    void Scene::LinkPendingParents()
    {
        for (const auto& kv : m_pendingParents)
        {
            EntityHandle child = FindEntity(kv.key);
            EntityHandle parent = FindEntity(kv.value);
            if (child.IsAssigned() && parent.IsAssigned() && !GetParent(child).IsAssigned())
            {
                SetParent(child, parent);
            }
        }
        m_pendingParents.Clear();
    }

    void Scene::ForEachPendingPrefabInstance(const Function<void(PendingPrefabInstance&)>& fn)
    {
        for (const UniquePtr<PendingPrefabInstance>& p : m_pendingPrefabs)
        {
            if (p)
            {
                fn(*p);
            }
        }
    }

    void Scene::SetLocalTransform(EntityHandle entity, const Transform& transform)
    {
        if (!IsValid(entity))
        {
            return;
        }
        m_transforms[entity.index].local = transform;
        MarkDirty(entity);
    }

    Transform Scene::GetLocalTransform(EntityHandle entity) const
    {
        return IsValid(entity) ? m_transforms[entity.index].local : Transform{};
    }

    void Scene::SetLocalPosition(EntityHandle entity, Float3 position)
    {
        if (!IsValid(entity))
        {
            return;
        }
        m_transforms[entity.index].local.position = position;
        MarkDirty(entity);
    }

    Float4x4 Scene::GetWorldMatrix(EntityHandle entity) const
    {
        if (!IsValid(entity))
        {
            return Float4x4::Identity();
        }
        // Moved since the last UpdateTransforms (it, or an ancestor: MarkDirty cascades down), the
        // cache is a frame old: compose it fresh. Read mid-update (a script's onUpdate, after
        // physics has written this frame's pose), the cached matrix would say where the entity was
        // last frame, and a camera following it would shake.
        const TransformData& t = m_transforms[entity.index];
        return t.dirty ? ComposeWorldMatrix(entity) : t.worldMatrix;
    }

    Float4x4 Scene::GetPrevWorldMatrix(EntityHandle entity) const
    {
        return IsValid(entity) ? m_transforms[entity.index].prevWorldMatrix : Float4x4::Identity();
    }

    Float3 Scene::GetWorldPosition(EntityHandle entity) const
    {
        const Float4x4 w = GetWorldMatrix(entity);
        return Float3{w.m[3][0], w.m[3][1], w.m[3][2]};
    }

    Quaternion Scene::GetWorldRotation(EntityHandle entity) const
    {
        Float3 translation;
        Quaternion rotation = Quaternion::Identity;
        Float3 scale;
        if (!Decompose(GetWorldMatrix(entity), translation, rotation, scale))
        {
            return Quaternion::Identity;
        }
        return rotation;
    }

    bool Scene::IsTransformUpdatedThisFrame(EntityHandle entity) const
    {
        return IsValid(entity) && m_transforms[entity.index].updatedThisFrame;
    }

    EntityHandle Scene::GetParent(EntityHandle entity) const
    {
        return IsValid(entity) ? m_transforms[entity.index].parent : EntityHandle::Invalid();
    }

    EntityHandle Scene::GetFirstChild(EntityHandle entity) const
    {
        return IsValid(entity) ? m_transforms[entity.index].firstChild : EntityHandle::Invalid();
    }

    EntityHandle Scene::GetNextSibling(EntityHandle entity) const
    {
        return IsValid(entity) ? m_transforms[entity.index].nextSibling : EntityHandle::Invalid();
    }

    u32 Scene::GetChildCount(EntityHandle entity) const
    {
        if (!IsValid(entity))
        {
            return 0;
        }
        u32 count = 0;
        EntityHandle child = m_transforms[entity.index].firstChild;
        while (child.IsAssigned() && IsValid(child))
        {
            ++count;
            child = m_transforms[child.index].nextSibling;
        }
        return count;
    }

    EntityHandle Scene::FindEntityByName(StringView name) const
    {
        for (u32 i = 0; i < m_entities.Size(); ++i)
        {
            if (m_entities[i].alive && m_entities[i].name.AsView() == name)
            {
                return EntityHandle{i, m_entities[i].generation};
            }
        }
        return EntityHandle::Invalid();
    }

    EntityHandle Scene::FindChildByName(EntityHandle parent, StringView name) const
    {
        EntityHandle child = parent.IsAssigned() ? GetFirstChild(parent) : GetFirstRoot();
        while (child.IsAssigned() && IsValid(child))
        {
            if (GetEntityName(child) == name)
            {
                return child;
            }
            child = GetNextSibling(child);
        }
        return EntityHandle::Invalid();
    }

    EntityHandle Scene::FindEntityByPath(StringView path) const
    {
        EntityHandle current = EntityHandle::Invalid(); // start at the roots
        bool matchedAny = false;
        usize begin = 0;
        for (usize i = 0; i <= path.Size(); ++i)
        {
            if (i != path.Size() && path[i] != u8'/')
            {
                continue;
            }
            const StringView segment = path.SubStr(begin, i - begin);
            begin = i + 1;
            if (segment.IsEmpty())
            {
                continue;
            } // tolerate // and leading/trailing /
            current = FindChildByName(current, segment);
            if (!current.IsAssigned())
            {
                return EntityHandle::Invalid();
            }
            matchedAny = true;
        }
        return matchedAny ? current : EntityHandle::Invalid();
    }

    void Scene::SetParent(EntityHandle child, EntityHandle parent)
    {
        if (!IsValid(child))
        {
            return;
        }
        if (parent.IsAssigned() && !IsValid(parent))
        {
            return;
        }
        if (child == parent)
        {
            return;
        }
        if (parent.IsAssigned() && IsDescendantOf(parent, child))
        {
            return;
        } // cycle guard

        RemoveFromParent(child);
        m_transforms[child.index].parent = parent;
        if (parent.IsAssigned())
        {
            TransformData& p = m_transforms[parent.index];
            AppendToList(child, p.firstChild, p.lastChild);
        }
        else
        {
            AppendToList(child, m_firstRoot, m_lastRoot);
        }
        MarkDirty(child);
        RefreshEffectiveActive(child); // the ancestor chain changed; resettle the subtree
        ++m_revision;
    }

    void Scene::SetParent(EntityHandle child, EntityHandle parent, bool keepWorldTransform)
    {
        if (!keepWorldTransform)
        {
            SetParent(child, parent);
            return;
        }
        if (!IsValid(child))
        {
            return;
        }
        const Float4x4 childWorld = ComposeWorldMatrix(child);
        const u64 before = m_revision;
        SetParent(child, parent);
        if (m_revision != before)
        {
            ApplyWorldAsLocal(child, childWorld);
        }
    }

    void Scene::MoveBefore(EntityHandle child, EntityHandle sibling, bool keepWorldTransform)
    {
        if (!keepWorldTransform)
        {
            MoveBefore(child, sibling);
            return;
        }
        if (!IsValid(child))
        {
            return;
        }
        const Float4x4 childWorld = ComposeWorldMatrix(child);
        const u64 before = m_revision;
        MoveBefore(child, sibling);
        if (m_revision != before)
        {
            ApplyWorldAsLocal(child, childWorld);
        }
    }

    Float4x4 Scene::ComposeWorldMatrix(EntityHandle entity) const
    {
        Float4x4 world = Float4x4::Identity();
        for (EntityHandle e = entity; IsValid(e); e = m_transforms[e.index].parent)
        {
            world = world * m_transforms[e.index].local.ToMatrix();
        }
        return world;
    }

    void Scene::MoveBefore(EntityHandle child, EntityHandle sibling)
    {
        if (!IsValid(child) || !IsValid(sibling))
        {
            return;
        }
        if (child == sibling)
        {
            return;
        }
        if (m_transforms[sibling.index].prevSibling == child)
        {
            return;
        } // already there
        const EntityHandle parent = m_transforms[sibling.index].parent;
        if (parent.IsAssigned() && IsDescendantOf(parent, child))
        {
            return;
        } // cycle guard

        RemoveFromParent(child);
        TransformData& c = m_transforms[child.index];
        TransformData& s = m_transforms[sibling.index];
        c.parent = parent;
        c.nextSibling = sibling;
        c.prevSibling = s.prevSibling;
        if (s.prevSibling.IsAssigned())
        {
            m_transforms[s.prevSibling.index].nextSibling = child;
        }
        else if (parent.IsAssigned())
        {
            m_transforms[parent.index].firstChild = child;
        }
        else
        {
            m_firstRoot = child;
        }
        s.prevSibling = child;
        MarkDirty(child);
        RefreshEffectiveActive(child); // the parent may have changed with the splice
        ++m_revision;
    }

    void Scene::UpdateTransforms()
    {
        PROFILE_SCOPE("Scene.UpdateTransforms");
        const u32 count = static_cast<u32>(m_transforms.Size());
        if (count == 0)
        {
            return;
        }

        for (u32 idx : m_transformsUpdatedThisFrame)
        {
            if (idx >= m_transforms.Size())
            {
                continue;
            }
            TransformData& d = m_transforms[idx];
            d.updatedThisFrame = false;
            if (!d.dirty && m_entities[idx].alive)
            {
                d.prevWorldMatrix = d.worldMatrix;
            }
        }
        m_transformsUpdatedThisFrame.Clear();

        // Recurse from every dirty-subtree top: a dirty entity whose parent is clean (or who
        // has none). MarkDirty propagates down, so interior dirty nodes always have a dirty
        // parent, but a freshly reparented entity under a clean parent is also a top, and a
        // roots-only scan would leave its world matrix stale until something moved the parent.
        for (u32 i = 0; i < count; ++i)
        {
            const TransformData& d = m_transforms[i];
            if (!d.dirty || !m_entities[i].alive)
            {
                continue;
            }
            if (!d.parent.IsAssigned())
            {
                UpdateTransformRecursive(i, Float4x4::Identity());
            }
            else if (!m_transforms[d.parent.index].dirty)
            {
                // The parent is clean, so its cached world matrix is current.
                UpdateTransformRecursive(i, m_transforms[d.parent.index].worldMatrix);
            }
        }
    }

    Span<const u32> Scene::TransformsUpdatedThisFrame() const noexcept
    {
        return {m_transformsUpdatedThisFrame.Data(), m_transformsUpdatedThisFrame.Size()};
    }

    Scene::ChangeListId Scene::EntityChangeLists::Add()
    {
        u32 slot = 0;
        while (slot < m_lists.Size() && m_lists[slot].inUse)
        {
            ++slot;
        }
        if (slot == m_lists.Size())
        {
            m_lists.PushBack(List{});
        }
        m_lists[slot].inUse = true;
        ++m_inUse;
        return ChangeListId{slot};
    }

    void Scene::EntityChangeLists::Remove(ChangeListId list)
    {
        if (Find(list) == nullptr)
        {
            return;
        }
        m_lists[list.value] = List{};
        --m_inUse;
    }

    Scene::EntityChangeLists::List* Scene::EntityChangeLists::Find(ChangeListId list) noexcept
    {
        return list.IsValid() && list.value < m_lists.Size() && m_lists[list.value].inUse ? &m_lists[list.value] : nullptr;
    }

    const Scene::EntityChangeLists::List* Scene::EntityChangeLists::Find(ChangeListId list) const noexcept
    {
        return list.IsValid() && list.value < m_lists.Size() && m_lists[list.value].inUse ? &m_lists[list.value] : nullptr;
    }

    Span<const EntityHandle> Scene::EntityChangeLists::Entries(ChangeListId list) const noexcept
    {
        const List* found = Find(list);
        return found != nullptr ? Span<const EntityHandle>{found->entities.Data(), found->entities.Size()}
                                : Span<const EntityHandle>{};
    }

    void Scene::EntityChangeLists::Clear(ChangeListId list)
    {
        List* found = Find(list);
        if (found == nullptr)
        {
            return;
        }
        for (const EntityHandle entity : found->entities)
        {
            if (entity.index < found->listed.Size())
            {
                found->listed[entity.index] = false;
            }
        }
        found->entities.Clear();
    }

    void Scene::EntityChangeLists::Note(EntityHandle entity, usize entityCount)
    {
        for (List& list : m_lists)
        {
            if (!list.inUse)
            {
                continue;
            }
            if (entity.index >= list.listed.Size())
            {
                list.listed.Resize(entityCount, false);
            }
            if (!list.listed[entity.index])
            {
                list.listed[entity.index] = true;
                list.entities.PushBack(entity);
            }
        }
    }

    void Scene::EntityChangeLists::Unlist(u32 index)
    {
        for (List& list : m_lists)
        {
            if (index < list.listed.Size())
            {
                list.listed[index] = false;
            }
        }
    }

    Scene::ChangeListId Scene::AddMovedList() { return m_movedLists.Add(); }
    void Scene::RemoveMovedList(ChangeListId list) { m_movedLists.Remove(list); }
    Span<const EntityHandle> Scene::Moved(ChangeListId list) const noexcept { return m_movedLists.Entries(list); }
    void Scene::ClearMoved(ChangeListId list) { m_movedLists.Clear(list); }

    Scene::ChangeListId Scene::AddActivityList() { return m_activityLists.Add(); }
    void Scene::RemoveActivityList(ChangeListId list) { m_activityLists.Remove(list); }
    Span<const EntityHandle> Scene::ActivityChanged(ChangeListId list) const noexcept
    {
        return m_activityLists.Entries(list);
    }
    void Scene::ClearActivityChanged(ChangeListId list) { m_activityLists.Clear(list); }

    // ---- SceneModuleContributions (declared in :composition) --------------------------------------
    SceneModuleContributions& SceneModuleContributions::Global() noexcept
    {
        static SceneModuleContributions instance; // one per process, across shared libraries
        return instance;
    }

    bool SceneModuleContributions::Contains(TypeId systemType) const noexcept
    {
        for (const Contribution& c : m_contributions)
        {
            if (c.systemType == systemType)
            {
                return true;
            }
        }
        return false;
    }

    void SceneModuleContributions::Add(const Contribution& contribution)
    {
        if (contribution.systemType == 0 || contribution.install == nullptr ||
            Contains(contribution.systemType))
        {
            return;
        }
        m_contributions.PushBack(contribution);
        if (contribution.registerReflection != nullptr)
        {
            contribution.registerReflection();
        }
        // Scenes already alive get the manager now (project-open ordering, hot reload), and
        // the owner resolves any preserved records of its type into it.
        struct LiveInstall
        {
            Contribution contribution;
            LiveInstallHook hook;
            void* hookContext;
        } live{contribution, m_liveInstallHook, m_liveInstallContext};
        ForEachLiveScene(
            [](void* ctx, Scene& scene)
            {
                LiveInstall* li = static_cast<LiveInstall*>(ctx);
                li->contribution.install(scene);
                if (li->hook != nullptr)
                {
                    li->hook(li->hookContext, scene);
                }
            },
            &live);
        if (m_observer != nullptr)
        {
            m_observer(m_observerContext, contribution.systemType);
        }
    }

    void SceneModuleContributions::Remove(TypeId systemType)
    {
        for (usize i = 0; i < m_contributions.Size(); ++i)
        {
            if (m_contributions[i].systemType == systemType)
            {
                TypeId key = systemType;
                ForEachLiveScene([](void* ctx, Scene& scene)
                                 { (void)scene.RemoveSystem(*static_cast<TypeId*>(ctx)); },
                                 &key);
                m_contributions.RemoveAt(i);
                return;
            }
        }
    }

    void SceneModuleContributions::InstallAll(Scene& scene) const
    {
        for (const Contribution& c : m_contributions)
        {
            c.install(scene);
        }
    }

    void SceneModuleContributions::RegisterAllReflection() const
    {
        for (const Contribution& c : m_contributions)
        {
            if (c.registerReflection != nullptr)
            {
                c.registerReflection();
            }
        }
    }

    bool Scene::RemoveSystem(TypeId systemType)
    {
        SceneSystem* const* found = m_systemsByType.Find(systemType);
        if (found == nullptr)
        {
            return false;
        }
        SceneSystem* system = *found;
        m_systemsByType.Remove(systemType);
        for (usize i = 0; i < m_leavingManagers.Size(); ++i)
        {
            if (m_leavingManagers[i] == system->AsComponentManager())
            {
                m_leavingManagers.RemoveAt(i); // its components go with it
                break;
            }
        }
        for (usize i = 0; i < m_sortedSystems.Size(); ++i)
        {
            if (m_sortedSystems[i] == system)
            {
                m_sortedSystems.RemoveAt(i);
                break;
            }
        }
        for (usize i = 0; i < m_systems.Size(); ++i)
        {
            if (m_systems[i].Get() == system)
            {
                m_systems.RemoveAt(i); // the UniquePtr destroys it (a manager frees its pool)
                break;
            }
        }
        return true;
    }

    ComponentManagerBase* Scene::FindManagerBySerializationId(StringView typeId)
    {
        for (SceneSystem* s : m_sortedSystems)
        {
            if (ComponentManagerBase* m = s->AsComponentManager())
            {
                if (m->IsSerializable() && m->SerializationTypeId() == typeId)
                {
                    return m;
                }
            }
        }
        return nullptr;
    }

    namespace
    {
        // Inline resolve context for a component ref; fits Variant's 24-byte inline storage. The
        // manager pointer is scene-owned and pool-stable; the component itself is never cached here
        // (the sparse-set pool swap-removes), only re-looked-up per access.
        struct ComponentRefCtx
        {
            Scene* scene;
            EntityHandle entity;
            ComponentManagerBase* manager;
        };

        // The resolver a resolve-mode Variant calls each deref: the current component address, or
        // null (the scene gone, the component absent or the entity stale; the manager's generation
        // check handles staleness).
        void* ResolveComponent(const Variant& value, ResolveFor intent)
        {
            const auto* ctx = static_cast<const ComponentRefCtx*>(value.ResolveContext());
            if (AnchoredScene(value) == nullptr)
            {
                return nullptr; // its scene (and the manager with it) is gone: a handle kept over a level load
            }
            if (ctx->manager == nullptr)
            {
                return nullptr;
            }
            // A write through the handle (a script's property set) takes the write form, so a
            // manager that marks sees it.
            return (intent == ResolveFor::Write ? ctx->manager->EditComponentInstance(ctx->entity)
                                                : ctx->manager->GetComponentInstance(ctx->entity))
                .Pointer();
        }
    }

    Variant Scene::MakeComponentRef(EntityHandle entity, const TypeInfo& componentType)
    {
        ComponentManagerBase* manager = FindManagerByComponentType(componentType);
        if (manager == nullptr)
        {
            return Variant{};
        }
        return Variant::Resolving(&componentType, &ResolveComponent,
                                  ComponentRefCtx{this, entity, manager}, m_life.Get());
    }

    bool ReadComponentRef(const Variant& handle, Scene*& scene, EntityHandle& entity) noexcept
    {
        if (handle.Resolver() != &ResolveComponent)
            return false;
        const auto* ctx = static_cast<const ComponentRefCtx*>(handle.ResolveContext());
        scene = AnchoredScene(handle);
        entity = ctx->entity;
        return true;
    }

    void Scene::SetFixedTiming(f32 step, u32 maxSteps) noexcept
    {
        m_stepper.step = step;
        m_stepper.maxSteps = maxSteps;
    }

    u32 Scene::AdvanceTime(f32 scaledDelta)
    {
        const u32 steps = m_stepper.Advance(scaledDelta);
        ++m_framesSinceFixedStep;
        // The fixed step walks the scene as Update does: what it destroys waits for the end.
        const bool outermost = !m_isUpdating;
        m_isUpdating = true;
        for (u32 i = 0; i < steps; ++i)
        {
            // Which step of the frame this is, for what reads once-a-frame edges (actions).
            const FixedStepFrame frame{i, m_framesSinceFixedStep};
            const FixedStepScope scope(frame);
            FixedUpdate(m_stepper.step);
        }
        if (steps > 0)
        {
            m_framesSinceFixedStep = 0;
        }
        m_fixedAlpha = m_stepper.Alpha();
        if (outermost)
        {
            m_isUpdating = false;
            ProcessPendingDestroys();
        }
        return steps;
    }

    void Scene::Start()
    {
        if (m_started)
        {
            return;
        }
        // Turn authored locals into world matrices before systems hear OnSceneStarted: world
        // matrices are Identity until the first update, and start callbacks that sample
        // them (physics body building, spawn points) must see the authored layout.
        UpdateTransforms();
        m_started = true;
        m_simulationEnabled = true;
        for (SceneSystem* s : m_sortedSystems)
        {
            s->OnSceneStarted();
        }
    }

    void Scene::Stop()
    {
        if (!m_started)
        {
            return;
        }
        for (SceneSystem* s : m_sortedSystems)
        {
            s->OnSceneStopped();
        }
        m_started = false;
    }

    void Scene::Update(f32 deltaTime)
    {
        PROFILE_SCOPE("Scene.Update");
        m_isUpdating = true;
        InitializePendingComponents(); // ScenePhase::Initialize
        RunPhase(ScenePhase::PreUpdate, deltaTime);
        RunPhase(ScenePhase::Update, deltaTime);
        RunPhase(ScenePhase::AsyncUpdate, deltaTime);
        RunPhase(ScenePhase::PostUpdate, deltaTime);
        // The scene does not drain any event bus: only the owning run scope does (an ApplicationRun,
        // an editor page, a test fixture). Scene has no bus of its own.
        UpdateTransforms(); // ScenePhase::TransformUpdate (internal)
        RunPhase(ScenePhase::PostTransform, deltaTime);
        m_isUpdating = false;
        PROFILE_SCOPE("Scene.Cleanup");
        ProcessPendingDestroys(); // ScenePhase::Cleanup
    }

    void Scene::FixedUpdate(f32 fixedDeltaTime)
    {
        for (SceneSystem* s : m_sortedSystems)
        {
            if (s->IsSimulationOnly() && !m_simulationEnabled)
            {
                continue;
            }
            s->OnFixedUpdate(fixedDeltaTime);
        }
    }

    void Scene::InitializePendingComponents()
    {
        for (SceneSystem* s : m_sortedSystems)
        {
            if (ComponentManagerBase* mgr = s->AsComponentManager())
            {
                mgr->InitializePendingComponents();
            }
        }
    }

    EntityHandle Scene::CreateEntityInternal(const Guid& id, StringView name)
    {
        u32 index;
        if (!m_freeList.IsEmpty())
        {
            index = m_freeList.Back();
            m_freeList.PopBack();
        }
        else
        {
            index = static_cast<u32>(m_entities.Size());
            m_entities.PushBack(EntitySlot{});
            m_transforms.PushBack(TransformData{});
        }

        EntitySlot& slot = m_entities[index];
        ++slot.generation;
        slot.alive = true;
        slot.active = true;
        slot.effectiveActive = true; // created as an active root (no ancestors yet)
        slot.persistentId = id;
        slot.name = name.IsEmpty() ? String{} : String(name);

        m_transforms[index] = TransformData{}; // identity local, no links, not dirty

        ++m_aliveCount;
        ++m_revision;

        const EntityHandle handle{index, slot.generation};
        m_idMap.InsertOrAssign(id, handle);
        AppendToList(handle, m_firstRoot, m_lastRoot); // new entities start as roots
        return handle;
    }

    void Scene::DestroyEntityImmediate(EntityHandle entity)
    {
        if (!IsValid(entity))
        {
            return; // gone already (a destroy queued twice)
        }
        const u32 index = entity.index;

        DestroyChildren(index);
        RemoveFromParent(entity);
        for (SceneSystem* s : m_sortedSystems)
        {
            s->OnEntityDestroyed(entity);
        } // managers free components
        // Its own hooks ran while it was still valid, so one may have parented an entity under it.
        // That child goes with it, as one moved in during a child's destroy does; left linked, it
        // would name the freed slot as its parent and sit in no child list and among no roots.
        DestroyChildren(index);

        EntitySlot& slot = m_entities[index];
        m_idMap.Remove(slot.persistentId);
        slot.alive = false;
        slot.active = false;
        slot.name = String{};
        slot.persistentId = Guid{};
        m_freeList.PushBack(index);
        --m_aliveCount;
        ++m_revision;

        m_transforms[index] = TransformData{};
        m_movedLists.Unlist(index);
        m_activityLists.Unlist(index);
    }

    void Scene::MarkDirty(EntityHandle entity)
    {
        if (!entity.IsAssigned())
        {
            return;
        }
        TransformData& d = m_transforms[entity.index];
        if (d.dirty)
        {
            return;
        }
        d.dirty = true;
        EntityHandle child = d.firstChild;
        while (child.IsAssigned() && IsValid(child))
        {
            const EntityHandle next = m_transforms[child.index].nextSibling;
            MarkDirty(child);
            child = next;
        }
        // Down only: a parent is not moved by its child. Marking it too dirtied the parent's other
        // children and, up the chain, the whole tree, so one moved entity recomputed (and reported
        // as updated) everything under its root. UpdateTransforms starts from each dirty entity
        // whose parent is clean, so a dirty subtree needs nothing marked above it.
    }

    void Scene::ApplyWorldAsLocal(EntityHandle child, const Float4x4& childWorld)
    {
        const EntityHandle parent = m_transforms[child.index].parent;
        const Float4x4 localMat =
            parent.IsAssigned() ? childWorld * Inverse(ComposeWorldMatrix(parent)) : childWorld;
        SetLocalTransform(child, Transform::FromMatrix(localMat));
    }

    void Scene::DestroyChildren(u32 index)
    {
        // The first child is read again after each one goes: each unlinks itself, and a hook may
        // have moved a sibling (reparented it here or away), so a next sibling read before the
        // destroy could name an entity that is no longer there.
        for (EntityHandle child = m_transforms[index].firstChild; child.IsAssigned();
             child = m_transforms[index].firstChild)
        {
            if (!IsValid(child))
            {
                m_transforms[index].firstChild = EntityHandle::Invalid(); // a link to the dead: cut
                m_transforms[index].lastChild = EntityHandle::Invalid();
                break;
            }
            DestroyEntityImmediate(child);
        }
    }

    void Scene::UpdateTransformRecursive(u32 index, const Float4x4& parentWorld)
    {
        {
            TransformData& d = m_transforms[index];
            d.prevWorldMatrix = d.worldMatrix;
            d.worldMatrix = d.local.ToMatrix() * parentWorld;
            d.dirty = false;
            d.updatedThisFrame = true;
        }
        m_transformsUpdatedThisFrame.PushBack(index);
        if (m_movedLists.Any())
        {
            m_movedLists.Note(EntityHandle{index, m_entities[index].generation}, m_entities.Size());
        }

        const Float4x4 myWorld = m_transforms[index].worldMatrix;
        EntityHandle child = m_transforms[index].firstChild;
        while (child.IsAssigned() && IsValid(child))
        {
            const u32 ci = child.index;
            UpdateTransformRecursive(ci, myWorld);
            child = m_transforms[ci].nextSibling;
        }
    }

    void Scene::AppendToList(EntityHandle entity, EntityHandle& head, EntityHandle& tail)
    {
        TransformData& e = m_transforms[entity.index];
        e.nextSibling = EntityHandle::Invalid();
        e.prevSibling = tail;
        if (!head.IsAssigned())
        {
            head = entity;
            tail = entity;
            return;
        }
        m_transforms[tail.index].nextSibling = entity;
        tail = entity;
    }

    void Scene::RemoveFromParent(EntityHandle child)
    {
        TransformData& c = m_transforms[child.index];
        const EntityHandle parent = c.parent;
        const EntityHandle prev = c.prevSibling;
        const EntityHandle next = c.nextSibling;
        if (prev.IsAssigned())
        {
            m_transforms[prev.index].nextSibling = next;
        }
        if (next.IsAssigned())
        {
            m_transforms[next.index].prevSibling = prev;
        }
        if (parent.IsAssigned())
        {
            TransformData& p = m_transforms[parent.index];
            if (p.firstChild == child)
            {
                p.firstChild = next;
            }
            if (p.lastChild == child)
            {
                p.lastChild = prev;
            }
        }
        else
        {
            if (m_firstRoot == child)
            {
                m_firstRoot = next;
            }
            if (m_lastRoot == child)
            {
                m_lastRoot = prev;
            }
        }
        c.parent = EntityHandle::Invalid();
        c.nextSibling = EntityHandle::Invalid();
        c.prevSibling = EntityHandle::Invalid();
    }

    bool Scene::IsDescendantOf(EntityHandle entity, EntityHandle ancestor) const
    {
        EntityHandle cur = entity;
        while (cur.IsAssigned() && IsValid(cur))
        {
            if (cur == ancestor)
            {
                return true;
            }
            cur = m_transforms[cur.index].parent;
        }
        return false;
    }

#if BUILD_PROFILING
    namespace
    {
        // A scope name per phase the update runs, as the profiler takes a lasting string. Shipping
        // builds profile nothing, and PROFILE_SCOPE leaves its argument unread there.
        [[nodiscard]] const char* PhaseScopeName(ScenePhase phase) noexcept
        {
            switch (phase)
            {
            case ScenePhase::PreUpdate: return "Scene.Phase.PreUpdate";
            case ScenePhase::Update: return "Scene.Phase.Update";
            case ScenePhase::AsyncUpdate: return "Scene.Phase.AsyncUpdate";
            case ScenePhase::PostUpdate: return "Scene.Phase.PostUpdate";
            case ScenePhase::PostTransform: return "Scene.Phase.PostTransform";
            default: return "Scene.Phase";
            }
        }
    }
#endif

    void Scene::RunPhase(ScenePhase phase, f32 deltaTime)
    {
        PROFILE_SCOPE(PhaseScopeName(phase));
        for (SceneSystem* s : m_sortedSystems)
        {
            if (s->IsSimulationOnly() && !m_simulationEnabled)
            {
                continue;
            }
            s->OnUpdate(phase, deltaTime);
        }
    }

    void Scene::InsertSortedSystem(SceneSystem* system)
    {
        m_sortedSystems.PushBack(system);
        usize i = m_sortedSystems.Size() - 1;
        while (i > 0 && m_sortedSystems[i - 1]->UpdateOrder() > system->UpdateOrder())
        {
            m_sortedSystems[i] = m_sortedSystems[i - 1];
            m_sortedSystems[i - 1] = system;
            --i;
        }
    }

    void Scene::QueueRunFlush()
    {
        if (m_runFlushQueued || m_run == nullptr)
        {
            return;
        }
        m_runFlushQueued = true;
        m_run->Mutations().Enqueue(this,
                                   [this]()
                                   {
                                       m_runFlushQueued = false;
                                       ProcessPendingDestroys();
                                   });
    }

    bool Scene::RemoveComponent(ComponentManagerBase& manager, EntityHandle entity)
    {
        if (!manager.HasComponent(entity))
        {
            return false;
        }
        const bool runDefers = m_run != nullptr && m_run->Mutations().IsDeferring();
        if (!m_isUpdating && !runDefers)
        {
            manager.RemoveComponent(entity);
            return true;
        }
        (void)manager.MarkLeaving(entity);
        bool listed = false;
        for (ComponentManagerBase* m : m_leavingManagers)
        {
            listed = listed || m == &manager;
        }
        if (!listed)
        {
            m_leavingManagers.PushBack(&manager);
        }
        if (!m_isUpdating)
        {
            QueueRunFlush(); // the step's end flushes it otherwise
        }
        return true;
    }

    void Scene::ProcessPendingDestroys()
    {
        // A destroy's hooks (a behaviour's onDestroy) may destroy more: those queue behind, and
        // run in this same call, so no hook destroys under the walk of the subtree going. The
        // components marked leaving go first, each told as a removal tells it.
        const bool outermost = !m_isUpdating;
        m_isUpdating = true;
        while (!m_pendingDestroys.IsEmpty() || !m_leavingManagers.IsEmpty())
        {
            Array<ComponentManagerBase*> managers = Move(m_leavingManagers);
            m_leavingManagers = Array<ComponentManagerBase*>{};
            for (ComponentManagerBase* manager : managers)
            {
                manager->RemoveLeaving();
            }
            Array<EntityHandle> batch = Move(m_pendingDestroys);
            m_pendingDestroys = Array<EntityHandle>{};
            for (EntityHandle e : batch)
            {
                if (IsValid(e))
                {
                    DestroyEntityImmediate(e);
                }
            }
        }
        if (outermost)
        {
            m_isUpdating = false;
        }
    }

    REFLECT_VALUE(EntityRef, "rtti::scene")
    {
        builder.Property<&EntityRef::id>("id");
    }

    void RegisterEntityRefReflection()
    {
        static const bool once = []()
        {
            RttiRegisterValue_EntityRef();
            return true;
        }();
        (void)once;
    }
}
