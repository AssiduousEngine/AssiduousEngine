// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Scene - the `:component` partition.
///
/// The value-pool component contract. A component is plain value data; the typed
/// ComponentManager<T> owns its storage, lifecycle, iteration, and serialization, and
/// is the only thing that touches the concrete type. Storage is a **sparse set**:
///   * m_dense  - a truly contiguous Array<T> (no holes), for cache-friendly ForEach /
///                Dense() iteration and direct GPU/system extraction.
///   * m_owners - the owning EntityHandle per dense slot (parallel to m_dense).
///   * m_sparse - entity index to dense index, for O(1) Has/Get/Remove by entity.
/// Removal is swap-with-last (keeps m_dense packed). Components are referenced by their
/// owning entity (the EntityHandle's generation is the staleness check), never by a
/// stashed pointer (the pools move). At most one component of type T per entity.
///
/// A specific manager that needs stable addresses or in-pool polymorphism can swap its
/// internal storage (e.g. to UniquePtr<T> slots) behind this same API with no consumer
/// impact.

module;
#include "Core/Prelude.h"
#include "Core/Debug/Assert.h"
#include "Core/Log/Log.h"

export module foundation.scene:component;

import foundation.core;
import foundation.resource;
import :entity;
import :system;

using namespace foundation::core;

export namespace foundation::scene
{

    // Non-generic interface a Scene uses to hold heterogeneous managers and route by type.
    class ComponentManagerBase : public SceneSystem
    {
    public:
        [[nodiscard]] ComponentManagerBase* AsComponentManager() noexcept override { return this; }

        [[nodiscard]] virtual bool HasComponent(EntityHandle entity) const = 0;
        virtual void RemoveComponent(EntityHandle entity) = 0;
        /// Marks `entity`'s component as leaving (Scene::RemoveComponent, while the scene steps):
        /// from now every lookup (Has, Get, ForEach) passes it by, while its storage stays where
        /// it is for whatever walks the pool; RemoveLeaving takes it out. False when it has none.
        virtual bool MarkLeaving(EntityHandle entity) = 0;
        /// Removes the components marked leaving, each told as RemoveComponent tells it.
        virtual void RemoveLeaving() = 0;
        virtual void InitializePendingComponents() {}
        [[nodiscard]] virtual u32 ComponentCount() const = 0;
        // Stable per-component-type id (for type -> manager routing on load).
        [[nodiscard]] virtual const TypeInfo* ComponentType() const = 0;
        // Owning entity of each stored component (parallel to the pool).
        [[nodiscard]] virtual Span<const EntityHandle> OwnerHandles() const noexcept = 0;

        // --- reflection access (tools such as the editor inspector edit components generically) ---
        // The entity's component as a typed reflection Instance (empty when absent), to read.
        // Reflection has no read-only Instance, so nothing stops a write through it: a caller that
        // writes asks EditComponentInstance, which a manager that marks writes sees.
        [[nodiscard]] virtual Instance GetComponentInstance(EntityHandle /*entity*/) { return {}; }
        // The entity's component as a typed reflection Instance, to write (empty when absent).
        [[nodiscard]] virtual Instance EditComponentInstance(EntityHandle /*entity*/) { return {}; }
        // Adds a default-constructed component (false if the entity already has one).
        virtual bool AddDefaultComponent(EntityHandle /*entity*/) { return false; }

        // --- serialization (a manager opts in via SerializableComponentManager) ---
        // Whether this manager's components persist, and a stable on-disk type id for
        // routing on load (TypeOf<T>() is not disk-stable, so the id is explicit).
        [[nodiscard]] virtual bool IsSerializable() const noexcept { return false; }
        [[nodiscard]] virtual StringView SerializationTypeId() const noexcept { return {}; }
        // Writes / reads one component's data for `entity` (read adds the component first).
        virtual void WriteComponent(ISerializer& /*ar*/, EntityHandle /*entity*/) {}
        virtual void ReadComponent(ISerializer& /*ar*/, EntityHandle /*entity*/) {}

