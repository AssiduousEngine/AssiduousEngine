// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Resource - the `foundation.resource` module.
//
// The resource manager: turns content-database *source* objects (ISerializable,
// full editor fidelity) into runtime *products* (lean Objects) via factories,
// hands them out behind replaceable handles, and caches/reloads them. This is
// the source->product split: the editor authors a `…Resource` in the content
// db; a factory builds the runtime product the game actually uses. Editor-only
// data (node positions, comments) lives on the source and never reaches the
// product.
//
// Sits at the top of the asset stack: Core and VFS, then content, then resource.

module;
#include "Core/Debug/Assert.h"
#include "Core/Log/Log.h"
#include "Core/Prelude.h"

export module foundation.resource;

import foundation.core;
import foundation.content;

using namespace foundation::core;

export namespace foundation::resource
{
    // Typed Guid naming a resource that binds to product type T.
    template <typename T>
    struct ResourceId
    {
        Guid id;

        ResourceId() = default;
        explicit ResourceId(const Guid& guid) noexcept : id(guid) {}
        [[nodiscard]] bool IsNull() const noexcept { return id.IsNil(); }
    };

    // Load state of a ResourceHandle. Unloaded: never built. Pending: an async decode is in flight
    // (Proxy Get() is null; poll State() or set OnReady). Ready: the product is available. Unbuilt:
    // no product yet, and the host says one is coming (an editor's cook has not made it); a reload
    // once it is built makes it Ready. Failed: a missing instance or factory, or a build, decode or
    // finalize failure. Sync builds settle to Ready, Unbuilt or Failed immediately.
    enum class ResourceState : u8
    {
        Unloaded,
        Pending,
        Ready,
        Unbuilt,
        Failed,
    };

    // =======================================================================
    // ResourceHandle - a shared, replaceable slot holding one runtime product.
    // Proxies hold the handle (not the product), so a Reload that Replace()s the
    // product is seen by every holder. Remembers its product type so the manager
    // can rebuild it without being told the type again.
    // =======================================================================
    class ResourceHandle final : public RefCounted
    {
    public:
        [[nodiscard]] Object* Get() const noexcept { return m_product.Get(); }
        void Replace(RefPtr<Object> product) noexcept { m_product = Move(product); }
        void Flush() noexcept { m_product = nullptr; }

        [[nodiscard]] TypeId ProductTypeId() const noexcept { return m_productTypeId; }
        void SetProductTypeId(TypeId id) noexcept { m_productTypeId = id; }

        [[nodiscard]] ResourceState State() const noexcept { return m_state; }
        void SetState(ResourceState state) noexcept { m_state = state; }

        // Fired once on the main thread when an async load reaches Ready (during Pump), then
        // cleared. Set before or during Pending; a load that is already Ready fires nothing.
        void SetOnReady(Function<void()> callback) noexcept { m_onReady = Move(callback); }
        void FireOnReady()
        {
            if (m_onReady)
            {
                Function<void()> callback = Move(m_onReady);
                m_onReady = nullptr;
                callback();
            }
        }

    private:
        RefPtr<Object> m_product;
        TypeId m_productTypeId{};
        ResourceState m_state = ResourceState::Unloaded;
        Function<void()> m_onReady;
    };

    // =======================================================================
    // Proxy<T> - typed accessor over a ResourceHandle. Cheap to copy/store; it
    // follows the handle, so it always sees the current product.
    // =======================================================================
    template <typename T>
    class Proxy
    {
    public:
        Proxy() = default;
        explicit Proxy(RefPtr<ResourceHandle> handle) noexcept : m_handle(Move(handle)) {}

        [[nodiscard]] T* Get() const noexcept
        {
            return (m_handle.Get() != nullptr) ? Cast<T>(m_handle->Get()) : nullptr;
        }
        [[nodiscard]] T* operator->() const noexcept { return Get(); }
        [[nodiscard]] T& operator*() const noexcept { return *Get(); }
        [[nodiscard]] explicit operator bool() const noexcept { return Get() != nullptr; }

        [[nodiscard]] ResourceHandle* Handle() const noexcept { return m_handle.Get(); }

    private:
        RefPtr<ResourceHandle> m_handle;
    };

    // =======================================================================
    // Ref<T> - the serializable resource reference components hold (the asset
    // pipeline's layer). Identity is a Guid (written by Serialize); at runtime
    // Bind() attaches a Proxy so hot reload's handle Replace() is visible to every
    // holder. Code-created resources (samples, procedural) assign a RefPtr<T>
    // directly; the direct object wins over the proxy and is never serialized.
    // =======================================================================
    class ResourceManager; // forward: Ref::Bind resolves through it

    template <typename T>
    class Ref
    {
    public:
        Guid id; // serialized identity (nil = unset / procedural-only)

        Ref() = default;
        Ref(const RefPtr<T>& object) : m_direct(object) {} // implicit: `c.mesh = meshPtr`
        Ref(T* object) : m_direct(RefPtr<T>(object)) {}    // implicit: raw runtime objects
        Ref& operator=(const RefPtr<T>& object)
        {
            m_direct = object;
            return *this;
        }
        Ref& operator=(T* object)
        {
            m_direct = RefPtr<T>(object);
            return *this;
        }

        [[nodiscard]] T* Get() const noexcept
        {
            return (m_direct.Get() != nullptr) ? m_direct.Get() : m_proxy.Get();
        }
        [[nodiscard]] T* operator->() const noexcept { return Get(); }
        [[nodiscard]] explicit operator bool() const noexcept { return Get() != nullptr; }

        void SetDirect(RefPtr<T> object) noexcept { m_direct = Move(object); }
        void SetId(const Guid& guid) noexcept { id = guid; }
        /// Adopt an already-bound proxy (runtime code that bound by hand): follows reloads;
        /// clears any direct override so the proxy is what Get() sees.
        void SetProxy(Proxy<T> proxy) noexcept
        {
            m_proxy = Move(proxy);
            m_direct = nullptr;
        }

        /// Re-point at `id` (editor pickers): drops the direct override and the previous
        /// proxy, then binds the new id (nil = cleared reference).
        void Rebind(ResourceManager* manager)
        {
            m_direct = nullptr;
            m_proxy = Proxy<T>{};
            if (manager != nullptr && !id.IsNil())
            {
                Bind(*manager);
            }
        }
        [[nodiscard]] bool IsBound() const noexcept { return m_proxy.Handle() != nullptr; }

        /// Drop any runtime binding (proxy and direct override). Deserialization calls this
        /// when the incoming identity replaces a different one, so the old binding does not
        /// keep rendering the previous resource.
        void ClearBinding() noexcept
        {
            m_proxy = Proxy<T>{};
            m_direct = nullptr;
        }

        // Attach the runtime proxy for `id`, or let the one it had go when `id` is nil (defined
        // after ResourceManager below).
        void Bind(ResourceManager& manager);

        [[nodiscard]] const Proxy<T>& GetProxy() const noexcept { return m_proxy; }

    private:
        Proxy<T> m_proxy;   // guid-backed binding (runtime only)
        RefPtr<T> m_direct; // procedural override (runtime only)
    };

    // Ref<T> is a reference-shaped value: generic tooling (an editor's inspector, an agent's
    // entity_inspect) reads its identity through the TypeInfo, never naming T.
}
export namespace foundation::core
{
    template <typename T>
    struct ReferenceTraits<foundation::resource::Ref<T>>
    {
        static constexpr bool isReference = true;
        [[nodiscard]] static const ReferenceOps& Ops() noexcept
        {
            using RefT = foundation::resource::Ref<T>;
            static constexpr ReferenceOps ops{
                [](const void* value) -> const Guid* { return &static_cast<const RefT*>(value)->id; },
                [](void* value, const Guid& id) { static_cast<RefT*>(value)->SetId(id); },
                [](void* value) { static_cast<RefT*>(value)->ClearBinding(); },
                // The runtime type T, by the identity the resource manager keys its factories
                // with (StaticType, not TypeOf<T>: the two differ for an Object).
                []() -> const TypeInfo* { return &T::StaticType(); }};
            return ops;
        }
    };
}
export namespace foundation::resource
{
    // Serialization: identity only (found by ADL from component Serialize bodies). On read,
    // blobs replay over live components (paste, prefab revert, undo): when the incoming id
    // differs from the current one, the stale proxy/direct binding is dropped, so reading a nil
    // id unbinds instead of leaving the old resource rendering.
    template <typename T>
    void Serialize(ISerializer& ar, Ref<T>& ref)
    {
        const Guid before = ref.id;
        foundation::core::Serialize(ar, ref.id);
        if (ref.id != before)
        {
            ref.ClearBinding();
        }
    }

