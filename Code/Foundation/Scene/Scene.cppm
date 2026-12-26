// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Scene - the `:scene` partition.
///
/// Scene: an isolated world of entities with a transform hierarchy and per-scene
/// systems. Two parallel pools indexed by entity slot:
///   * the entity table: generation-guarded, free-list reuse, a map between persistent
///     Guids and handles, active/name state.
///   * the transform hierarchy: local TRS and a cached world matrix per entity, in a
///     doubly-linked parent/child/sibling tree with O(1) splice (head+tail+back
///     pointers), a dirty-flag cascade, and a two-pass UpdateTransforms that snapshots
///     the previous world matrix (for motion vectors) and recomputes only dirty
///     subtrees. Destruction is recursive (children first); a destroy triggered
///     during Update is deferred to the frame's Cleanup so iteration stays stable.

module;
#include "Core/Prelude.h"
#include "Core/Debug/Assert.h"
#include <type_traits>

export module foundation.scene:scene;

import foundation.core;
import :entity;
import :phase;
import :system;
import :component;
import foundation.messaging; // EventBus (its own leaf module)
import foundation.run;       // IRun: the run that owns this scene

using namespace foundation::core;
namespace core = foundation::core;
namespace messaging = foundation::messaging;

export namespace foundation::scene
{
    class Scene;

    /// The process's table of live scenes. A scene takes a slot as it is made and frees it as it
    /// goes; a WeakSceneRef names the slot and the generation it found there, so it reads null once
    /// that scene is gone, whatever holds the slot since. A fixed array, so a read takes no lock
    /// and nothing in it moves; taking and freeing lock, since scenes are made on cook workers too.
    class SceneTable
    {
    public:
        /// A place in the table. Generation 0 names no scene, so a zeroed one is empty.
        struct Slot
        {
            u32 index = 0;
            u32 generation = 0;
        };
        static constexpr u32 kCapacity = 4096; // scenes alive at once

        [[nodiscard]] static SceneTable& Get() noexcept;

        [[nodiscard]] Slot Take(Scene* scene) noexcept;
        void Free(Slot slot) noexcept;
        [[nodiscard]] Scene* Find(Slot slot) const noexcept
        {
            if (slot.generation == 0 || slot.index >= kCapacity)
            {
                return nullptr;
            }
            const Entry& entry = m_entries[slot.index];
            return entry.generation.load(MemoryOrder::Acquire) == slot.generation
                       ? entry.scene.load(MemoryOrder::Acquire)
                       : nullptr;
        }
        [[nodiscard]] u32 LiveCount() const noexcept;

    private:
        static constexpr u32 kNoFree = 0xFFFFFFFFu;
        struct Entry
        {
            Atomic<Scene*> scene{nullptr};
            Atomic<u32> generation{1};
            u32 nextFree = kNoFree;
        };
        Entry m_entries[kCapacity];
        mutable Mutex m_lock;
        u32 m_used = 0;         // entries ever taken; the ones past it are fresh
        u32 m_freeHead = kNoFree;
        u32 m_live = 0;
    };

    /// A scene's identity as a value: what a render view, an overlay view and an input binding
    /// compare to tell scenes apart, never reaching the scene. The scene's serial (Scene::Serial),
    /// which no other scene in the process has had, so a key kept past its scene matches no scene
    /// made since, where an address could have been reused. The zero key names no scene.
    struct SceneKey
    {
        u64 serial = 0;

        [[nodiscard]] bool IsAssigned() const noexcept { return serial != 0; }
        [[nodiscard]] bool operator==(const SceneKey&) const noexcept = default;
    };

    /// Whether a scene still exists, for a re-resolving handle over its state (a component's,
    /// anchored on it): the scene clears it as it is destroyed.
    class SceneLife final : public RefCounted
    {
    public:
        explicit SceneLife(Scene* scene) noexcept : m_scene(scene) {}
        [[nodiscard]] Scene* Get() const noexcept { return m_scene; }

    private:
        friend class Scene;
        Scene* m_scene;
    };

    /// Something that happened to one entity, told to whatever listens on its scene (the entity's
    /// behaviors): a contact, an animation ending. `name` is the event's ("contactBegin",
    /// "animationFinished") and `args` its values in order; an entity among them (a contact's other
    /// side) is an EntityHandle, which a listener turns into its own kind of entity. Borrowed for the
    /// post's length only.
    struct EntityEvent
    {
        EntityHandle target;
        StringView name;
        Span<const Variant> args;
    };

    /// Listens to a scene's entity events (Scene::AddEntityEventSink). A domain posts to the scene
    /// and knows nothing of who listens, so physics and animation need no behavior layer.
    class IEntityEventSink
    {
    public:
        virtual ~IEntityEventSink() = default;
        /// Called during the post. Enqueue only: never call into a behavior from here, since the
        /// poster may be mid-step (physics) and a behavior's call may change the scene under it.
        virtual void OnEntityEvent(Scene& scene, const EntityEvent& event) = 0;
    };

    class Scene
    {
    public:
        // The allocator (required; the owner decides, and SceneManager threads its own) is
        // the per-scene authority every scene system builds on (Allocator() below).
        explicit Scene(IAllocator& allocator, StringView name = {})
            : m_allocator(&allocator), m_name(name, allocator), m_life(MakeRef<SceneLife>(allocator, this)),
              m_tableSlot(SceneTable::Get().Take(this))
        {
        }

        ~Scene();
        Scene(const Scene&) = delete;
        Scene& operator=(const Scene&) = delete;

        // The scene's allocator authority: scene systems thread this one (usually wrapped
        // in a per-system TaggedAllocator) instead of reaching for the ambient default.
        [[nodiscard]] IAllocator& Allocator() const noexcept { return *m_allocator; }

        [[nodiscard]] StringView Name() const noexcept { return m_name.AsView(); }
        void SetName(StringView name) { m_name = String(name); }

        // The ids CreateEntity mints come from a generator seeded from the OS's entropy, so they
        // differ from scene to scene and run to run. This makes them the same sequence every time
        // for `seed`: a test pinning ids, a replay, a level generated from a seed.
        void SeedIds(u64 seed) noexcept { m_rng = Random(seed); }