        // Bind every component's resource::Ref fields through the manager (the post-load
        // resolve pass). Default: nothing to resolve.
        void ResolveResources(foundation::resource::ResourceManager& /*manager*/) override {}

        // Destroying an entity destroys its component in this manager.
        void OnEntityDestroyed(EntityHandle entity) override { RemoveComponent(entity); }

        // --- marking: which components were written, for one consumer that mirrors them ---
        // Off by default: a manager nobody reads marks from keeps no list. On, every write the
        // manager hands out (Edit, ForEachEdit, EditComponentInstance, Add, ReadComponent) lists the
        // component once until ClearMarked; a writer that holds no typed manager (a script's
        // property set) calls Mark.
        virtual void SetMarking(bool /*on*/) {}
        [[nodiscard]] virtual bool IsMarking() const noexcept { return false; }
        virtual void Mark(EntityHandle /*entity*/) {}
        // The entities whose component was written since the last ClearMarked, each once; one
        // removed since is left out.
        [[nodiscard]] virtual Span<const EntityHandle> Marked() { return {}; }
        // The entities whose component was removed since the last ClearMarked (with marking on): a
        // consumer drops what it holds for them. One removed and added again is in both lists.
        [[nodiscard]] virtual Span<const EntityHandle> Removed() const noexcept { return {}; }
        virtual void ClearMarked() {}
    };

    // Typed, sparse-set component pool. T is plain value data.
    template <typename T>
    class ComponentManager : public ComponentManagerBase
    {
    public:
        // Adds a component for `entity` (one per type per entity; asserts otherwise) and
        // returns a transient reference. Do not stash the reference across structural
        // changes; re-resolve via Get(entity). Initialization is deferred to the next
        // InitializePendingComponents (so sibling components can be set up first).
        T& Add(EntityHandle entity)
        {
            // Taken off and given back before it left (a script's removeFrom, then addTo, in one
            // step): it was never taken off, so it keeps its values and is not destroyed.
            if (!m_leaving.IsEmpty() && Unmark(entity))
            {
                const u32 kept = RawIndex(entity);
                MarkIndex(kept); // no hook tells of it, and its caller may write it
                return m_dense[kept];
            }
            DIAGNOSTIC_ASSERT(!HasComponent(entity));
            const u32 dense = static_cast<u32>(m_dense.Size());
            ++m_storageRevision;
            m_dense.PushBack(T{});
            m_owners.PushBack(entity);
            m_markBits.PushBack(false);
            m_sparse.InsertOrAssign(entity.index, dense);
            m_pendingInit.PushBack(entity);
            OnComponentCreated(m_dense[dense], entity);
            // Marked after the hook: the hook runs on the default value, and the caller fills the
            // component in after this returns, so its consumer reads it at its next sync.
            MarkIndex(RawIndex(entity));
            return m_dense[RawIndex(entity)];
        }

        [[nodiscard]] bool HasComponent(EntityHandle entity) const override
        {
            return DenseIndex(entity) != kInvalid;
        }
        [[nodiscard]] bool Has(EntityHandle entity) const { return HasComponent(entity); }

        // Effective component for `entity`, or null if absent / the handle is stale.
        [[nodiscard]] Instance GetComponentInstance(EntityHandle entity) override
        {
            T* c = Find(entity);
            return (c != nullptr) ? Instance::From(c) : Instance{};
        }
        [[nodiscard]] Instance EditComponentInstance(EntityHandle entity) override
        {
            T* c = Edit(entity);
            return (c != nullptr) ? Instance::From(c) : Instance{};
        }
        bool AddDefaultComponent(EntityHandle entity) override
        {
            if (HasComponent(entity))
            {
                return false;
            }
            (void)Add(entity);
            return true;
        }

        /// Changes whenever a component may move in memory (an add or a removal): a pointer from
        /// Get stays good while this is unchanged, so a caller holding one across code that may
        /// add or remove (a script's handler) looks it up again only when it changed.
        [[nodiscard]] u64 StorageRevision() const noexcept { return m_storageRevision; }