    // =======================================================================
    // IResourceFactory - builds a runtime product from a content instance (its
    // source object and data streams). One factory per product type.
    // =======================================================================
    class ResourceManager; // forward: factories receive it to resolve child resources

    class IResourceFactory
    {
    public:
        virtual ~IResourceFactory() = default;

        [[nodiscard]] virtual const TypeInfo* ProductType() const = 0;
        /// The serialised cooked form this factory reads out of the instance (the type the
        /// cook stamped: StaticMeshSource for a StaticMesh, TextureResource for a Texture).
        /// It is the one link from a runtime type back to the builder that made it, which the
        /// scene format reference joins to the builder's product to name the asset type. A
        /// factory that reads the product type itself returns that.
        [[nodiscard]] virtual const TypeInfo* CookedType() const = 0;
        /// Whether CookedType is an AUTHORED record the cook never builds (a prefab document): the
        /// record is read as it was written, so a host layering its cooked database over its
        /// sources lets the sources answer for it (LayeredContentDatabase). Default false: a
        /// factory reading a cooked product must never be handed the source envelope beneath it.
        [[nodiscard]] virtual bool ReadsAuthoredRecord() const { return false; }
        // Build the runtime product. `manager` lets a composite resource resolve its
        // child resources via manager.Bind<…>(childId), and doing so records a dependency
        // edge automatically, so reloading a child reloads this resource too.
        [[nodiscard]] virtual RefPtr<Object> Create(ResourceManager& manager,
                                                    foundation::content::Instance& instance) = 0;

        // --- Optional async two-stage path. By default SupportsAsync() is false and the manager
        //     builds synchronously via Create(). A factory opts in by overriding all three.
        //     DecodeStage is a pure function of the instance's (cheap, pak-backed) source bytes;
        //     it runs on a TaskPool worker and must not touch the ResourceManager, the GPU, or
        //     global mutable state. FinalizeStage runs on the main thread and turns the decoded
        //     intermediate into the product (GPU upload, child manager.Bind()s, registry writes);
        //     a null return signals failure.
        [[nodiscard]] virtual bool SupportsAsync() const { return false; }
        [[nodiscard]] virtual RefPtr<Object> DecodeStage(foundation::content::Instance& instance)
        {
            (void)instance;
            return nullptr;
        }
        [[nodiscard]] virtual RefPtr<Object> FinalizeStage(ResourceManager& manager,
                                                           RefPtr<Object> decoded)
        {
            (void)manager;
            (void)decoded;
            return nullptr;
        }
    };

    // =======================================================================
    // ResourceManager - binds Guids to products over a content database, caching
    // handles and supporting hot reload. Factories are non-owning (registered by
    // the caller).
    // =======================================================================
    class ResourceManager
    {
    public:
        // `tasks` is the task pool async decodes run on (BindAsync), never the frame's job system, so
        // a big load does not hold the workers the frame's fan-out needs. Null makes async
        // degrade to a synchronous Bind. The constructing thread is recorded as the main thread
        // (async finalize and Pump must run on it).
        // The allocator (required; the owner decides) backs resource handles and
        // pending async loads.
        ResourceManager(IAllocator& allocator, foundation::content::IContentDatabase& database,
                        TaskPool* tasks = nullptr) noexcept
            : m_allocator(&allocator), m_database(&database), m_tasks(tasks),
              m_mainThreadId(Thread::CurrentId())
        {
        }

        // Ends outstanding decodes so none references this manager after destruction: one not yet
        // started is dropped, one running is waited for. Their results are discarded (never
        // finalized), since FinalizeStage would touch factories and the GPU, unsafe during teardown.
        ~ResourceManager()
        {
            if (m_tasks != nullptr)
            {
                for (auto& [id, record] : m_pending)
                {
                    (void)id;
                    record->task->Cancel();
                }
                for (auto& [id, record] : m_pending)
                {
                    (void)id;
                    m_tasks->Wait(*record->task);
                }
            }
        }

        /// The backing content database (path-addressed lookups: script facades and
        /// tooling resolve editor-visible content paths to instances, then Bind by id).
        [[nodiscard]] foundation::content::IContentDatabase& Database() const noexcept
        {
            return *m_database;
        }

        // === Diagnostics ===================================================================

        /// One row of the live-product report: everything the cache currently holds for one
        /// product type. `unreferenced` counts handles whose product exists but has no outside
        /// Proxy refs (cache-only: what a "purge unused" would release). The rows carry counts,
        /// not sizes; counts already answer "what is holding memory".
        struct LiveProductRow
        {
            const TypeInfo* type = nullptr; // null = handles whose type never resolved
            usize live = 0;                 // product present
            usize pending = 0;              // async decode in flight
            usize failed = 0;               // failed/empty handles still cached
            usize unreferenced = 0;         // live and cache-only (evictable candidates)
        };

        /// Snapshot the cache into per-type rows (unsorted), so what is resident can be measured
        /// rather than guessed.
        void ReportLiveProducts(Array<LiveProductRow>& outRows) const
        {
            outRows.Clear();
            for (const auto& pair : m_handles)
            {
                const RefPtr<ResourceHandle>& handle = pair.value;
                if (handle.Get() == nullptr)
                {
                    continue;
                }
                const TypeInfo* type = GlobalTypeRegistry().FindById(handle->ProductTypeId());
                LiveProductRow* row = nullptr;
                for (LiveProductRow& existing : outRows)
                {
                    if (existing.type == type)
                    {
                        row = &existing;
                        break;
                    }
                }
                if (row == nullptr)
                {
                    outRows.PushBack(LiveProductRow{});
                    row = &outRows[outRows.Size() - 1];
                    row->type = type;
                }
                if (handle->State() == ResourceState::Pending)
                {
                    ++row->pending;
                }
                else if (handle->Get() != nullptr)
                {
                    ++row->live;
                    // The map stores RefPtr directly and the loop does not copy it, so a
                    // cache-only handle holds exactly one strong ref.
                    if (handle->RefCount() == 1)
                    {
                        ++row->unreferenced;
                    }
                }
                else
                {
                    ++row->failed;
                }
            }
        }

        /// Diagnostics/tripwires: is a factory registered for this product type? A missing
        /// factory otherwise fails silently.
        [[nodiscard]] bool HasFactory(TypeId productTypeId) const noexcept
        {
            return m_factories.Find(productTypeId) != nullptr;
        }

        [[nodiscard]] usize FactoryCount() const noexcept { return m_factories.Size(); }

        /// Whether `id` has been bound (a handle exists, loaded or not).
        [[nodiscard]] bool HasHandle(const Guid& id) const noexcept { return m_handles.Find(id) != nullptr; }
        /// Every registered factory, in no particular order (a tripwire, a schema join).
        template <typename Fn>
        void ForEachFactory(Fn&& fn) const
        {
            for (const auto& entry : m_factories)
            {
                fn(*entry.value);
            }
        }

        void AddFactory(IResourceFactory* factory)
        {
            if (factory != nullptr && factory->ProductType() != nullptr)
            {
                m_factories.InsertOrAssign(factory->ProductType()->id, factory);
            }
        }

        /// Takes the factory for `productType` out, because its code is about to go (the plugin
        /// that declared it is unloading). A load of its product still decoding is finished first,
        /// since the decode runs that factory. Then every product it made is released, including
        /// those parked for the frames in flight: they are the plugin's objects, and the plugin's
        /// library may close next. The handles stay bound and Unloaded, so a held reference reads
        /// null. A bind with no factory then reports it, and one made after the factory is added
        /// again rebuilds.
        void RemoveFactory(const TypeInfo& productType)
        {
            if (m_factories.Find(productType.id) == nullptr)
            {
                return;
            }
            Array<Guid> made(*m_allocator);
            for (const auto& [id, handle] : m_handles)
            {
                if (handle->ProductTypeId() == productType.id)
                {
                    made.PushBack(id);
                }
            }
            for (const Guid& id : made)
            {
                if (m_pending.Find(id) != nullptr)
                {
                    CompletePending(id);
                }
            }
            Array<RefPtr<Object>> released(*m_allocator); // destroyed below, with the maps consistent
            for (const Guid& id : made)
            {
                RefPtr<ResourceHandle>* handle = m_handles.Find(id);
                if (handle == nullptr)
                {
                    continue;
                }
                ClearForwardDeps(id);
                if (Object* product = (*handle)->Get())
                {
                    released.PushBack(RefPtr<Object>(product));
                }
                (*handle)->Flush();
                (*handle)->SetState(ResourceState::Unloaded);
            }
            for (usize i = m_graveyard.Size(); i-- > 0;)
            {
                if (m_graveyard[i].product && IsDerivedFrom(m_graveyard[i].product->GetType(), &productType))
                {
                    released.PushBack(Move(m_graveyard[i].product));
                    m_graveyard.RemoveAt(i);
                }
            }
            (void)m_factories.Remove(productType.id);
            if (!made.IsEmpty())
            {
                ++m_productGeneration; // a holder's product changed
            }
            released.Clear();
        }