        // This scene instance, unique for the process (never reused, unlike its address): what
        // tells the renderer a view now shows another scene, so a pass that eases from last
        // frame (auto exposure) starts over instead of carrying the old scene's state in.
        [[nodiscard]] u64 Serial() const noexcept { return m_serial; }
        /// The serial as a SceneKey, for what tells scenes apart without holding one.
        [[nodiscard]] SceneKey Key() const noexcept { return SceneKey{m_serial}; }
        /// Whether this scene still exists, for a re-resolving handle anchored on it.
        [[nodiscard]] const RefPtr<SceneLife>& Life() const noexcept { return m_life; }
        /// Its place in the table of live scenes, which a WeakSceneRef names.
        [[nodiscard]] SceneTable::Slot TableSlot() const noexcept { return m_tableSlot; }

        [[nodiscard]] u32 EntityCount() const noexcept { return m_aliveCount; }

        // ---- entity lifecycle ----

        // Creates an entity with a fresh random Guid; starts as a root, active, identity transform.
        EntityHandle CreateEntity(StringView name = {});
        // A fresh entity id no entity of the scene has, from the scene's generator: for what will
        // be an entity when the scene next loads (a prefab instance's root a writer gave no id).
        [[nodiscard]] Guid NewEntityId();
        // Creates an entity with a specific Guid (used when loading a scene from disk).
        EntityHandle CreateEntity(const Guid& id, StringView name = {});

        // Destroys an entity and its whole subtree. No-op if the handle is stale. Asked for while
        // the scene steps (Update, the fixed step, a destroy hook) or while its run defers
        // (RunMutations: a script runs somewhere), it waits for the end of that step or the run's
        // flush, so nothing walking the scene sees it go; IsValid stays true until then.
        void DestroyEntity(EntityHandle entity);

        // Takes `entity`'s component out of `manager`; whether it had one. Asked while the scene
        // steps or its run defers, the component is gone at once to every lookup (Has, Get,
        // ForEach, a script's `of`), and leaves the pool, its hook told, at the end of that step
        // or the run's flush, so nothing walking the pool sees it move; otherwise it leaves now.
        bool RemoveComponent(ComponentManagerBase& manager, EntityHandle entity);

        [[nodiscard]] bool IsValid(EntityHandle entity) const noexcept;

        [[nodiscard]] Guid GetEntityId(EntityHandle entity) const;
        [[nodiscard]] EntityHandle FindEntity(const Guid& id);

        [[nodiscard]] StringView GetEntityName(EntityHandle entity) const;
        void SetEntityName(EntityHandle entity, StringView name);

        [[nodiscard]] bool IsActive(EntityHandle entity) const noexcept;
        void SetActive(EntityHandle entity, bool active);
        /// Effective active state: this entity's own flag and every ancestor's own flag.
        /// O(1): the bit is cached on the slot and recomputed by subtree walk at the only
        /// points that can change it (SetActive, reparent, creation). All runtime gating
        /// (render extraction and every simulation system) reads this, never IsActive:
        /// deactivating a parent must disable the whole subtree without touching the
        /// children's own flags.
        [[nodiscard]] bool IsEffectivelyActive(EntityHandle entity) const noexcept;

        template <typename Fn>
        void ForEachEntity(Fn&& fn) const
        {
            for (u32 i = 0; i < m_entities.Size(); ++i)
            {
                if (m_entities[i].alive)
                {
                    fn(EntityHandle{i, m_entities[i].generation});
                }
            }
        }

        [[nodiscard]] u64 Revision() const noexcept { return m_revision; }

        // ---- prefab instances (runtime-only bookkeeping; scene.resource drives it) ----
        //
        // One state record per spawned prefab instance. `sourceIds[i]` is the member's guid in
        // the prefab payload (the stable delta key), `liveIds[i]` its guid in this scene.
        // Baselines capture the template state as of spawn (per-member local transform and
        // per-component serialized blob); the scene serializer diffs live state against them at
        // save time, so overrides are derived: nothing tracks edits, and undo/redo can never
        // desynchronize the override set. Never serialized as-is: the scene serializer persists
        // instances as a ref plus deltas (or expanded, for snapshots) and rebuilds this state on load.
        struct PrefabComponentBaseline
        {
            Guid sourceEntity;
            String typeId;  // the owning manager's SerializationTypeId
            Array<u8> blob; // binary WriteComponent capture at spawn
        };
        struct PendingPrefabComponentOp
        {
            Guid sourceEntity;
            String typeId;
            u8 op = 0;      // 0 = modify, 1 = add, 2 = remove (blob empty)
            Array<u8> blob; // binary component payload for modify/add
            // The blob is the record's <data> element as text: read from a text scene while the
            // type had no manager (its plugin absent), so it waits verbatim for that manager.
            bool text = false;
        };
        struct PrefabInstanceState
        {
            Guid prefabId;         // the prefab asset/product instance guid
            Guid rootEntityId;     // live guid of the instance's root entity
            Array<Guid> sourceIds; // payload guids (parallel to liveIds)
            Array<Guid> liveIds;
            Array<Transform>
                baselineTransforms; // parallel to sourceIds (template local transforms)
            Array<PrefabComponentBaseline> componentBaselines;
            // Instance component ops whose manager was absent when the instance spawned (a
            // plugin's types): kept verbatim so the next save
            // re-emits them, and applied the moment the manager arrives.
            Array<PendingPrefabComponentOp> unresolvedComponentOps;

            // Nesting: an instance spawned by another instance's payload record links to its
            // owner; nestedRootSourceId is this instance's stable identity in the owner's
            // namespace (the payload record's root id), and rebuilds match on it. Nil = top-level.
            Guid ownerRootEntityId{};
            Guid nestedRootSourceId{};
            // Top-level only, transient (recomputed at spawn): every prefab id this instance's
            // payload consumed (own and nested records); template edits to any of them rebuild
            // this instance through its owner payload.
            Array<Guid> referencedPrefabIds;
        };