        // `entity`'s component to read, or null when absent or the handle is stale. The only form
        // Get has: a write goes through Edit, so every write is one a manager can see.
        [[nodiscard]] const T* Get(EntityHandle entity) const
        {
            const u32 i = DenseIndex(entity);
            return (i != kInvalid) ? &m_dense[i] : nullptr;
        }
        // `entity`'s component to write, or null when absent or the handle is stale. Marks it, when
        // marking is on.
        [[nodiscard]] T* Edit(EntityHandle entity)
        {
            const u32 i = DenseIndex(entity);
            if (i == kInvalid)
            {
                return nullptr;
            }
            MarkIndex(i);
            return &m_dense[i];
        }

        void RemoveComponent(EntityHandle entity) override
        {
            const u32 i = RawIndex(entity); // a leaving one too: this is how it leaves
            if (i == kInvalid)
            {
                return;
            }
            if (!m_leaving.IsEmpty())
            {
                (void)Unmark(entity);
            }
            // Unlinked first, then the hook is told, on the value moved out: a hook (a behaviour's
            // onDestroy) may add or remove components of this manager, which moves the pool, so
            // the index found above is only good until it runs.
            ++m_storageRevision;
            T removed = Move(m_dense[i]);
            const u32 last = static_cast<u32>(m_dense.Size()) - 1u;
            if (i != last)
            { // swap the last element into the hole, its mark with it
                m_dense[i] = Move(m_dense[last]);
                m_owners[i] = m_owners[last];
                m_markBits[i] = m_markBits[last];
                m_sparse.InsertOrAssign(m_owners[i].index, i);
            }
            m_dense.PopBack();
            m_owners.PopBack();
            m_markBits.PopBack(); // a listed entry for the removed one is dropped at the next Marked()
            if (m_marking)
            {
                m_removed.PushBack(entity);
            }
            m_sparse.Remove(entity.index);
            OnComponentDestroyed(removed, entity);
        }
        void Remove(EntityHandle entity) { RemoveComponent(entity); }

        bool MarkLeaving(EntityHandle entity) override
        {
            if (RawIndex(entity) == kInvalid)
            {
                return false;
            }
            if (!IsLeaving(entity))
            {
                m_leaving.PushBack(entity);
            }
            return true;
        }
        void RemoveLeaving() override
        {
            // Taken out first: a destroy hook may mark more, which a later call removes.
            Array<EntityHandle> leaving = Move(m_leaving);
            m_leaving = Array<EntityHandle>{};
            for (EntityHandle e : leaving)
            {
                RemoveComponent(e);
            }
        }

        [[nodiscard]] u32 ComponentCount() const override
        {
            return static_cast<u32>(m_dense.Size());
        }
        [[nodiscard]] u32 Count() const { return static_cast<u32>(m_dense.Size()); }

        // Contiguous fast path: the packed component array and the parallel owner handles.
        [[nodiscard]] Span<const T> Dense() const noexcept
        {
            return {m_dense.Data(), m_dense.Size()};
        }
        // The packed components to write, for a system that writes every one every frame (an
        // animator advancing time): its writes are not marked, and a consumer of the manager reads
        // it as changing every frame. Named so the choice shows where it is made.
        [[nodiscard]] Span<T> DenseUnmarked() noexcept { return {m_dense.Data(), m_dense.Size()}; }
        [[nodiscard]] Span<const EntityHandle> Owners() const noexcept
        {
            return {m_owners.Data(), m_owners.Size()};
        }

        // Visits every component, to read, with its owning entity (dense, no holes), passing by
        // those leaving (MarkLeaving). Dense() and Owners() are the raw pool, leaving ones included.
        template <typename Fn>
        void ForEach(Fn&& fn) const
        {
            VisitEach(*this, fn);
        }
        // Visits every component to write, as ForEach does; each visited counts as written.
        template <typename Fn>
        void ForEachEdit(Fn&& fn)
        {
            if (!m_marking)
            {
                VisitEach(*this, fn);
                return;
            }
            auto marking = [&](T& component, EntityHandle owner)
            {
                MarkIndex(static_cast<u32>(&component - m_dense.Data()));
                fn(component, owner);
            };
            VisitEach(*this, marking);
        }