        // Binds an id to a handle producing `productType`. Cached by id; a
        // flushed handle is rebuilt in place so existing proxies recover.
        [[nodiscard]] RefPtr<ResourceHandle> Bind(const TypeInfo& productType, const Guid& id)
        {
            // If a factory is mid-build and Binds this id, it is a dependency of the
            // resource currently building: record the edge so a reload propagates.
            if (!m_buildStack.IsEmpty())
            {
                RecordDependency(m_buildStack.Back(), id);
            }

            if (RefPtr<ResourceHandle>* cached = m_handles.Find(id))
            {
                // Copy the ref out of the map slot before building: the factory Binds child
                // resources, growing the handle map, and a rehash dangles the slot pointer.
                // (The handle object itself is heap-stable; only the slot moves.)
                RefPtr<ResourceHandle> handle = *cached;
                // A sync Bind of a pending (async in-flight) id must return it ready: complete
                // the decode by blocking (participating in the pool) and finalize inline.
                if (handle->State() == ResourceState::Pending)
                {
                    CompletePending(id);
                    if (RefPtr<ResourceHandle>* refreshed = m_handles.Find(id))
                    {
                        return *refreshed; // re-find: finalize's child Binds may have rehashed
                    }
                    return handle;
                }
                if (handle->Get() == nullptr)
                {
                    const bool waits = BuildInto(*handle, productType.id, id);
                    SettleSyncState(*handle, waits);
                }
                return handle;
            }
            RefPtr<ResourceHandle> handle = MakeRef<ResourceHandle>(*m_allocator);
            const bool waits = BuildInto(*handle, productType.id, id);
            SettleSyncState(*handle, waits);
            m_handles.InsertOrAssign(id, handle);
            return handle;
        }

        template <typename T>
        [[nodiscard]] Proxy<T> Bind(const Guid& id)
        {
            return Proxy<T>(Bind(T::StaticType(), id));
        }

        template <typename T>
        [[nodiscard]] Proxy<T> Bind(const ResourceId<T>& rid)
        {
            return Bind<T>(rid.id);
        }

        // Asynchronous bind: returns the same handle/Proxy immediately with State() == Pending
        // (Get() null) and decodes on a task pool worker; Pump() finalizes it on the main thread
        // a frame or two later. Falls back to a synchronous, immediately-Ready build when there is
        // no task pool, no instance or factory, or the factory does not support async
        // (SupportsAsync() == false). Concurrent BindAsync calls for the same id share one handle.
        [[nodiscard]] RefPtr<ResourceHandle> BindAsync(const TypeInfo& productType, const Guid& id)
        {
            if (!m_buildStack.IsEmpty())
            {
                RecordDependency(m_buildStack.Back(), id);
            }
            if (RefPtr<ResourceHandle>* cached = m_handles.Find(id))
            {
                RefPtr<ResourceHandle> handle = *cached;
                // Dedup: a live product or an already-pending load is shared as-is.
                if (handle->Get() != nullptr || handle->State() == ResourceState::Pending)
                {
                    return handle;
                }
                StartAsyncBuild(handle, productType.id, id);
                return handle;
            }
            RefPtr<ResourceHandle> handle = MakeRef<ResourceHandle>(*m_allocator);
            m_handles.InsertOrAssign(id, handle);
            StartAsyncBuild(handle, productType.id, id);
            return handle;
        }

        /// The product type a registered factory makes from `id`'s cooked form, the instance asked
        /// rather than a list of types; null when no instance or no factory reads its form.
        [[nodiscard]] const TypeInfo* ProductTypeOf(const Guid& id) const
        {
            const foundation::content::Instance* instance = m_database->GetInstance(id);
            if (instance == nullptr)
            {
                return nullptr;
            }
            const IResourceFactory* factory = FactoryReading(instance->TypeNamespace(), instance->TypeName());
            return factory != nullptr ? factory->ProductType() : nullptr;
        }

        // ---- by content path: the asset as the project names it ("Audio/Jump") ----
        // The cook keeps the paths, so a path resolves in a player as in the editor. What a game
        // names only by path is seen by no scene, so an export that keeps only what scenes reach
        // drops it unless it is flagged Always Export.

        /// The identity of the content at `path`; nil when there is nothing there.
        [[nodiscard]] Guid IdAt(StringView path) const
        {
            const foundation::content::Instance* instance = m_database->GetInstance(path);
            return instance != nullptr ? instance->Id() : Guid{};
        }

        /// Whether the content at `path` makes a T, its cooked form read by a factory of T's; false
        /// when there is nothing there. Says nothing and builds nothing.
        template <typename T>
        [[nodiscard]] bool Makes(StringView path) const
        {
            const Guid id = IdAt(path);
            const TypeInfo* product = id.IsNil() ? nullptr : ProductTypeOf(id);
            return product != nullptr && product->id == T::StaticType().id;
        }

        /// Binds the content at `path` as a T, as Bind does by id. An empty proxy when there is
        /// nothing there, it makes something else, or it would not build, each said once per path:
        /// a caller never faults over content.
        template <typename T>
        [[nodiscard]] Proxy<T> Find(StringView path)
        {
            const Guid id = IdAt(path);
            if (id.IsNil())
            {
                WarnPathOnce(path, u8"there is no content at this path", nullptr);
                return {};
            }
            const TypeInfo* product = ProductTypeOf(id);
            if (product == nullptr || product->id != T::StaticType().id)
            {
                WarnPathOnce(path, u8"it is not a", T::StaticType().name);
                return {};
            }
            Proxy<T> proxy = Bind<T>(id);
            if (!proxy)
            {
                WarnPathOnce(path, u8"it would not load, so it may be uncooked, as a", T::StaticType().name);
            }
            return proxy;
        }

        /// Whether the factory registered to read records stored as (`typeNamespace`, `typeName`)
        /// declares them authored (IResourceFactory::ReadsAuthoredRecord); false when no factory
        /// reads them. What a LayeredContentDatabase this manager reads through asks before letting
        /// its fallback answer: asked at each lookup, so a factory added or removed later changes
        /// the answer.
        [[nodiscard]] bool ReadsAuthoredRecord(StringView typeNamespace, StringView typeName) const
        {
            const IResourceFactory* factory = FactoryReading(typeNamespace, typeName);
            return factory != nullptr && factory->ReadsAuthoredRecord();
        }

        /// The registered factory whose cooked form is stored as (`typeNamespace`, `typeName`), or
        /// null.
        [[nodiscard]] const IResourceFactory* FactoryReading(StringView typeNamespace, StringView typeName) const
        {
            for (const auto& [productId, factory] : m_factories)
            {
                (void)productId;
                const TypeInfo* cooked = factory->CookedType();
                if (cooked != nullptr && cooked->name != nullptr && cooked->namespaceName != nullptr &&
                    typeName == StringView(reinterpret_cast<const utf8char*>(cooked->name)) &&
                    typeNamespace == StringView(reinterpret_cast<const utf8char*>(cooked->namespaceName)))
                {
                    return factory;
                }
            }
            return nullptr;
        }

        /// BindAsync of `id` as whatever its cooked form makes (ProductTypeOf); null when nothing
        /// reads it. What a loader warming a set of resources it knows only by id calls.
        [[nodiscard]] RefPtr<ResourceHandle> BindAsyncAny(const Guid& id)
        {
            const TypeInfo* product = ProductTypeOf(id);
            return product != nullptr ? BindAsync(*product, id) : RefPtr<ResourceHandle>{};
        }

        template <typename T>
        [[nodiscard]] Proxy<T> BindAsync(const Guid& id)
        {
            return Proxy<T>(BindAsync(T::StaticType(), id));
        }

        template <typename T>
        [[nodiscard]] Proxy<T> BindAsync(const ResourceId<T>& rid)
        {
            return BindAsync<T>(rid.id);
        }