        void AddPrefabInstance(UniquePtr<PrefabInstanceState> state);

        [[nodiscard]] PrefabInstanceState* FindPrefabInstanceByRoot(const Guid& rootEntityId);

        /// Removes the state whose root is `rootEntityId` (the entities are the caller's business).
        void RemovePrefabInstance(const Guid& rootEntityId);

        /// Visits every instance whose root still resolves; states whose root entity was
        /// destroyed are pruned lazily here (no destroy-hook bookkeeping).
        template <typename Fn>
        void ForEachPrefabInstance(Fn&& fn)
        {
            usize w = 0;
            for (usize i = 0; i < m_prefabInstances.Size(); ++i)
            {
                if (!FindEntity(m_prefabInstances[i]->rootEntityId).IsAssigned())
                {
                    // Every state on this root is pruned too, so the root leaves the index.
                    m_prefabInstanceByRoot.Remove(m_prefabInstances[i]->rootEntityId);
                    continue;
                } // prune
                if (w != i)
                {
                    m_prefabInstances[w] =
                        static_cast<UniquePtr<PrefabInstanceState>&&>(m_prefabInstances[i]);
                }
                fn(*m_prefabInstances[w]);
                ++w;
            }
            m_prefabInstances.Resize(w);
        }

        [[nodiscard]] usize PrefabInstanceCount() const noexcept;

    private:
        // Drops `state` from the root index, pointing the root at the next state that shares
        // it, if any. `state` is still in m_prefabInstances when this is called.
        void UnindexPrefabInstance(const PrefabInstanceState& state);

    public:

        /// Drops all prefab-instance bookkeeping (snapshot restore repopulates from the stream).
        void ClearPrefabInstances()
        {
            m_prefabInstances.Clear();
            m_prefabInstanceByRoot.Clear();
        }

        // A prefab instance read from a scene stream, awaiting its payload: the scene serializer
        // can't resolve prefab assets itself (no DB access), so it parks descriptors here and
        // ResolveScenePrefabs (scene.resource) respawns them with a caller-supplied resolver,
        // the same two-phase shape as component resource Refs and ResolveSceneResources.
        struct PendingPrefabInstance
        {
            Guid prefabId;
            Guid parentEntityId; // nil = scene root
            Transform rootTransform;
            Array<Guid> sourceIds; // parallel member guid map
            Array<Guid> liveIds;
            Array<Guid> destroyedMembers;     // source ids the user deleted from the instance
            Array<Guid> overrideTransformIds; // source ids with transform overrides
            Array<Transform> overrideTransforms;
            Array<PendingPrefabComponentOp> componentOps;
            // Nesting: mirror of PrefabInstanceState's links (see there). rootLiveId is the
            // instance root's live id (in a payload record: the owner-namespace id nested scene
            // records match against).
            Guid rootLiveId{};
            Guid ownerRootEntityId{};
            Guid nestedRootSourceId{};
            // The sibling immediately after the root at capture time (nil = it was the last
            // child): spawn appends records after the plain members, then restores list order
            // from this link. Namespace follows the record's (owner template / live scene).
            Guid nextSiblingId{};
            // False = the root transform matched its baseline at capture: the scene never moved
            // this nested instance, so on respawn the owner template's placement wins (a moved
            // root is a scene override and re-applies). Top-level placements always apply.
            // Revert forces it false. Serialized with the record.
            bool applyPlacement = true;
        };

        void AddPendingPrefabInstance(UniquePtr<PendingPrefabInstance> pending);
        [[nodiscard]] Array<UniquePtr<PendingPrefabInstance>> TakePendingPrefabInstances();
        [[nodiscard]] usize PendingPrefabInstanceCount() const noexcept;
        /// Non-consuming walk of the parked pendings (transcode re-emits them verbatim so a
        /// load and save cycle without ResolveScenePrefabs stays lossless).
        void ForEachPendingPrefabInstance(const Function<void(PendingPrefabInstance&)>& fn);

        /// Parks a parent link a load could not make: `parent` is not in the scene yet (a member
        /// of a parked instance, there once the instance respawns).
        void AddPendingParent(const Guid& child, const Guid& parent);
        /// The parent a load parked for `child`, or the nil guid.
        [[nodiscard]] Guid PendingParent(const Guid& child) const;
        /// Makes every parked parent link whose two ends are now in the scene, and drops it. A
        /// link to a parent that never came back is dropped too: the child stays a root.
        void LinkPendingParents();

        // ---- transform hierarchy ----

        void SetLocalTransform(EntityHandle entity, const Transform& transform);
        [[nodiscard]] Transform GetLocalTransform(EntityHandle entity) const;
        void SetLocalPosition(EntityHandle entity, Float3 position);

        // World matrix: the one the most recent UpdateTransforms cached, or, for an entity moved
        // since (it or an ancestor), composed fresh up the local chain, so it is current mid-update.
        [[nodiscard]] Float4x4 GetWorldMatrix(EntityHandle entity) const;
        [[nodiscard]] Float4x4 GetPrevWorldMatrix(EntityHandle entity) const;
        // Translation row of the world matrix (row-vector convention).
        [[nodiscard]] Float3 GetWorldPosition(EntityHandle entity) const;
        // The rotation in the world: the entity's own turn and every ancestor's, scale aside, as
        // GetWorldPosition is its place. Identity for a dead entity or a degenerate (zero scale) one.
        [[nodiscard]] Quaternion GetWorldRotation(EntityHandle entity) const;
        // True iff the world matrix was recomputed in the most recent UpdateTransforms
        // (moved, reparented, or a dirty ancestor cascaded through it). Read in PostTransform.
        [[nodiscard]] bool IsTransformUpdatedThisFrame(EntityHandle entity) const;