        void SetMarking(bool on) override
        {
            if (!on)
            {
                ClearMarked();
            }
            m_marking = on;
        }
        [[nodiscard]] bool IsMarking() const noexcept override { return m_marking; }
        void Mark(EntityHandle entity) override
        {
            const u32 i = DenseIndex(entity);
            if (i != kInvalid)
            {
                MarkIndex(i);
            }
        }
        [[nodiscard]] Span<const EntityHandle> Marked() override
        {
            // Entries whose component left since (removed, or its slot now another's) are dropped
            // here, so a removal costs no search.
            usize kept = 0;
            for (usize k = 0; k < m_marked.Size(); ++k)
            {
                const u32 i = DenseIndex(m_marked[k]);
                if (i != kInvalid && m_markBits[i])
                {
                    m_markBits[i] = false; // seen: a second entry for it is a duplicate
                    m_marked[kept++] = m_marked[k];
                }
            }
            m_marked.Resize(kept);
            for (const EntityHandle entity : m_marked)
            {
                m_markBits[DenseIndex(entity)] = true;
            }
#if BUILD_DEBUG
            CheckUnmarked();
#endif
            return {m_marked.Data(), m_marked.Size()};
        }
        [[nodiscard]] Span<const EntityHandle> Removed() const noexcept override
        {
            return {m_removed.Data(), m_removed.Size()};
        }
        void ClearMarked() override
        {
            m_removed.Clear();
            for (const EntityHandle entity : m_marked)
            {
                const u32 i = RawIndex(entity);
                if (i != kInvalid)
                {
                    m_markBits[i] = false;
                }
            }
            m_marked.Clear();
        }
        // In Debug builds, Marked() runs `stillMatches` over a slice of the unmarked components and
        // logs one that no longer matches what the consumer holds: a write that went round Edit.
        // It reports, never repairs, since a repair would hide the missing mark.
        void SetMarkCheck(Function<bool(const T&, EntityHandle)> stillMatches) { m_markCheck = Move(stillMatches); }

        // Visits every component to write, as ForEachEdit does, with its writes not marked: for a
        // system rebuilding runtime state derived from the component every frame (an extraction's
        // caches), whose writes no consumer needs to hear. Named so the choice shows where it is made.
        template <typename Fn>
        void ForEachUnmarked(Fn&& fn)
        {
            VisitEach(*this, fn);
        }

    private:
        // The visit both ForEach forms share; `self` is const for ForEach, so it hands out const T&.
        template <typename Self, typename Fn>
        static void VisitEach(Self& self, Fn& fn)
        {
            const bool anyLeaving = !self.m_leaving.IsEmpty(); // rarely: no check per component
            for (usize i = 0; i < self.m_dense.Size(); ++i)
            {
                if (!anyLeaving || !self.IsLeaving(self.m_owners[i]))
                {
                    fn(self.m_dense[i], self.m_owners[i]);
                }
            }
        }

    public:
        // Runs OnComponentInitialized for components added since the last call (skipping any
        // already removed). Deferred init lets a component see its siblings before it runs.
        void InitializePendingComponents() override
        {
            for (EntityHandle e : m_pendingInit)
            {
                T* c = Find(e);
                if (c != nullptr)
                {
                    OnComponentInitialized(*c, e);
                }
            }
            m_pendingInit.Clear();
        }

        [[nodiscard]] const TypeInfo* ComponentType() const override { return &TypeOf<T>(); }
        [[nodiscard]] Span<const EntityHandle> OwnerHandles() const noexcept override
        {
            return Owners();
        }

    protected:
        // `entity`'s component, unmarked: the manager's own paths (initialization, a save, a lookup
        // a script handle resolves on every read and write, whose writes the hosts mark).
        [[nodiscard]] T* Find(EntityHandle entity)
        {
            const u32 i = DenseIndex(entity);
            return (i != kInvalid) ? &m_dense[i] : nullptr;
        }
        // Manager-driven lifecycle hooks (value-pool: hooks live on the manager, not the
        // component). Override in a concrete manager subclass.
        virtual void OnComponentCreated(T& /*c*/, EntityHandle /*e*/) {}
        virtual void OnComponentInitialized(T& /*c*/, EntityHandle /*e*/) {}
        // Told after the component left the pool, with its value: the manager no longer finds it.
        virtual void OnComponentDestroyed(T& /*c*/, EntityHandle /*e*/) {}