        // Finalize completed async decodes on the main thread, FIFO, until `budgetSeconds` is
        // spent (default ~2ms). Tick once per frame before subsystem update so this frame's spawns
        // see ready resources. On a 0-worker (web) task pool it also drives queued decodes inline
        // within the budget (the pool has no threads to run them otherwise).
        void Pump(f64 budgetSeconds = 0.002)
        {
            AssertMainThread();
            const Stopwatch stopwatch = Stopwatch::StartNew();
            for (;;)
            {
                CompletedDecode entry;
                bool have = false;
                {
                    ScopedLock lock(m_completedMutex);
                    if (!m_completed.IsEmpty())
                    {
                        entry = Move(m_completed[0]);
                        m_completed.RemoveAt(0);
                        have = true;
                    }
                }
                if (!have)
                {
                    // 0-worker fallback: nothing has run the decode yet, so drive one inline.
                    if (m_tasks != nullptr && m_tasks->WorkerCount() == 0 &&
                        stopwatch.Elapsed().AsSeconds() < budgetSeconds && DriveOneInlineDecode())
                    {
                        continue;
                    }
                    break;
                }

                const Stopwatch finalizeClock = Stopwatch::StartNew();
                FinalizeCompleted(entry);
                const f64 finalizeMs = finalizeClock.Elapsed().AsMilliseconds();
                if (finalizeMs >= 50.0)
                {
                    // One finalize past a frame, by type and id: a large GPU upload, a
                    // nested sync bind inside it, or (Debug, expected) a shader compile or
                    // pipeline creation under validation.
                    const TypeInfo* productType =
                        entry.factory != nullptr ? entry.factory->ProductType() : nullptr;
                    const char* typeName = productType != nullptr ? productType->name : "?";
                    LOG_INFO(u8"Resource", u8"finalize of {} {} took {} ms on the main thread",
                             StringView(reinterpret_cast<const char8_t*>(typeName)), entry.id,
                             static_cast<i64>(finalizeMs));
                }

                if (stopwatch.Elapsed().AsSeconds() >= budgetSeconds)
                {
                    break;
                }
            }
            ReapPending();
            ReportSettledBurst();
        }

        // Block the main thread until every pending async load has finalized (participating in the
        // pool). For loading screens and tests only; never call it from the per-frame path.
        void WaitAll()
        {
            AssertMainThread();
            for (usize guard = 0; guard < 4096; ++guard)
            {
                bool anyOutstanding = false;
                if (m_tasks != nullptr)
                {
                    for (auto& [id, record] : m_pending)
                    {
                        (void)id;
                        if (!record->finalized)
                        {
                            anyOutstanding = true;
                            m_tasks->Wait(*record->task); // a pool of no workers runs it here
                        }
                    }
                }
                Pump(1.0e9); // unbounded: finalize everything now decoded
                if (m_pending.IsEmpty() || !anyOutstanding)
                {
                    break;
                }
            }
        }

        // Number of async loads still pending (decoding or awaiting finalize). Main-thread only;
        // loading screens read (pending, total) to show progress.
        [[nodiscard]] usize PendingCount() const noexcept { return m_pending.Size(); }

        // When enabled, Ref<T>::Bind routes through BindAsync instead of Bind. A scene load flips
        // this on around ResolveSceneResources (see AsyncBindScope) so the whole scene's resource
        // set decodes on workers; the caller then Pumps to completion (AsyncLoadBatch / a loading
        // screen). Off by default: Ref binds are synchronous.
        void SetAsyncBinds(bool enabled) noexcept { m_asyncBinds = enabled; }
        [[nodiscard]] bool AsyncBindsEnabled() const noexcept { return m_asyncBinds; }

        // Whether a bind of a product type no factory builds is logged, as a host wiring error.
        // Off for a manager that only collects references (a scene's reference scan): it has no
        // factories, and every bind landing unresolved is the answer it wants, not a fault to
        // report.
        void SetReportsMissingFactories(bool enabled) noexcept { m_reportsMissingFactories = enabled; }
        [[nodiscard]] bool ReportsMissingFactories() const noexcept { return m_reportsMissingFactories; }

        // Which ids not in the database are only waiting to be built (the editor: an asset with a
        // source and no cooked product yet). Their binds land Unbuilt without a warning each,
        // since the host reports the wait once; an id it does not name is a broken reference,
        // still warns and lands Failed. Empty (the default): every id the database lacks warns.
        void SetAwaitsBuild(Function<bool(const Guid&)> awaits) { m_awaitsBuild = Move(awaits); }

        /// Raised whenever a handle's product changes (built, rebuilt, loaded, flushed, evicted,
        /// released): a holder that caches what its references resolved to compares it once a frame,
        /// and looks at its references again only when it moved. A reload or a late load swaps the
        /// product behind a reference without touching what holds the reference.
        [[nodiscard]] u64 ProductGeneration() const noexcept { return m_productGeneration; }

        // Rebuilds the product for an already-bound id (e.g. after the source
        // changed on disk) and, transitively, every resource that depends on it.
        // All proxies see the new products. False if `id` is unbound.
        bool Reload(const Guid& id)
        {
            if (m_handles.Find(id) == nullptr)
            {
                return false;
            }
            Array<Guid> visited;
            ReloadRecursive(id, visited);
            // Find it again: the recursive rebuild binds children, growing the handle map, so the
            // pre-reload slot pointer dangles after a rehash.
            RefPtr<ResourceHandle>* handle = m_handles.Find(id);
            return handle != nullptr && (*handle)->Get() != nullptr;
        }

        // The ids that directly depend on `id` (introspection/tooling). Empty if none.
        // (Edges are recorded automatically when a factory Binds a child mid-build; there is no
        // explicit declaration, since every dependency, include resources too, resolves through
        // Bind.)
        [[nodiscard]] Span<const Guid> Dependents(const Guid& id) noexcept
        {
            Array<Guid>* d = m_dependents.Find(id);
            return (d != nullptr) ? Span<const Guid>(d->Data(), d->Size()) : Span<const Guid>{};
        }

        /// Appends every id that was requested (Bind) but has no product: the backing
        /// instance was missing or its factory failed. Editor tooling cooks exactly this
        /// set when a page opens over uncooked content (product guid == source guid, so
        /// an unresolved id is a valid cook root).
        void CollectUnresolved(Array<Guid>& out)
        {
            for (auto& [id, handle] : m_handles)
            {
                if (handle->Get() == nullptr)
                {
                    out.PushBack(id);
                }
            }
        }

        /// Appends the ids reached from `roots`, the roots and what their builds bound in turn,
        /// that were requested but have no product: what a view built over those roots still
        /// misses, including references only a product names (a terrain's splat weights).
        void CollectUnresolvedUnder(Span<const Guid> roots, Array<Guid>& out)
        {
            HashMap<Guid, u8> visited(*m_allocator);
            Array<Guid> queue(*m_allocator);
            for (const Guid& root : roots)
                queue.PushBack(root);
            for (usize head = 0; head < queue.Size(); ++head)
            {
                const Guid id = queue[head];
                if (visited.Contains(id))
                    continue;
                visited.InsertOrAssign(id, u8{1});
                RefPtr<ResourceHandle>* handle = m_handles.Find(id);
                if (handle == nullptr)
                    continue; // never bound: nothing it built, nothing it waits on
                if ((*handle)->Get() == nullptr)
                    out.PushBack(id);
                if (const Array<Guid>* deps = m_dependencies.Find(id))
                    for (const Guid& dep : *deps)
                        queue.PushBack(dep);
            }
        }

        /// Frame tick: ages the graveyard of hot-reloaded-away products and releases the
        /// ones old enough that no in-flight frame can still reference their GPU objects.
        void CollectGarbage()
        {
            // Take the graveyard out of the member first: releasing a product runs its
            // destructor, which can re-enter the manager (a dying composite drops child
            // proxies; bookkeeping may push new graves), and mutating m_graveyard while a loop
            // walks it is a use-after-free.
            Array<Grave> graves = Move(m_graveyard);
            m_graveyard = Array<Grave>{};

            Array<Grave> dropped;
            for (Grave& grave : graves)
            {
                if (grave.framesLeft <= 1)
                {
                    dropped.PushBack(Move(grave));
                    continue;
                }
                grave.framesLeft -= 1;
                m_graveyard.PushBack(Move(grave));
            }
            // Destructors run here, with m_graveyard consistent; re-entrant pushes append
            // to the fresh member array safely.
            dropped.Clear();
            ReleaseUnused();
        }

        /// The collections a resource nothing holds stays loaded for before it is released (0:
        /// never released). A spawn by guid that holds nothing between spawns finds it still
        /// loaded; one left alone this long is unloaded, and a later bind builds it again.
        void SetUnusedFrames(u32 frames) noexcept { m_unusedFrames = frames; }
        [[nodiscard]] u32 UnusedFrames() const noexcept { return m_unusedFrames; }
        [[nodiscard]] usize LoadedCount() const noexcept { return m_handles.Size(); }