        [[nodiscard]] EntityHandle GetParent(EntityHandle entity) const;
        /// First entity in the root sibling list (walk with GetNextSibling for list order, the
        /// order the hierarchy displays and serialization preserves).
        [[nodiscard]] EntityHandle GetFirstRoot() const noexcept { return m_firstRoot; }
        [[nodiscard]] EntityHandle GetFirstChild(EntityHandle entity) const;
        [[nodiscard]] EntityHandle GetNextSibling(EntityHandle entity) const;
        [[nodiscard]] EntityHandle FirstRoot() const noexcept { return m_firstRoot; }

        [[nodiscard]] u32 GetChildCount(EntityHandle entity) const;

        /// First alive entity with this exact name (names are not unique; first in slot
        /// order wins), invalid if none. Linear scan; prefer FindEntity(Guid) for identity.
        [[nodiscard]] EntityHandle FindEntityByName(StringView name) const;

        /// Direct child of `parent` (or a scene root when `parent` is invalid) with this
        /// name, in sibling order; invalid if none.
        [[nodiscard]] EntityHandle FindChildByName(EntityHandle parent, StringView name) const;

        /// Resolve a '/'-separated hierarchy path from the scene roots, e.g.
        /// "Player/Weapon/Muzzle". Empty/leading/trailing/double slashes are tolerated. Each
        /// segment matches a child name at that depth; invalid if any segment misses.
        [[nodiscard]] EntityHandle FindEntityByPath(StringView path) const;

        // Reparents `child` under `parent` (Invalid() = make a root). Rejects a reparent
        // that would form a cycle (parent is `child` or a descendant of it).
        void SetParent(EntityHandle child, EntityHandle parent);

        // World-preserving reparent (editor semantics: the entity stays put in the world; its local
        // transform is recomputed relative to the new parent via TRS decompose). World matrices are
        // composed fresh from the local chain, so this is correct even with dirty cached transforms.
        // No-op when the underlying move is refused (cycle etc.).
        void SetParent(EntityHandle child, EntityHandle parent, bool keepWorldTransform);

        void MoveBefore(EntityHandle child, EntityHandle sibling, bool keepWorldTransform);

        // Fresh world matrix composed up the parent chain (independent of the cached worldMatrix,
        // which is only current after UpdateTransforms).
        [[nodiscard]] Float4x4 ComposeWorldMatrix(EntityHandle entity) const;

        // Sibling ordering: moves `child` under `sibling`'s parent, immediately before `sibling`
        // (into the root list when `sibling` is a root). Same guards as SetParent: both must be
        // valid, and moving an entity below its own subtree (cycle) is refused. O(1).
        // SetParent(child, parent) is the companion "append at the end of parent" operation; it
        // re-appends even when the parent is unchanged, so it doubles as move-to-end.
        void MoveBefore(EntityHandle child, EntityHandle sibling);

        // Two-pass world-matrix update: clear last frame's "updated" flags and snapshot the
        // previous world matrix for entities that stopped moving, then recompute only the
        // dirty roots and their subtrees (depth-first, parent before child).
        void UpdateTransforms();

        // Entity indices whose world matrix was recomputed in the most recent UpdateTransforms.
        // Lifetime hazard: an index here may belong to an entity destroyed afterwards; gate
        // reads on IsValid(handle). Rewritten each UpdateTransforms.
        [[nodiscard]] Span<const u32> TransformsUpdatedThisFrame() const noexcept;

        // ---- change lists: moved, and activity ----
        //
        // A consumer that mirrors entities (a retained render scene, a spatial index) registers a
        // list once, and from then on every change of its kind appends the entity to it, once until
        // the consumer clears it: whatever calls UpdateTransforms or SetActive, and however many
        // pass before it reads. Entries are handles of the entity that changed: one destroyed
        // since reads as invalid (IsValid), never as the slot's next entity. A scene with no list of
        // a kind pays nothing for it.

        // A registered list; the invalid id names none.
        struct ChangeListId
        {
            static constexpr u32 kInvalid = ~0u;
            u32 value = kInvalid;
            [[nodiscard]] bool IsValid() const noexcept { return value != kInvalid; }
            bool operator==(const ChangeListId&) const noexcept = default;
        };

        // Moved: every world-matrix recompute.
        [[nodiscard]] ChangeListId AddMovedList();
        void RemoveMovedList(ChangeListId list);
        [[nodiscard]] Span<const EntityHandle> Moved(ChangeListId list) const noexcept;
        void ClearMoved(ChangeListId list);

        // Activity: every entity whose effective activity flips (IsEffectivelyActive), whether its
        // own flag changed, an ancestor's did, or a reparent put it under an inactive parent or out
        // from under one. OnEntityActiveChanged tells only the entity whose own flag changed.
        [[nodiscard]] ChangeListId AddActivityList();
        void RemoveActivityList(ChangeListId list);
        [[nodiscard]] Span<const EntityHandle> ActivityChanged(ChangeListId list) const noexcept;
        void ClearActivityChanged(ChangeListId list);

        // ---- per-scene systems ----

        // Constructs and adds a system of type T (one per type); the Scene owns it. Returns a
        // borrowed pointer. Runs OnSceneCreate immediately.
        template <typename T, typename... Args>
        T* AddSystem(Args&&... args)
        {
            static_assert(std::is_base_of_v<SceneSystem, T>, "T must derive from SceneSystem");
            T* system = m_allocator->New<T>(Forward<Args>(args)...);
            m_systems.PushBack(
                UniquePtr<SceneSystem>(static_cast<SceneSystem*>(system), *m_allocator));
            m_systemsByType.InsertOrAssign(TypeOf<T>().id, static_cast<SceneSystem*>(system));
            InsertSortedSystem(static_cast<SceneSystem*>(system));
            system->OnSceneCreate(*this);
            return system;
        }

        template <typename T>
        [[nodiscard]] T* GetSystem() noexcept
        {
            SceneSystem* const* found = m_systemsByType.Find(TypeOf<T>().id);
            return (found != nullptr) ? static_cast<T*>(*found) : nullptr;
        }
        template <typename T>
        [[nodiscard]] bool HasSystem() const noexcept
        {
            return m_systemsByType.Contains(TypeOf<T>().id);
        }