    private:
        static constexpr u32 kInvalid = 0xFFFFFFFFu;

        // Lists the component at dense index `i` as written, once, when marking is on.
        void MarkIndex(u32 i)
        {
            if (m_marking && !m_markBits[i])
            {
                m_markBits[i] = true;
                m_marked.PushBack(m_owners[i]);
            }
        }
        void CheckUnmarked()
        {
            if (!m_markCheck || m_dense.IsEmpty())
            {
                return;
            }
            constexpr usize kSlice = 64; // a pass over the pool every few frames, not all at once
            for (usize n = 0; n < kSlice && n < m_dense.Size(); ++n)
            {
                m_checkCursor = m_checkCursor < m_dense.Size() ? m_checkCursor : 0;
                const usize i = m_checkCursor++;
                if (!m_markBits[i] && !m_markCheck(m_dense[i], m_owners[i]))
                {
                    LOG_ERROR(u8"Scene", u8"{} on entity {} changed without a mark: a write went round Edit",
                              StringView(reinterpret_cast<const utf8char*>(TypeOf<T>().name)), m_owners[i].index);
                }
            }
        }

        // Dense index for a live, generation-matching component not leaving, or kInvalid.
        [[nodiscard]] u32 DenseIndex(EntityHandle entity) const
        {
            const u32 dense = RawIndex(entity);
            return (dense != kInvalid && !m_leaving.IsEmpty() && IsLeaving(entity)) ? kInvalid : dense;
        }
        // Whether `entity`'s component is marked leaving (few are, and only within a step).
        [[nodiscard]] bool IsLeaving(EntityHandle entity) const noexcept
        {
            for (const EntityHandle& e : m_leaving)
            {
                if (e == entity)
                {
                    return true;
                }
            }
            return false;
        }
        bool Unmark(EntityHandle entity) noexcept
        {
            for (usize i = 0; i < m_leaving.Size(); ++i)
            {
                if (m_leaving[i] == entity)
                {
                    m_leaving.RemoveAt(i);
                    return true;
                }
            }
            return false;
        }
        // Dense index for a live, generation-matching component, leaving or not, or kInvalid.
        [[nodiscard]] u32 RawIndex(EntityHandle entity) const
        {
            const u32* found = m_sparse.Find(entity.index);
            if (found == nullptr)
            {
                return kInvalid;
            }
            const u32 dense = *found;
            // The stored owner carries the full handle: a stale (reused-slot) entity
            // handle won't match its generation, so it reads as absent.
            return (m_owners[dense] == entity) ? dense : kInvalid;
        }

        Array<T> m_dense;                  // packed component data (no holes)
        u64 m_storageRevision = 0;         // StorageRevision
        Array<EntityHandle> m_owners;      // owning entity per dense slot
        HashMap<u32, u32> m_sparse;        // entity.index -> dense index
        Array<EntityHandle> m_pendingInit; // entities awaiting OnComponentInitialized
        Array<EntityHandle> m_leaving;     // components marked leaving (MarkLeaving), removed by RemoveLeaving
        Array<bool> m_markBits;            // per dense slot: listed in m_marked (moves with its component)
        Array<EntityHandle> m_marked;      // written since ClearMarked, for the consumer
        Array<EntityHandle> m_removed;     // removed since ClearMarked, for the consumer
        bool m_marking = false;
        Function<bool(const T&, EntityHandle)> m_markCheck; // the consumer's Debug check (SetMarkCheck)
        usize m_checkCursor = 0;
    };

    namespace detail
    {
        // Fallback for components without resource::Ref fields (see ResolveOne).
        template <typename T>
        void ResolveResources(foundation::resource::ResourceManager&, T&)
        {
        }
    }