        /// Takes a resource out of service because what it was built from is gone (its record
        /// deleted): the handle is marked Failed and KEPT registered, so a held proxy reads null
        /// rather than dangling, and the product is parked for the frames in flight as a reload's
        /// replaced product is. A record that comes back under the same identity revives this same
        /// handle through Reload, and what was built from it keeps its edge, so it rebuilds with
        /// that reload. An identity with no handle is left alone. (Flush, by contrast, leaves the
        /// handle Unloaded, so the next bind quietly rebuilds it.)
        void Evict(const Guid& id)
        {
            RefPtr<ResourceHandle>* found = m_handles.Find(id);
            if (found == nullptr)
            {
                return;
            }
            RefPtr<ResourceHandle> handle = *found;
            // A load in flight would land its product after this and undo it, so it is finished
            // first, as a synchronous bind of it would be.
            if (handle->State() == ResourceState::Pending)
            {
                CompletePending(id);
            }
            ClearForwardDeps(id);
            if (Object* old = handle->Get())
            {
                m_graveyard.PushBack(Grave{RefPtr<Object>(old), kGraveFrames});
            }
            handle->Replace(nullptr);
            ++m_productGeneration; // a holder's product changed
            handle->SetState(ResourceState::Failed);
        }

        /// Products parked for the frames in flight (a reload's or an eviction's), until
        /// CollectGarbage releases them.
        [[nodiscard]] usize GraveyardCount() const noexcept { return m_graveyard.Size(); }

        // Drops the product from a handle without unbinding it; a later Bind/
        // Reload rebuilds it. False if unbound.
        bool Flush(const Guid& id)
        {
            RefPtr<ResourceHandle>* handle = m_handles.Find(id);
            if (handle == nullptr)
            {
                return false;
            }
            (*handle)->Flush();
            ++m_productGeneration; // a holder's product changed
            return true;
        }

    private:
        // A Find that found nothing, said once per path. `typeName`, when given, ends the reason.
        void WarnPathOnce(StringView path, StringView reason, const char* typeName)
        {
            String key(path);
            if (m_warnedPaths.Find(key) != nullptr)
                return;
            m_warnedPaths.InsertOrAssign(Move(key), true);
            if (typeName != nullptr)
                LOG_WARNING(u8"Resource", u8"nothing found at '{}': {} {}", path, reason, typeName);
            else
                LOG_WARNING(u8"Resource", u8"nothing found at '{}': {}", path, reason);
        }

        // Async-load records. CompletedDecode is the self-contained result a worker pushes and Pump
        // finalizes; it carries its own handle and factory, so finalize never has to touch the
        // pending map.
        struct PendingLoad
        {
            RefPtr<ResourceHandle> handle;
            Guid id;
            RefPtr<TaskHandle> task; // the decode; ended once its result is queued
            bool finalized = false;  // product set on main; safe to reap once the task has ended
            u64 serial = 0;          // which load this is: a decode lands only on its own record
            bool superseded = false; // a reload built the product since: the decode is dropped
        };
        struct CompletedDecode
        {
            Guid id;
            u64 serial = 0; // its PendingLoad's
            RefPtr<ResourceHandle> handle;
            IResourceFactory* factory = nullptr;
            RefPtr<Object> decoded; // null => decode failed
            bool ok = false;
        };

        // Builds `id` into the handle; true when there is no instance and the host says the id
        // only waits to be built.
        [[nodiscard]] bool BuildInto(ResourceHandle& handle, TypeId productTypeId, const Guid& id)
        {
            // A rebuild may resolve different children than before; drop the old
            // forward edges so they are re-recorded fresh during this build.
            ClearForwardDeps(id);

            handle.SetProductTypeId(productTypeId);
            // Park the outgoing product instead of destroying it now: GPU products own
            // views/buffers that in-flight frames may still reference. CollectGarbage
            // (ticked by the host once per frame) releases them a few frames later.
            if (Object* old = handle.Get())
            {
                m_graveyard.PushBack(Grave{RefPtr<Object>(old), kGraveFrames});
            }
            handle.Replace(nullptr);
            ++m_productGeneration; // a holder's product changed

            foundation::content::Instance* instance = m_database->GetInstance(id);
            if (instance == nullptr)
            {
                // A broken reference (the id is not in the content DB): name it, since a silent
                // null handle is hard to diagnose. One the host says is only waiting to be built
                // (an editor's first cook) is reported by the host, once, rather than per bind.
                if (m_awaitsBuild && m_awaitsBuild(id))
                {
                    LOG_DEBUG(u8"Resource", u8"bind waits: {} is not built yet", id);
                    return true;
                }
                LOG_WARNING(u8"Resource", u8"bind failed: no content instance for id {}", id);
                return false;
            }

            IResourceFactory* const* factory = m_factories.Find(productTypeId);
            if (factory == nullptr)
            {
                // A host wiring error, not a data error: the product type has no registered
                // IResourceFactory (RegisterStandardFactories or the host forgot AddFactory).
                if (m_reportsMissingFactories)
                {
                    LOG_WARNING(u8"Resource",
                                u8"bind failed: no resource factory registered for the product "
                                u8"type of '{}' ('{}'::'{}') - host is missing an AddFactory",
                                instance->Name(), instance->TypeNamespace(),
                                instance->TypeName());
                }
                return false;
            }

            // While `id` is on the build stack, any Bind() the factory makes is
            // recorded as a dependency of `id` (see Bind).
            m_buildStack.PushBack(id);
            handle.Replace((*factory)->Create(*this, *instance));
            ++m_productGeneration; // a holder's product changed
            m_buildStack.PopBack();
            return false;
        }

        // Kick off an async build: park any old product, mark Pending, submit the pure decode to a
        // worker. Degrades to a synchronous, immediately-settled BuildInto when async is impossible
        // (no task pool, instance or factory, or a factory that does not support async).
        void StartAsyncBuild(const RefPtr<ResourceHandle>& handle, TypeId productTypeId,
                             const Guid& id)
        {
            handle->SetProductTypeId(productTypeId);

            foundation::content::Instance* instance = m_database->GetInstance(id);
            IResourceFactory* const* factorySlot = m_factories.Find(productTypeId);
            IResourceFactory* factory = (factorySlot != nullptr) ? *factorySlot : nullptr;

            if (m_tasks == nullptr || instance == nullptr || factory == nullptr ||
                !factory->SupportsAsync())
            {
                const bool waits = BuildInto(*handle, productTypeId, id);
                SettleSyncState(*handle, waits);
                return;
            }

            // Park the outgoing product (in-flight frames may still read its GPU objects), mark
            // pending, and drop stale forward edges so the rebuild re-records children fresh.
            if (Object* old = handle->Get())
            {
                m_graveyard.PushBack(Grave{RefPtr<Object>(old), kGraveFrames});
            }
            handle->Replace(nullptr);
            ++m_productGeneration; // a holder's product changed
            handle->SetState(ResourceState::Pending);
            ClearForwardDeps(id);

            UniquePtr<PendingLoad> pending = MakeUnique<PendingLoad>(*m_allocator);
            pending->handle = handle;
            pending->id = id;
            pending->serial = ++m_loadSerial;
            const u64 serial = pending->serial;
            PendingLoad* record = pending.Get();
            m_pending.InsertOrAssign(id, Move(pending));
            NoteBurstGrowth();

            // The task captures only thread-safe data: the factory/instance pointers (stable for the
            // load's lifetime), a RefPtr copy of the handle (atomic refcount), and the id by value.
            // It never touches the handle or pending maps, which stay main-thread. Its handle lets
            // WaitAll and the sync-upgrade path wait on this decode; the manager's own Pump
            // finalizes it, so it needs no completion of the pool's.
            record->task = m_tasks->Submit(
                instance->Name(),
                [this, id, serial, jobHandle = handle, factory, instance](TaskContext&) mutable
                {
                    RefPtr<Object> decoded = factory->DecodeStage(*instance);
                    const bool ok = decoded.Get() != nullptr;
                    ScopedLock lock(m_completedMutex);
                    m_completed.PushBack(
                        CompletedDecode{id, serial, Move(jobHandle), factory, Move(decoded), ok});
                    return Status{};
                });
        }