        // Visits every component manager (systems that are managers), in UpdateOrder.
        template <typename Fn>
        void ForEachManager(Fn&& fn)
        {
            for (SceneSystem* s : m_sortedSystems)
            {
                if (ComponentManagerBase* m = s->AsComponentManager())
                {
                    fn(*m);
                }
            }
        }
        // Visits every system (managers and plain systems), in UpdateOrder. The editor's
        // scene-settings inspector and SerializeScene walk systems with settings blocks.
        template <typename Fn>
        void ForEachSystem(Fn&& fn)
        {
            for (SceneSystem* s : m_sortedSystems)
            {
                fn(*s);
            }
        }
        // The serializable manager with this on-disk type id, or null (used on scene load
        // to route a component record to its pool).
        [[nodiscard]] ComponentManagerBase* FindManagerBySerializationId(StringView typeId);

        // Removes (and destroys) the system registered under `systemType`; a manager's pool
        // dies with it. Hot reload uses this: a plugin-contributed manager leaves live scenes
        // before its module's registrations reverse, while the code that built it is still
        // mapped. No-op when absent. Returns whether removed.
        bool RemoveSystem(TypeId systemType);

        // ---- unresolved components ----
        // A component record whose manager was not present at load (its plugin did not
        // load, or has not loaded yet). Kept verbatim so a save writes it back untouched,
        // never dropped, and resolved into a real component the moment its manager
        // arrives (Scene.Resource's ResolveUnresolvedComponents). `text` says which
        // serializer captured `payload` (the XML element children or the binary blob);
        // it is written back through the same encoding only.
        struct UnresolvedComponent
        {
            Guid owner;
            String typeId; // the manager's SerializationTypeId
            Array<u8> payload;
            bool text = false;
        };
        void AddUnresolvedComponent(UnresolvedComponent record)
        {
            m_unresolvedComponents.PushBack(Move(record));
        }
        [[nodiscard]] const Array<UnresolvedComponent>& UnresolvedComponents() const noexcept
        {
            return m_unresolvedComponents;
        }
        // Moves out every record for `typeId` (the resolve path takes ownership).
        void TakeUnresolvedComponents(StringView typeId, Array<UnresolvedComponent>& out)
        {
            for (usize i = m_unresolvedComponents.Size(); i-- > 0;)
            {
                if (m_unresolvedComponents[i].typeId.AsView() == typeId)
                {
                    out.PushBack(Move(m_unresolvedComponents[i]));
                    m_unresolvedComponents.RemoveAt(i);
                }
            }
        }
        void ClearUnresolvedComponents() { m_unresolvedComponents.Clear(); }

        // Same for a scene system's settings block (managers and plain systems alike carry
        // one via SettingsType/SettingsId): preserved verbatim while the system is absent,
        // replayed into it when its plugin arrives.
        struct UnresolvedSettings
        {
            String systemId; // the system's SettingsId
            Array<u8> payload;
            bool text = false;
        };
        void AddUnresolvedSettings(UnresolvedSettings record)
        {
            m_unresolvedSettings.PushBack(Move(record));
        }
        [[nodiscard]] const Array<UnresolvedSettings>& UnresolvedSettingsRecords() const noexcept
        {
            return m_unresolvedSettings;
        }
        bool TakeUnresolvedSettings(StringView systemId, UnresolvedSettings& out)
        {
            for (usize i = 0; i < m_unresolvedSettings.Size(); ++i)
            {
                if (m_unresolvedSettings[i].systemId.AsView() == systemId)
                {
                    out = Move(m_unresolvedSettings[i]);
                    m_unresolvedSettings.RemoveAt(i);
                    return true;
                }
            }
            return false;
        }
        void ClearUnresolvedSettings() { m_unresolvedSettings.Clear(); }

        // The component manager whose component type is `componentType`, or null. This is the
        // scene-side resolve for `entity.get(Type)`: callers hold {scene, entity, manager} and
        // re-resolve the live component via manager->GetComponentInstance(entity) on every access,
        // never a stashed component pointer (the sparse-set pool swap-removes, so an address can
        // move or even point at a different entity's component). The manager pointer itself is
        // scene-owned and stable for the scene's lifetime, so this lookup runs once per get().
        [[nodiscard]] ComponentManagerBase* FindManagerByComponentType(const TypeInfo& componentType)
        {
            ComponentManagerBase* found = nullptr;
            ForEachManager(
                [&](ComponentManagerBase& m)
                {
                    // Id compare, not pointer: the caller's TypeInfo may be another shared
                    // library's copy.
                    if (found == nullptr && m.ComponentType() != nullptr &&
                        m.ComponentType()->id == componentType.id)
                    {
                        found = &m;
                    }
                });
            return found;
        }

        // The component manager whose component type's reflected name is `name`, or null: for data
        // that names a component as text (an animation track's target).
        [[nodiscard]] ComponentManagerBase* FindManagerByComponentName(StringView name)
        {
            ComponentManagerBase* found = nullptr;
            ForEachManager(
                [&](ComponentManagerBase& m)
                {
                    if (found == nullptr && m.ComponentType() != nullptr && m.ComponentType()->name != nullptr &&
                        StringView(reinterpret_cast<const utf8char*>(m.ComponentType()->name)) == name)
                    {
                        found = &m;
                    }
                });
            return found;
        }

        // The system whose settings block has the id `id` (`environment`), or null: for data that
        // names a scene's settings as text (an animation track's target).
        [[nodiscard]] SceneSystem* FindSystemBySettingsId(StringView id)
        {
            for (SceneSystem* s : m_sortedSystems)
            {
                if (s->SettingsType() != nullptr && s->SettingsId() == id)
                {
                    return s;
                }
            }
            return nullptr;
        }

        // The re-resolving component handle for `entity.get(Type)`: a resolve-mode Variant that
        // recomputes the live component address on every access (FindManagerByComponentType, then
        // GetComponentInstance per deref). Empty when no manager handles `componentType`. A dead
        // entity or removed component resolves to null, so a script get/set/call over it is a clean
        // no-op, never a stale or cross-entity pointer. Defined in SceneImpl.cpp.
        [[nodiscard]] Variant MakeComponentRef(EntityHandle entity, const TypeInfo& componentType);