    // A ComponentManager<T> whose components persist. The component type T must have a
    // `Serialize(ISerializer&, T&)` overload (found by ADL); the manager drives it per
    // component. Construct with a stable on-disk type id (used to route records to this
    // manager on load). Subclass this (instead of ComponentManager<T>) for serializable
    // components, which keeps serialization opt-in. Components with resource::Ref fields
    // additionally define `ResolveResources(ResourceManager&, T&)` (ADL, like Serialize).
    template <typename T>
    class SerializableComponentManager : public ComponentManager<T>
    {
    public:
        explicit SerializableComponentManager(StringView typeId) : m_typeId(typeId) {}

        [[nodiscard]] bool IsSerializable() const noexcept override { return true; }
        [[nodiscard]] StringView SerializationTypeId() const noexcept override
        {
            return m_typeId.AsView();
        }

        void WriteComponent(ISerializer& ar, EntityHandle entity) override
        {
            if (T* c = this->Find(entity)) // a save reads; Serialize takes the value by reference
            {
                // Records carry the component type's data version (TypeOf<T>, the reflected
                // TypeInfo, patched by REFLECT_VALUE's builder.DataVersion), so
                // component Serialize bodies can migrate old scenes/blobs.
                BeginVersionedPayload(ar, TypeOf<T>());
                SerializeOne(ar, *c);
                EndVersionedPayload(ar);
            }
        }
        void ReadComponent(ISerializer& ar, EntityHandle entity) override
        {
            // Overwrite when present: duplicate records (corrupt saves recovered by the scene
            // loader) must consume their payload instead of asserting in Add.
            T* existing = this->Edit(entity);
            T& c = (existing != nullptr) ? *existing : this->Add(entity);
            BeginVersionedPayload(ar, TypeOf<T>());
            SerializeOne(ar, c);
            EndVersionedPayload(ar);
        }

        // ADL hook like Serialize: components with resource::Ref fields define
        // `ResolveResources(ResourceManager&, T&)` in their namespace; others resolve to
        // the no-op fallback below.
        /// The ids its components name by an id reference (a field naming a scene, SceneRef): nothing
        /// binds them, so a pruned export learns of them here and keeps what they name. A
        /// component's own reflected properties; one nested in a struct or a list is not looked into.
        void CollectUnboundReferences(Array<Guid>& outIds) override
        {
            const TypeInfo& type = TypeOf<T>();
            for (usize p = 0; p < PropertyCount(type); ++p)
            {
                const PropertyInfo& property = PropertyAt(type, p);
                if (property.type == nullptr || property.type->reference == nullptr || !property.type->reference->idOnly ||
                    property.address == nullptr)
                {
                    continue;
                }
                this->ForEachUnmarked(
                    [&](T& component, EntityHandle)
                    {
                        const void* at = property.address(Instance(&component, &type));
                        const Guid* id = at != nullptr ? property.type->reference->Id(at) : nullptr;
                        if (id == nullptr || id->IsNil())
                        {
                            return;
                        }
                        for (const Guid& listed : outIds)
                        {
                            if (listed == *id)
                            {
                                return;
                            }
                        }
                        outIds.PushBack(*id);
                    });
            }
        }

        void ResolveResources(foundation::resource::ResourceManager& manager) override
        {
            this->ForEachEdit([&](T& c, EntityHandle) { ResolveOne(manager, c); });
        }
        void ResolveEntityResources(EntityHandle entity,
                                    foundation::resource::ResourceManager& manager) override
        {
            if (T* c = this->Edit(entity))
            {
                ResolveOne(manager, *c);
            }
        }

    private:
        // Unqualified call so ADL finds the user's Serialize(ar, T&); the using-declaration
        // brings the core overloads into scope for the component's own field serialization.
        static void SerializeOne(ISerializer& ar, T& value)
        {
            using foundation::core::Serialize;
            Serialize(ar, value);
        }
        static void ResolveOne(foundation::resource::ResourceManager& manager, T& value)
        {
            using foundation::scene::detail::ResolveResources; // no-op fallback
            ResolveResources(manager, value);
        }
        String m_typeId;
    };

} // namespace foundation::scene