        // Turn one decoded entry into its product on the main thread: FinalizeStage with the id on
        // the build stack (child Binds record dependency edges), settle state, fire OnReady on
        // success, and mark the pending record finalized.
        void FinalizeCompleted(CompletedDecode& entry)
        {
            // A decode whose load was replaced (another load of the id began) or superseded (a
            // reload built the product since) is dropped: landing, it would put back what the
            // newer build replaced.
            UniquePtr<PendingLoad>* current = m_pending.Find(entry.id);
            if (current == nullptr || (*current)->serial != entry.serial || (*current)->superseded)
            {
                if (current != nullptr && (*current)->serial == entry.serial)
                {
                    (*current)->finalized = true;
                }
                return;
            }
            RefPtr<Object> product;
            if (entry.ok)
            {
                m_buildStack.PushBack(entry.id);
                product = entry.factory->FinalizeStage(*this, Move(entry.decoded));
                m_buildStack.PopBack();
            }
            const bool ready = product.Get() != nullptr;
            entry.handle->Replace(product);
            ++m_productGeneration; // a holder's product changed
            entry.handle->SetState(ready ? ResourceState::Ready : ResourceState::Failed);
            if (UniquePtr<PendingLoad>* record = m_pending.Find(entry.id))
            {
                (*record)->finalized = true;
            }
            if (ready)
            {
                entry.handle->FireOnReady();
                // A settling child revives its dependents through the same edge a hot reload
                // uses (recorded when their factory bound this id mid-build): a material built
                // while its textures were still Pending skipped those slots, and the reload
                // rebuilds it now that the child is live, so pop-in composes transitively.
                // Copy the list: Reload binds children, growing maps, which can rehash.
                // The rebuild runs with async binds on whatever the caller's mode: a material
                // reloading for its first texture must not block-complete its other, still
                // pending textures, since a sync Bind of a pending id waits out the decode and
                // finalizes everything decoded so far, nested, stalling for seconds on a large
                // prefab. Pending slots stay skipped; each settle reloads.
                const Span<const Guid> dependentsView = Dependents(entry.id);
                if (!dependentsView.IsEmpty())
                {
                    Array<Guid> dependents;
                    for (const Guid& d : dependentsView)
                    {
                        dependents.PushBack(d);
                    }
                    const bool previousAsync = m_asyncBinds;
                    m_asyncBinds = true;
                    for (const Guid& d : dependents)
                    {
                        (void)Reload(d);
                    }
                    m_asyncBinds = previousAsync;
                }
            }
        }

        // Releases what nothing outside the manager holds (its handle and its product held by the
        // manager alone, and no loaded resource depending on it) once it has gone unused for
        // m_unusedFrames collections. Its product is parked for the frames in flight; releasing a
        // product drops its own proxies and its dependency edges, so its children go in later
        // collections. A dependency holds: a parent may keep only a pointer to what it bound while
        // it was built (an animation graph its clips), trusting the edge to keep it alive.
        void ReleaseUnused()
        {
            if (m_unusedFrames == 0)
            {
                return;
            }
            Array<Guid> release;
            for (auto& [id, handle] : m_handles)
            {
                const Array<Guid>* dependents = m_dependents.Find(id);
                const bool held = handle->RefCount() > 1 || handle->State() == ResourceState::Pending ||
                                  (handle->Get() != nullptr && handle->Get()->RefCount() > 1) ||
                                  m_pending.Find(id) != nullptr || (dependents != nullptr && !dependents->IsEmpty());
                if (held)
                {
                    (void)m_unused.Remove(id);
                    continue;
                }
                const u32* seen = m_unused.Find(id);
                const u32 idle = (seen != nullptr ? *seen : 0u) + 1u;
                m_unused.InsertOrAssign(id, idle);
                if (idle >= m_unusedFrames)
                {
                    release.PushBack(id);
                }
            }
            for (const Guid& id : release)
            {
                (void)m_unused.Remove(id);
                RefPtr<ResourceHandle>* slot = m_handles.Find(id);
                if (slot == nullptr)
                {
                    continue;
                }
                RefPtr<ResourceHandle> handle = *slot;
                ClearForwardDeps(id);
                (void)m_dependencies.Remove(id);
                (void)m_dependents.Remove(id);
                (void)m_handles.Remove(id);
                if (Object* product = handle->Get())
                {
                    m_graveyard.PushBack(Grave{RefPtr<Object>(product), kGraveFrames});
                }
                handle->Flush();
                ++m_productGeneration; // a holder's product changed
            }
        }

        // Block-complete an in-flight async load, then finalize it (a sync Bind of a pending id).
        void CompletePending(const Guid& id)
        {
            if (UniquePtr<PendingLoad>* record = m_pending.Find(id))
            {
                if (m_tasks != nullptr)
                {
                    m_tasks->Wait(*(*record)->task); // a pool of no workers runs it here
                }
            }
            // Finalize this id only. Draining every decoded entry here would make one sync Bind pay
            // for the whole burst's finalizes, GPU uploads included, on the caller's thread; the
            // rest keep their FIFO turn in Pump.
            CompletedDecode entry;
            bool have = false;
            {
                ScopedLock lock(m_completedMutex);
                for (usize i = 0; i < m_completed.Size(); ++i)
                {
                    if (m_completed[i].id == id)
                    {
                        entry = Move(m_completed[i]);
                        m_completed.RemoveAt(i);
                        have = true;
                        break;
                    }
                }
            }
            if (have)
            {
                FinalizeCompleted(entry);
                ReapPending();
                ReportSettledBurst();
                return;
            }
            Pump(1.0e9); // not in the completed queue (a foreign wait raced it): drain
        }

        // A sync build's outcome: its product, else Unbuilt when BuildInto found the id waits to
        // be built, else Failed.
        static void SettleSyncState(ResourceHandle& handle, bool waitsForBuild) noexcept
        {
            if (handle.Get() != nullptr)
                handle.SetState(ResourceState::Ready);
            else
                handle.SetState(waitsForBuild ? ResourceState::Unbuilt : ResourceState::Failed);
        }

        // 0-worker fallback: run one not-yet-run queued decode here (the pool's Wait runs its queue
        // on this thread). False when no undriven decode remains.
        bool DriveOneInlineDecode()
        {
            for (auto& [id, record] : m_pending)
            {
                (void)id;
                if (!record->finalized && !record->task->IsEnded())
                {
                    m_tasks->Wait(*record->task);
                    return true;
                }
            }
            return false;
        }

        // A burst is the span from the first async bind while none was in flight to the Pump
        // that drains the last one: a scene open queues hundreds of binds in one frame and they
        // settle over the next seconds. The peak is sampled at bind time (a pump may finalize
        // and reap part of a burst before it looks) and reported once, when the set empties.
        void NoteBurstGrowth()
        {
            if (!m_burstActive)
            {
                m_burstActive = true;
                m_burstClock = Stopwatch::StartNew();
                m_burstPeak = 0;
            }
            if (m_pending.Size() > m_burstPeak)
            {
                m_burstPeak = m_pending.Size();
            }
        }
        void ReportSettledBurst()
        {
            if (m_pending.IsEmpty() && m_burstActive)
            {
                m_burstActive = false;
                LOG_INFO(u8"Resource", u8"async loads settled: {} in flight at the peak, {} ms",
                         m_burstPeak, static_cast<i64>(m_burstClock.Elapsed().AsMilliseconds()));
            }
        }
        // Free finalized pending records whose decode has ended. Finalized alone is not enough: the
        // worker queues its result under m_completedMutex and is still releasing it when the main
        // thread can already take the result, so a record (and with the last one, the manager the
        // destructor would then free) waits until the pool has seen the task end.
        void ReapPending()
        {
            Array<Guid> reap;
            for (auto& [id, record] : m_pending)
            {
                if (record->finalized && record->task->IsEnded())
                {
                    reap.PushBack(id);
                }
            }
            for (const Guid& id : reap)
            {
                m_pending.Remove(id);
            }
        }

        void AssertMainThread() const noexcept
        {
            DIAGNOSTIC_ASSERT_MSG(Thread::CurrentId() == m_mainThreadId,
                                "ResourceManager async finalize/pump must run on the main thread");
        }

        // Rebuild `id`, then transitively every resource that depends on it. The
        // visited list guards against cycles; dependents are snapshotted because a
        // dependent's rebuild mutates m_dependents[id] (it clears and re-records its edges).
        void ReloadRecursive(const Guid& id, Array<Guid>& visited)
        {
            for (const Guid& v : visited)
            {
                if (v == id)
                {
                    return;
                }
            }
            visited.PushBack(id);

            if (RefPtr<ResourceHandle>* slot = m_handles.Find(id))
            {
                // Held, not the slot: the rebuild's child binds may rehash the map.
                RefPtr<ResourceHandle> handle = *slot;
                // A decode in flight read the content before this reload: it is cancelled, or it
                // would land after the rebuild and put the old product back. Cancelled rather than
                // waited for, so a dependent reloading as a child settles never stalls on its own
                // decode.
                if (UniquePtr<PendingLoad>* pending = m_pending.Find(id))
                {
                    (*pending)->superseded = true;
                }
                const bool waits = BuildInto(*handle, handle->ProductTypeId(), id);
                SettleSyncState(*handle, waits); // an evicted handle revives Ready; a failed rebuild reads Failed
            }

            Array<Guid> dependents;
            if (Array<Guid>* d = m_dependents.Find(id))
            {
                for (const Guid& g : *d)
                {
                    dependents.PushBack(g);
                }
            }
            for (const Guid& dep : dependents)
            {
                ReloadRecursive(dep, visited);
            }
        }