        // ---- entity events ----
        /// Adds a listener for this scene's entity events (borrowed; remove it before it goes). Not
        /// during a post.
        void AddEntityEventSink(IEntityEventSink& sink)
        {
            DIAGNOSTIC_ASSERT(!m_postingEntityEvent && "an entity event sink added during a post");
            for (IEntityEventSink* existing : m_entityEventSinks)
                if (existing == &sink)
                    return;
            m_entityEventSinks.PushBack(&sink);
        }
        void RemoveEntityEventSink(IEntityEventSink& sink)
        {
            DIAGNOSTIC_ASSERT(!m_postingEntityEvent && "an entity event sink removed during a post");
            for (usize i = 0; i < m_entityEventSinks.Size(); ++i)
                if (m_entityEventSinks[i] == &sink)
                {
                    m_entityEventSinks.RemoveAt(i);
                    return;
                }
        }
        /// Whether anything listens: a poster with nothing to tell builds no event.
        [[nodiscard]] bool WantsEntityEvents() const noexcept { return !m_entityEventSinks.IsEmpty(); }
        /// Tells every sink, at once and in the order they were added. The scene stores nothing; each
        /// sink keeps its own queue and delivers at its own safe point.
        void PostEntityEvent(const EntityEvent& event)
        {
            // A sink only takes the event in (it queues it); one that posted again would clear the
            // flag under the outer post, and the asserts on adding and removing sinks would miss it.
            DIAGNOSTIC_ASSERT(!m_postingEntityEvent && "an entity event posted from a sink");
            m_postingEntityEvent = true;
            for (IEntityEventSink* sink : m_entityEventSinks)
                sink->OnEntityEvent(*this, event);
            m_postingEntityEvent = false;
        }

        // ---- events ----
        /// This scene's event bus: its run's (IRun::Events()), so `scene.events.emit` and the run
        /// bus are one object. A scene has no bus of its own and never drains it; its run does.
        /// C++ systems Publish/Subscribe directly; script reaches it through a bridge. The run is
        /// set before assembly, so systems binding at OnSceneCreate see the bus their emits land
        /// on. Null on a scene outside every run (headless scratch: transcode, validate), which
        /// never emits; script handles no-op safely on null, native emitters treat null as a
        /// contract violation.
        [[nodiscard]] messaging::EventBus* Events() noexcept { return m_run != nullptr ? &m_run->Events() : nullptr; }

        // The run that owns this scene: its bus is the scene's, and run-scoped systems group the
        // scene by it (its audio nests under the run's), so the run's stop, pause and mute reach
        // it. Null = outside every run (a tool's scratch scene, a test's).
        [[nodiscard]] foundation::run::IRun* Run() const noexcept { return m_run; }
        void SetRun(foundation::run::IRun* run) noexcept
        {
            if (m_run != nullptr && m_run != run)
                m_run->Mutations().Cancel(this);
            m_runFlushQueued = false;
            m_run = run;
        }

        // ---- play / edit state ----

        [[nodiscard]] bool IsStarted() const noexcept { return m_started; }
        [[nodiscard]] bool SimulationEnabled() const noexcept { return m_simulationEnabled; }
        void SetSimulationEnabled(bool enabled) noexcept { m_simulationEnabled = enabled; }

        // ---- per-scene time (the scene is the simulatable unit) ----
        // Each scene owns its time scale and fixed-step accumulator, so pausing or slowing one
        // scene (the Game tab) never affects another (a Simulate page beside it). The
        // effective frame dt a scene sees is host dt x context TimeScale x scene TimeScale
        // (the SceneSubsystem applies the scene factor; the context factor is already in
        // the dt it receives).

        void SetTimeScale(f32 scale) noexcept { m_timeScale = scale < 0.0f ? 0.0f : scale; }
        [[nodiscard]] f32 TimeScale() const noexcept { return m_timeScale; }

        /// Fixed-lane configuration (step seconds and spiral-of-death clamp).
        void SetFixedTiming(f32 step, u32 maxSteps) noexcept;
        [[nodiscard]] u32 MaxFixedSteps() const noexcept { return m_stepper.maxSteps; }
        [[nodiscard]] f32 FixedTimeStep() const noexcept { return m_stepper.step; }
        /// Interpolation weight for fixed-rate consumers (physics pose smoothing);
        /// published by AdvanceTime after its steps.
        [[nodiscard]] f32 FixedAlpha() const noexcept { return m_fixedAlpha; }

        /// The frame drive (SceneSubsystem::BeginFrame): accumulates `scaledDelta` (already
        /// context- and scene-scaled), runs FixedUpdate for each whole step, publishes the
        /// leftover as FixedAlpha. Tests wanting exact-step control call FixedUpdate directly.
        u32 AdvanceTime(f32 scaledDelta);

        // Enters play mode: simulation on, notify systems. (Editor "stop" calls Stop.)
        void Start();
        void Stop();

        // ---- update loop ----

        // Runs one frame: initialize pending components, the gameplay phases, the transform
        // recompute, render/spatial extraction, then deferred destruction. Phases run in
        // ScenePhase order; within a phase, systems run in UpdateOrder. Simulation-only
        // systems are skipped while SimulationEnabled is false.
        void Update(f32 deltaTime);

        void FixedUpdate(f32 fixedDeltaTime);

        // Initializes components added since the last call (deferred init), across all managers.
        void InitializePendingComponents();

    protected:
        struct EntitySlot
        {
            u32 generation = 0;
            bool active = false;
            bool effectiveActive = false; // cached: active and all ancestors active
            bool alive = false;
            Guid persistentId;
            String name;
        };