        void RecordDependency(const Guid& dependent, const Guid& dependency)
        {
            if (dependent == dependency)
            {
                return;
            }
            AddEdgeUnique(m_dependencies, dependent, dependency);
            AddEdgeUnique(m_dependents, dependency, dependent);
        }

        // Drop `id`'s outgoing edges (and the matching reverse entries).
        void ClearForwardDeps(const Guid& id)
        {
            Array<Guid>* deps = m_dependencies.Find(id);
            if (deps == nullptr)
            {
                return;
            }
            for (const Guid& d : *deps)
            {
                if (Array<Guid>* rev = m_dependents.Find(d))
                {
                    for (usize i = 0; i < rev->Size(); ++i)
                    {
                        if ((*rev)[i] == id)
                        {
                            rev->RemoveAt(i);
                            break;
                        }
                    }
                }
            }
            deps->Clear();
        }

        static void AddEdgeUnique(HashMap<Guid, Array<Guid>>& map, const Guid& key,
                                  const Guid& value)
        {
            Array<Guid>* arr = map.Find(key);
            if (arr == nullptr)
            {
                map.InsertOrAssign(key, Array<Guid>{});
                arr = map.Find(key);
            }
            for (const Guid& g : *arr)
            {
                if (g == value)
                {
                    return;
                }
            }
            arr->PushBack(value);
        }

        IAllocator* m_allocator;
        foundation::content::IContentDatabase* m_database;
        HashMap<TypeId, IResourceFactory*> m_factories;
        HashMap<Guid, RefPtr<ResourceHandle>> m_handles;
        HashMap<String, bool> m_warnedPaths; // the content paths a Find warned about, each once
        HashMap<Guid, Array<Guid>> m_dependencies; // id -> resources it depends on
        HashMap<Guid, Array<Guid>> m_dependents;   // id -> resources that depend on it
        Array<Guid> m_buildStack;                  // ids currently building (auto-edge source)

        // --- async load bookkeeping; PendingLoad/CompletedDecode declared above ---
        TaskPool* m_tasks = nullptr; // the decodes' pool (null = sync-only)
        u64 m_mainThreadId = 0;      // thread that constructs/pumps; async finalize must run here
        bool m_asyncBinds = false;   // Ref<T>::Bind routes through BindAsync while set
        bool m_reportsMissingFactories = true; // off: a collector, quiet on a missing factory
        Function<bool(const Guid&)> m_awaitsBuild;   // ids that only wait to be built (no warning)
        HashMap<Guid, UniquePtr<PendingLoad>> m_pending; // main-thread only (heap-stable Counter)
        bool m_burstActive = false;  // ReportSettledBurst: a burst of async loads is in flight
        usize m_burstPeak = 0;
        Stopwatch m_burstClock;
        Mutex m_completedMutex;                          // guards m_completed (worker <-> main)
        Array<CompletedDecode> m_completed;              // FIFO decode results, drained by Pump

        static constexpr u32 kGraveFrames = 8; // > max frames in flight, comfortably
        struct Grave
        {
            RefPtr<Object> product;
            u32 framesLeft = 0;
        };
        Array<Grave> m_graveyard;
        u64 m_loadSerial = 0; // PendingLoad::serial
        HashMap<Guid, u32> m_unused; // collections each unheld resource has gone unused
        u64 m_productGeneration = 0; // ProductGeneration
        u32 m_unusedFrames = 600;    // SetUnusedFrames: about ten seconds at sixty frames // hot-reloaded-away products awaiting release
    };

    template <typename T>
    void Ref<T>::Bind(ResourceManager& manager)
    {
        if (!id.IsNil())
        {
            // Route through BindAsync when the manager is in async-bind mode (scene load); the
            // proxy is null (Pending) until Pump finalizes it, which Proxy already tolerates.
            m_proxy = manager.AsyncBindsEnabled() ? manager.BindAsync<T>(id) : manager.Bind<T>(id);
        }
        else
        {
            // Cleared: what it named lets go (a direct override, code's own, stays).
            m_proxy = Proxy<T>{};
        }
    }

    // RAII: turn on async Ref binds for a scope (e.g. around ResolveSceneResources), restoring the
    // previous mode on exit even on an early return. Nesting-safe (saves/restores the prior value).
    class AsyncBindScope
    {
    public:
        explicit AsyncBindScope(ResourceManager& manager) noexcept
            : m_manager(&manager), m_previous(manager.AsyncBindsEnabled())
        {
            manager.SetAsyncBinds(true);
        }
        ~AsyncBindScope() { m_manager->SetAsyncBinds(m_previous); }
        AsyncBindScope(const AsyncBindScope&) = delete;
        AsyncBindScope& operator=(const AsyncBindScope&) = delete;

    private:
        ResourceManager* m_manager;
        bool m_previous;
    };

    // Loading-screen helper: after issuing a batch of async binds (e.g. a scene resolve under an
    // AsyncBindScope), Snapshot() records the outstanding count as the batch total, then Progress()
    // reports 0..1 as loads finalize. Step() pumps within a per-frame budget; WaitComplete() blocks
    // to the end (non-interactive loading screen, tests). Remaining() reads the manager's total
    // pending, so for accurate progress the manager should be dedicated to this batch (the usual
    // scene-load case); unrelated concurrent async loads would skew it.
    class AsyncLoadBatch
    {
    public:
        explicit AsyncLoadBatch(ResourceManager& manager) noexcept : m_manager(&manager) {}

        void Snapshot() noexcept { m_total = m_manager->PendingCount(); }

        [[nodiscard]] usize Total() const noexcept { return m_total; }
        [[nodiscard]] usize Remaining() const noexcept { return m_manager->PendingCount(); }
        [[nodiscard]] bool IsComplete() const noexcept { return m_manager->PendingCount() == 0; }

        [[nodiscard]] f32 Progress() const noexcept
        {
            const usize remaining = m_manager->PendingCount();
            if (m_total == 0 || remaining == 0)
            {
                return 1.0f;
            }
            const usize done = (remaining >= m_total) ? 0u : (m_total - remaining);
            return static_cast<f32>(done) / static_cast<f32>(m_total);
        }

        // Finalize completed loads within the budget; returns true once the batch is complete.
        bool Step(f64 budgetSeconds = 0.002)
        {
            m_manager->Pump(budgetSeconds);
            return IsComplete();
        }

        // Block until every outstanding load has finalized.
        void WaitComplete() { m_manager->WaitAll(); }

    private:
        ResourceManager* m_manager;
        usize m_total = 0;
    };

    // =======================================================================
    // Resource composition. A resource library declares its module: its type registration and,
    // per factory, a description (product, cooked form, the service it needs beyond an allocator,
    // and how to create it). A composition creates the factories it can, owns them
    // (ResourceFactorySet) and registers them into a manager. Nobody collects factories by hand; a
    // factory belongs to the resource it produces, and a domain that names the resource module
    // brings the factory.
    // =======================================================================

    /// What a factory may need beyond an allocator (a GPU device, a shader system), asked for
    /// by type: TypeOf<T>().id, process-single and stable across shared libraries. The host
    /// answers what it has; a factory whose service is absent is not created, and the set says so.
    class IResourceServices
    {
    public:
        virtual ~IResourceServices() = default;
        /// The service instance for `type`, or null when this host has none.
        [[nodiscard]] virtual void* Service(TypeId type) const noexcept = 0;
        template <typename T>
        [[nodiscard]] T* Get() const noexcept
        {
            return static_cast<T*>(Service(TypeOf<T>().id));
        }
    };

    /// A host with nothing to offer (headless tools): every gated factory is skipped.
    class NoResourceServices final : public IResourceServices
    {
    public:
        [[nodiscard]] void* Service(TypeId) const noexcept override { return nullptr; }
    };

    /// A host's services, by type: `Add<T>(&instance)` for each service it has (a device, a shader
    /// system), answered to any factory that asks for T. The one implementation every host needs.
    class ResourceServiceTable final : public IResourceServices
    {
    public:
        template <typename T>
        void Add(T* instance)
        {
            if (instance != nullptr)
            {
                m_services.PushBack(Entry{TypeOf<T>().id, static_cast<void*>(instance)});
            }
        }
        [[nodiscard]] void* Service(TypeId type) const noexcept override
        {
            for (const Entry& entry : m_services)
            {
                if (entry.type == type)
                {
                    return entry.instance;
                }
            }
            return nullptr;
        }

    private:
        struct Entry
        {
            TypeId type;
            void* instance;
        };
        Array<Entry> m_services;
    };