        // Per-entity transform node: local TRS, cached world/prev-world matrices, and the
        // doubly-linked parent/child/sibling pointers (head+tail+back for O(1) splice).
        struct TransformData
        {
            Transform local;
            Float4x4 worldMatrix = Float4x4::Identity();
            Float4x4 prevWorldMatrix = Float4x4::Identity();
            EntityHandle parent = EntityHandle::Invalid();
            EntityHandle firstChild = EntityHandle::Invalid();
            EntityHandle lastChild = EntityHandle::Invalid();
            EntityHandle nextSibling = EntityHandle::Invalid();
            EntityHandle prevSibling = EntityHandle::Invalid();
            bool dirty = false;
            bool updatedThisFrame = false;
        };

        EntityHandle CreateEntityInternal(const Guid& id, StringView name);

        // Recompute the cached effectiveActive bit for `entity`'s whole subtree against its
        // current parent chain. A branch whose own flag is false is not descended into: its
        // descendants' cached values are already false regardless of anything above (the
        // inductive invariant that keeps the walk cheap).
        void RefreshEffectiveActive(EntityHandle entity);

        void DestroyEntityImmediate(EntityHandle entity);

        // Marks an entity dirty, cascading to its whole subtree and up to its ancestors
        // (UpdateTransforms only walks dirty *roots*, so a dirty child needs a dirty root).
        void MarkDirty(EntityHandle entity);

        // Rewrite `child`'s local transform so its world matrix equals `childWorld` under its
        // current parent (the keep-world half of a reparent). Row-vector: local = world * parent⁻¹.
        void ApplyWorldAsLocal(EntityHandle child, const Float4x4& childWorld);

        // Destroys every child of the entity at `index`, following the list as hooks change it.
        void DestroyChildren(u32 index);
        void UpdateTransformRecursive(u32 index, const Float4x4& parentWorld);

        // O(1) append to a (head, tail) sibling list; the tail pointer avoids an O(n) walk.
        void AppendToList(EntityHandle entity, EntityHandle& head, EntityHandle& tail);

        // O(1) splice-out using the back pointer (no walk to find the predecessor).
        void RemoveFromParent(EntityHandle child);

        // Whether `entity` is `ancestor` or somewhere below it (walks up from entity).
        [[nodiscard]] bool IsDescendantOf(EntityHandle entity, EntityHandle ancestor) const;

        // Runs one gameplay phase across systems in UpdateOrder, honoring sim gating.
        void RunPhase(ScenePhase phase, f32 deltaTime);

        // Insertion sort into m_sortedSystems, ascending by UpdateOrder (stable).
        void InsertSortedSystem(SceneSystem* system);

        // Destroys the entities queued meanwhile, and those their destroy hooks queue, until none
        // is left. Stale/duplicate entries are skipped by the IsValid guard.
        void ProcessPendingDestroys();
        // Asks the run to flush what waits here (ProcessPendingDestroys), once.
        void QueueRunFlush();

        [[nodiscard]] static u64 NextSerial() noexcept
        {
            static Atomic<u64> counter{0};
            return counter.fetch_add(1) + 1;
        }

        IAllocator* m_allocator;
        String m_name;
        u64 m_serial = NextSerial(); // see Serial()
        RefPtr<SceneLife> m_life;    // cleared as the scene goes (see Life())
        SceneTable::Slot m_tableSlot; // freed as the scene goes (see TableSlot())
        Array<EntitySlot> m_entities;        // entity pool (index = slot)
        Array<TransformData> m_transforms;   // parallel transform pool (same index)
        Array<u32> m_freeList;               // free slot indices for reuse
        HashMap<Guid, EntityHandle> m_idMap; // persistent Guid -> live handle
        Array<u32> m_transformsUpdatedThisFrame;
        // The registered lists of one kind of change.
        class EntityChangeLists
        {
        public:
            [[nodiscard]] ChangeListId Add();
            void Remove(ChangeListId list);
            [[nodiscard]] Span<const EntityHandle> Entries(ChangeListId list) const noexcept;
            void Clear(ChangeListId list);
            // Appends `entity` to every list that does not hold its index yet.
            void Note(EntityHandle entity, usize entityCount);
            // The index's next entity is a different one: it is listed afresh when it changes; a
            // handle already listed stays, and reads as invalid.
            void Unlist(u32 index);
            [[nodiscard]] bool Any() const noexcept { return m_inUse > 0; }

        private:
            struct List
            {
                Array<EntityHandle> entities;
                Array<bool> listed; // per entity index
                bool inUse = false;
            };
            [[nodiscard]] List* Find(ChangeListId list) noexcept;
            [[nodiscard]] const List* Find(ChangeListId list) const noexcept;
            Array<List> m_lists; // by ChangeListId; a removed one is reused
            u32 m_inUse = 0;
        };
        EntityChangeLists m_movedLists;
        EntityChangeLists m_activityLists;
        EntityHandle m_firstRoot = EntityHandle::Invalid();
        EntityHandle m_lastRoot = EntityHandle::Invalid();
        // Mints entity ids. Seeded from the OS's entropy, so two edits of one scene (two branches,
        // two people) never mint the same id for entities they each add, and a merge never puts
        // one id on two entities; SeedIds pins the sequence where it must repeat.
        Random m_rng = Random::FromSystemEntropy();
        // In the order instances were added, which is the order a scene saves them in.
        Array<UniquePtr<PrefabInstanceState>> m_prefabInstances;
        // Root guid -> its state, so a lookup per instance while a scene loads is not a scan
        // per instance. When two states share a root, it names the first, as a scan would.
        HashMap<Guid, PrefabInstanceState*> m_prefabInstanceByRoot;
        Array<UniquePtr<PendingPrefabInstance>> m_pendingPrefabs;
        // Child guid -> the parent guid a load could not link yet.
        HashMap<Guid, Guid> m_pendingParents;
        u32 m_aliveCount = 0;
        u64 m_revision = 0;