    /// What a factory is before one exists: a constant, readable without constructing anything
    /// (the scene format reference joins on `product` and `cooked`). `service` names the type
    /// the factory needs beyond an allocator (null for most); `create` returns null when that
    /// service is absent from the host.
    struct ResourceFactoryDesc
    {
        const TypeInfo* (*product)();
        const TypeInfo* (*cooked)();
        const TypeInfo* (*service)();
        UniquePtr<IResourceFactory> (*create)(IAllocator& allocator, const IResourceServices& services);
        /// The further cooked forms the factory reads beside `cooked`, by index, null past the
        /// last (a render texture's record beside a texture's): each is another asset type the
        /// product is made from. Null when there are none.
        const TypeInfo* (*alsoCooked)(usize index) = nullptr;
        /// Whether `cooked` is an authored record nothing cooks (a prefab's document), the factory
        /// reading it as stored (IResourceFactory::ReadsAuthoredRecord): its records are the assets
        /// a reference to the product names, where a cooked form's are the assets that build it.
        bool authoredRecord = false;

        /// `cooked`, then every `alsoCooked` form.
        template <typename Visit>
        void ForEachCooked(Visit&& visit) const
        {
            visit(cooked());
            if (alsoCooked != nullptr)
            {
                for (usize i = 0; const TypeInfo* type = alsoCooked(i); ++i)
                {
                    visit(type);
                }
            }
        }
    };

    /// A description for a factory constructed from the allocator alone (`Factory(IAllocator&)`).
    template <typename Product, typename Cooked, typename Factory>
    [[nodiscard]] constexpr ResourceFactoryDesc FactoryWithAllocator() noexcept
    {
        return ResourceFactoryDesc{
            []() -> const TypeInfo* { return &Product::StaticType(); },
            []() -> const TypeInfo* { return &Cooked::StaticType(); },
            nullptr,
            [](IAllocator& allocator, const IResourceServices&) -> UniquePtr<IResourceFactory>
            { return MakeUnique<Factory>(allocator, allocator); }};
    }

    /// A description for a default-constructed factory (it allocates from nothing the host owns).
    template <typename Product, typename Cooked, typename Factory>
    [[nodiscard]] constexpr ResourceFactoryDesc FactoryByDefault() noexcept
    {
        return ResourceFactoryDesc{
            []() -> const TypeInfo* { return &Product::StaticType(); },
            []() -> const TypeInfo* { return &Cooked::StaticType(); },
            nullptr,
            [](IAllocator& allocator, const IResourceServices&) -> UniquePtr<IResourceFactory>
            { return MakeUnique<Factory>(allocator); }};
    }

    /// A description for a factory that needs a host `Service` (`Factory(IAllocator&, Service&)`):
    /// created only when the host answers for `TypeOf<Service>()`.
    template <typename Product, typename Cooked, typename Factory, typename Service>
    [[nodiscard]] constexpr ResourceFactoryDesc FactoryWithService() noexcept
    {
        return ResourceFactoryDesc{
            []() -> const TypeInfo* { return &Product::StaticType(); },
            []() -> const TypeInfo* { return &Cooked::StaticType(); },
            []() -> const TypeInfo* { return &TypeOf<Service>(); },
            [](IAllocator& allocator, const IResourceServices& services) -> UniquePtr<IResourceFactory>
            {
                Service* service = services.Get<Service>();
                if (service == nullptr)
                {
                    return UniquePtr<IResourceFactory>{};
                }
                return MakeUnique<Factory>(allocator, allocator, *service);
            }};
    }

    /// A description for a factory that uses a host `Service` when there is one but works without
    /// (`Factory(IAllocator&, Service*)`, the pointer null in a host without it): created in every
    /// host, so not gated (`service` null).
    template <typename Product, typename Cooked, typename Factory, typename Service>
    [[nodiscard]] constexpr ResourceFactoryDesc FactoryWithOptionalService() noexcept
    {
        return ResourceFactoryDesc{
            []() -> const TypeInfo* { return &Product::StaticType(); },
            []() -> const TypeInfo* { return &Cooked::StaticType(); },
            nullptr,
            [](IAllocator& allocator, const IResourceServices& services) -> UniquePtr<IResourceFactory>
            { return MakeUnique<Factory>(allocator, allocator, services.Get<Service>()); }};
    }

    /// One resource library's declaration: an id, its type registration (idempotent; null when
    /// the library has none of its own) and its factory descriptions. Declared `inline constexpr`
    /// in the library's interface: a constant table, duplicated per image without harm.
    struct ResourceModule
    {
        StringView id;
        void (*registerTypes)();
        const ResourceFactoryDesc* factories;
        usize factoryCount;

        [[nodiscard]] Span<const ResourceFactoryDesc> Factories() const noexcept
        {
            return Span<const ResourceFactoryDesc>{factories, factoryCount};
        }
        void RegisterTypes() const
        {
            if (registerTypes != nullptr)
            {
                registerTypes();
            }
        }
    };

    /// The factories a composition created, owned here. `Create` is idempotent by product type:
    /// a second call with richer services fills what the first skipped and creates nothing twice.
    class ResourceFactorySet
    {
    public:
        /// Creates every description of `modules` whose product is not yet in the set and whose
        /// service (if any) `services` answers; the rest are recorded under Skipped().
        void Create(Span<const ResourceModule* const> modules, IAllocator& allocator,
                    const IResourceServices& services)
        {
            for (const ResourceModule* module : modules)
            {
                for (const ResourceFactoryDesc& desc : module->Factories())
                {
                    const TypeInfo* product = desc.product != nullptr ? desc.product() : nullptr;
                    if (product == nullptr || Has(product->id))
                    {
                        Forget(desc);
                        continue;
                    }
                    UniquePtr<IResourceFactory> factory =
                        desc.create != nullptr ? desc.create(allocator, services)
                                               : UniquePtr<IResourceFactory>{};
                    if (factory.Get() == nullptr)
                    {
                        Remember(desc);
                        continue;
                    }
                    Forget(desc);
                    m_factories.PushBack(Move(factory));
                }
            }
        }
        /// Registers every created factory into `manager` (non-owning, as AddFactory is).
        void Register(ResourceManager& manager) const
        {
            for (const UniquePtr<IResourceFactory>& factory : m_factories)
            {
                manager.AddFactory(factory.Get());
            }
        }
        template <typename Fn>
        void ForEach(Fn&& fn) const
        {
            for (const UniquePtr<IResourceFactory>& factory : m_factories)
            {
                fn(*factory);
            }
        }
        [[nodiscard]] usize Count() const noexcept { return m_factories.Size(); }
        /// Destroys the factories `module` describes and forgets the ones it skipped, the inverse
        /// of Create for one module: its library is going, and the set keeps nothing of it. A
        /// manager they were registered into takes them out first (ResourceManager::RemoveFactory).
        void Remove(const ResourceModule& module)
        {
            for (const ResourceFactoryDesc& desc : module.Factories())
            {
                Forget(desc);
                const TypeInfo* product = desc.product != nullptr ? desc.product() : nullptr;
                if (product == nullptr)
                {
                    continue;
                }
                for (usize i = 0; i < m_factories.Size(); ++i)
                {
                    if (m_factories[i]->ProductType()->id == product->id)
                    {
                        m_factories.RemoveAt(i);
                        break;
                    }
                }
            }
        }
        /// Destroys every factory (a host does this while the device its factories used is alive).
        void Clear()
        {
            m_factories.Clear();
            m_skipped.Clear();
        }
        [[nodiscard]] bool Has(TypeId productId) const noexcept
        {
            for (const UniquePtr<IResourceFactory>& factory : m_factories)
            {
                if (factory->ProductType()->id == productId)
                {
                    return true;
                }
            }
            return false;
        }
        /// The descriptions the last Create calls could not honour (their `service` says why).
        [[nodiscard]] Span<const ResourceFactoryDesc* const> Skipped() const noexcept
        {
            return Span<const ResourceFactoryDesc* const>{m_skipped.Data(), m_skipped.Size()};
        }

    private:
        void Remember(const ResourceFactoryDesc& desc)
        {
            for (const ResourceFactoryDesc* known : m_skipped)
            {
                if (known == &desc)
                {
                    return;
                }
            }
            m_skipped.PushBack(&desc);
        }
        void Forget(const ResourceFactoryDesc& desc)
        {
            for (usize i = 0; i < m_skipped.Size(); ++i)
            {
                if (m_skipped[i] == &desc)
                {
                    m_skipped.RemoveAt(i);
                    return;
                }
            }
        }

        Array<UniquePtr<IResourceFactory>> m_factories;
        Array<const ResourceFactoryDesc*> m_skipped;
    };
}

export namespace foundation::resource
{
    /// The application's current resource manager, which it offers its subsystems on their manager
    /// (RegisterService): a getter, since the manager changes with the project. Null between
    /// projects.
    struct ApplicationResources
    {
        foundation::core::Function<ResourceManager*()> current;
    };
}