        // per-scene systems
        foundation::run::IRun* m_run = nullptr;     // the owning run (SetRun); null = none
        Array<IEntityEventSink*> m_entityEventSinks; // borrowed, in the order added
        bool m_postingEntityEvent = false;           // a post is calling the sinks
        Array<UniquePtr<SceneSystem>> m_systems;                // ownership
        HashMap<TypeId, SceneSystem*> m_systemsByType; // lookup by type (id: DLL-safe)
        Array<SceneSystem*> m_sortedSystems;                    // non-owning, UpdateOrder-sorted
        Array<UnresolvedComponent> m_unresolvedComponents;      // records awaiting their manager
        Array<UnresolvedSettings> m_unresolvedSettings;         // settings awaiting their system
        Array<EntityHandle> m_pendingDestroys;
        Array<ComponentManagerBase*> m_leavingManagers; // managers with components marked leaving
        bool m_isUpdating = false;      // stepping (Update, the fixed step, a destroy's hooks)
        bool m_runFlushQueued = false;  // ProcessPendingDestroys waits in the run's mutations
        bool m_started = false;
        bool m_simulationEnabled = true;
        f32 m_timeScale = 1.0f;
        core::FixedStepper m_stepper;
        u64 m_framesSinceFixedStep = 0; // AdvanceTime calls since the last that stepped
        f32 m_fixedAlpha = 0.0f;
    };

    // The world-space box `entity` fills, as every system that measures entities
    // (ISceneEntityBounds) answers it, merged: a mesh and its collider give the box holding both.
    // False when no system has anything on the entity to measure.
    [[nodiscard]] inline bool EntityWorldBounds(Scene& scene, EntityHandle entity, core::AABB& out)
    {
        core::AABB merged = core::AABB::Empty();
        bool any = false;
        scene.ForEachSystem(
            [&](SceneSystem& system)
            {
                ISceneEntityBounds* measures = system.AsEntityBounds();
                core::AABB box;
                if (measures != nullptr && measures->EntityBounds(scene, entity, box) && box.IsValid())
                {
                    merged = any ? core::Merge(merged, box) : box;
                    any = true;
                }
            });
        if (any)
        {
            out = merged;
        }
        return any;
    }

    // The palette `mesh` is skinned with this frame, from the system that poses it
    // (ISkinningPaletteSource). False when none does: the mesh draws in its bind pose.
    [[nodiscard]] inline bool FindSkinningPalette(Scene& scene, EntityHandle mesh, SkinningPalette& out)
    {
        bool found = false;
        scene.ForEachSystem(
            [&](SceneSystem& system)
            {
                if (found)
                    return;
                if (ISkinningPaletteSource* source = system.AsSkinningPaletteSource())
                    found = source->SkinningPaletteOf(mesh, out) && out.current != nullptr && out.boneCount > 0;
            });
        return found;
    }

    // Every palette source's PosedVersion together: it changes when any mesh of the scene starts or
    // stops being posed, by any source, or a source comes or goes.
    [[nodiscard]] inline core::u64 SkinningPaletteVersion(Scene& scene)
    {
        core::u64 h = core::kFnv1a64OffsetBasis;
        scene.ForEachSystem(
            [&](SceneSystem& system)
            {
                if (ISkinningPaletteSource* source = system.AsSkinningPaletteSource())
                {
                    h = (h ^ static_cast<core::u64>(reinterpret_cast<core::usize>(source))) * core::kFnv1a64Prime;
                    h = (h ^ source->PosedVersion()) * core::kFnv1a64Prime;
                }
            });
        return h;
    }

    // The closest hit of a ray on the scene's drawn surfaces, as every system that answers rays
    // against what it draws (ISceneSurfaceQuery) finds it: along unit `direction` from `origin`
    // within `maxDistance`, on the entities `accept` takes (an empty function takes all). False
    // on a miss.
    [[nodiscard]] inline bool RaycastSurface(Scene& scene, core::Float3 origin, core::Float3 direction,
                                             core::f32 maxDistance,
                                             const core::Function<bool(EntityHandle)>& accept, SceneSurfaceHit& out)
    {
        bool any = false;
        core::f32 reach = maxDistance;
        scene.ForEachSystem(
            [&](SceneSystem& system)
            {
                ISceneSurfaceQuery* query = system.AsSurfaceQuery();
                SceneSurfaceHit hit;
                if (query != nullptr && query->RaycastSurface(scene, origin, direction, reach, accept, hit) &&
                    hit.distance <= reach)
                {
                    reach = hit.distance;
                    out = hit;
                    any = true;
                }
            });
        return any;
    }


    /// A scene held past a call (a script's handle: an entity, the scene, its domains), read
    /// through the table of live scenes each time: null once the scene is destroyed, so a handle
    /// kept across a level load does nothing rather than reach freed memory. Plain bytes (a slot
    /// and a generation), so what holds one copies as a value. Converts to and from Scene*, so it
    /// is used as the pointer was.
    class WeakSceneRef
    {
    public:
        WeakSceneRef() noexcept = default;
        WeakSceneRef(Scene* scene) noexcept // NOLINT(google-explicit-constructor): it stands where a Scene* did
            : m_slot(scene != nullptr ? scene->TableSlot() : SceneTable::Slot{})
        {
        }
        WeakSceneRef(std::nullptr_t) noexcept {} // NOLINT(google-explicit-constructor)

        [[nodiscard]] Scene* Get() const noexcept { return SceneTable::Get().Find(m_slot); }
        operator Scene*() const noexcept { return Get(); } // NOLINT(google-explicit-constructor)
        Scene* operator->() const noexcept { return Get(); }
        Scene& operator*() const noexcept { return *Get(); }

    private:
        SceneTable::Slot m_slot;
    };

    /// When `handle` is a component handle a scene made (Scene::MakeComponentRef): true, with its
    /// scene (null once that scene is gone) and its entity. False for any other value.
    [[nodiscard]] bool ReadComponentRef(const Variant& handle, Scene*& scene, EntityHandle& entity) noexcept;

    /// The scene a re-resolving handle over its state was anchored to (Variant::Resolving with the
    /// scene's Life() as the anchor), or null once that scene is gone: a resolver asks this before
    /// reading anything its context points into.
    [[nodiscard]] inline Scene* AnchoredScene(const Variant& handle) noexcept
    {
        const auto* life = static_cast<const SceneLife*>(handle.ResolveAnchor());
        return life != nullptr ? life->Get() : nullptr;
    }
} // namespace foundation::scene
