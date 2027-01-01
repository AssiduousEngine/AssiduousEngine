// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Cook - the `editor.cook` module.
//
// The incremental cook driver. One rule decides everything: an asset's recipe hash is
// H(source envelope bytes, each source file's content, builder version, recipe of each
// content-read dependency), folded in order into a single u64, and an asset is dirty when its
// product is missing or the hash does not match. Deterministic across machines and checkouts:
// content hashes decide, and stat (size, mtime) is only a memo to skip re-hashing untouched
// files, persisted in the pipeline DB at .cache/cook.db.
//
// Plan() walks the source DB, routes instances to builders, and computes recipes (memoized file
// hashes, read-dependency chaining with a cycle guard), giving the dirty set in dependency order
// and an orphan sweep (records whose source is gone have their products deleted).
// Execute() cooks the dirty items, in parallel within dependency levels on the JobSystem,
// writing products into the cooked DB with the product guid equal to the source guid, then
// persists the pipeline DB. A failed build keeps the last good product and marks the record failed.
//
// The pipeline DB is one binary file, written whole through the cache mount; corruption or a
// version mismatch degrades to a full re-plan: never wrong output, only wasted work.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module pipeline.cook;

import foundation.core;
import foundation.content;
import foundation.vfs;
import pipeline.core;

using namespace foundation::core;

export namespace pipeline
{
    namespace content = foundation::content;
    namespace vfs = foundation::vfs;

    // === Pipeline DB ===

    /// Per-file memo: content hash and the stat that validated it.
    struct CookFileMemo
    {
        String path; // sources-mount-relative
        u64 size = 0;
        i64 modifiedTime = 0;
        u64 contentHash = 0;
        // When the hash was taken (unix seconds). A file modified in that second, or after, may
        // have changed after the hash with the same size and time, so its memo is not trusted.
        i64 hashedAt = 0;
    };

    /// What a builder's scan found in an asset, kept with the envelope it was read from (its size,
    /// last write and hash): a later plan takes it again while the envelope is unchanged, without
    /// reading the asset (IAssetBuilder::ScanReadsOnlyTheAsset). The envelope's hash and the
    /// declared streams' hashes are kept for every asset, the scan only where its builder allows.
    struct CookScanMemo
    {
        CookFileMemo envelope;           // path empty: nothing kept (a mount that cannot stat)
        bool kept = false;               // the scan below may be taken again
        String fileName;                 // the asset's own source file
        Array<String> files;             // AssetDependencies::files
        Array<String> streams;           // AssetDependencies::sourceStreams
        Array<Guid> reads;
        Array<Guid> references;
        Array<CookFileMemo> streamMemos; // each declared stream's sidecar, by stream name
    };

    /// One source asset's last cook.
    struct CookRecord
    {
        Guid source;
        u64 recipeHash = 0;
        bool failed = false;
        // Not built, through no fault of its own: its builder said what it needs is not here (a
        // script whose language's plugin is not loaded). Clean while its recipe holds, which carries
        // what the builder waits for (IAssetBuilder::Build), so it builds once that is here; not a
        // failure.
        bool skipped = false;
        Array<CookFileMemo> files;
        Array<Guid> reads;
        Array<Guid> references;
        CookScanMemo scan; // what planning last learnt from the asset's envelope
    };

    inline void Serialize(ISerializer& ar, CookFileMemo& m)
    {
        foundation::core::Serialize(ar, "path", m.path);
        foundation::core::Serialize(ar, "size", m.size);
        foundation::core::Serialize(ar, "mtime", m.modifiedTime);
        foundation::core::Serialize(ar, "hash", m.contentHash);
        foundation::core::Serialize(ar, "hashedAt", m.hashedAt);
    }

    inline void Serialize(ISerializer& ar, CookScanMemo& m)
    {
        Serialize(ar, m.envelope);
        foundation::core::Serialize(ar, "kept", m.kept);
        foundation::core::Serialize(ar, "fileName", m.fileName);
        foundation::core::Serialize(ar, "files", m.files);
        foundation::core::Serialize(ar, "streams", m.streams);
        foundation::core::Serialize(ar, "reads", m.reads);
        foundation::core::Serialize(ar, "references", m.references);
        foundation::core::Serialize(ar, "streamMemos", m.streamMemos);
    }

    /// The persisted pipeline state (.cache/cook.db): source Guid -> CookRecord.
    class CookDb
    {
    public:
        // The allocator (required; the owner decides) backs the cook records.
        explicit CookDb(IAllocator& allocator) noexcept : m_allocator(&allocator) {}

        static constexpr u32 kVersion = 4; // 2: a file memo records when it was hashed; 3: a record says it was skipped; 4: a record keeps its scan
        // Annotated on the member, not the class: dllexport on a class emits every
        // implicit member (CookDb holds move-only UniquePtr storage, so its copy constructor is
        // deleted) and flags each non-exported member type C4251.
        static constexpr ENGINE_EXPORT_DATA StringView kDefaultName = u8"cook.db";

        [[nodiscard]] CookRecord* Find(const Guid& source);

        CookRecord& Upsert(const Guid& source);

        void Remove(const Guid& source);

        void ForEach(const Function<void(const CookRecord&)>& fn) const;

        [[nodiscard]] usize Count() const noexcept { return m_storage.Size(); }

        /// Load from the cache mount. A missing, corrupt or mismatched file gives an empty DB (full re-plan).
        void Load(vfs::IFileSystem& cache, StringView name = kDefaultName);

        [[nodiscard]] Status Save(vfs::IFileSystem& cache, StringView name = kDefaultName) const;

    private:
        static void SerializeRecord(ISerializer& ar, CookRecord& r);
        IAllocator* m_allocator;

        HashMap<Guid, CookRecord*> m_records;
        Array<UniquePtr<CookRecord>> m_storage;
    };

    // === Recipe hashing ===

    namespace detail
    {
        // Ordered fold: every field is tagged so reorderings and offsets can't cancel out,
        // as they can in a commutative sum.
        inline u64 FoldHash(u64 seed, u64 tag, u64 value)
        {
            u64 h = seed;
            h = HashBytes(&tag, sizeof(tag), h);
            h = HashBytes(&value, sizeof(value), h);
            return h;
        }

        inline u64 HashStream(IStream& stream)
        {
            byte chunk[64 * 1024];
            u64 h = HashBytes(nullptr, 0);
            for (;;)
            {
                const u64 read = stream.Read(chunk, sizeof(chunk));
                if (read == 0)
                {
                    break;
                }
                h = HashBytes(chunk, static_cast<usize>(read), h);
            }
            return h;
        }
    }

    // === Plan and Execute ===

    struct CookItem
    {
        Guid source;
        String path; // source instance path (progress display and product placement)
        IAssetBuilder* builder = nullptr;
        RefPtr<ISerializable> asset; // deserialized source object (kept for Build)
        u64 recipeHash = 0;
        AssetDependencies deps;
        CookScanMemo scan; // kept in the record once the item cooks
        i32 level = 0; // dependency depth (items cook level-by-level, parallel within)
        foundation::content::Instance* product = nullptr; // pre-created serially before workers run
        foundation::content::Instance* sourceInstance = nullptr; // snapshotted in PrepareProducts
        bool code = false; // a code record (CookDriver::SetCode): it has no source instance
        bool copiedForward = false; // filled in PrepareProducts: invariant product carried from host
    };

    struct CookPlan
    {
        Array<CookItem> dirty;       // in dependency order (level ascending)
        Array<Guid> orphans;         // records whose source is gone; their products are swept
        usize orphansSweptCount = 0; // filled by PrepareProducts
        usize upToDate = 0;
        usize unbuildable = 0; // instances of a type no builder builds and none stages as it is:
                               // nothing can cook them, and an export ships without them
        usize staged = 0;      // instances of a type staged as it is rather than built (scenes and
                               // prefabs, whose streams ship as the sources hold them)
        usize unreadable = 0;  // instances with a builder whose source did not read (an unknown type,
                               // another data version, not an Asset): they cannot cook, and an
                               // export would ship without them
        Array<Guid> reachable; // PlanFor only: the roots and their whole dependency closure (every
                               // visited guid, clean or dirty, buildable or not), the reachable
                               // set export pruning ships. Empty for a whole-project Plan().
        usize heldBack = 0;    // Plan with a held-back set (SetHeldBack): records left unplanned,
                               // being neither reached nor cooked before
    };

    /// What one item's build came to.
    enum class CookItemOutcome : u8
    {
        Built,
        Failed,
        Skipped, // its builder said what it needs is not here (ErrorCode::Unavailable)
    };

    struct CookProgress
    {
        // (done, total, sourcePath, outcome) after each item completes.
        Function<void(usize, usize, StringView, CookItemOutcome)> onItem;
    };

    struct CookStats
    {
        usize cooked = 0;
        usize failed = 0;
        usize skipped = 0;          // not built, no fault of their own (ErrorCode::Unavailable: a plugin not loaded)
        usize copiedForward = 0;    // invariant products carried from the host DB (variant cook)
        usize orphansSwept = 0;     // (CookPlan carries the swept count from PrepareProducts)
        Array<Guid> cookedProducts; // successfully (re)built or copied products, for hot reload
    };

    class CookDriver
    {
    public:
        CookDriver(IAllocator& allocator, content::ContentDatabase& sourceDb,
                   content::ContentDatabase& cookedDb, BuilderRegistry& builders,
                   vfs::IFileSystem* sourcesMount, vfs::IFileSystem* cacheMount,
                   JobSystem* jobs = nullptr)
            : m_allocator(&allocator), m_sourceDb(&sourceDb), m_cookedDb(&cookedDb),
              m_builders(&builders),
              m_sources(sourcesMount), m_cache(cacheMount), m_jobs(jobs)
        {
            if (m_cache != nullptr)
            {
                m_db.Load(*m_cache);
            }
        }

        [[nodiscard]] CookDb& Db() noexcept { return m_db; }

        /// The export target this driver cooks for (default HostTarget()).
        /// Salts the recipe of variant builders (so a texture recooks per target) and is handed to
        /// every Build() through AssetBuildContext::target. Set before Plan() and Execute().
        void SetTarget(const CookTarget& target) { m_target = target; }
        [[nodiscard]] const CookTarget& Target() const noexcept { return m_target; }

        /// Enable platform-invariant copy-forward: when cooking a per-target DB,
        /// an invariant product whose recipe matches the host DB's record is copied from `hostCookedDb`
        /// instead of being recooked. `hostRecords` is the host DB's already-loaded cook.db (its
        /// recipe hashes gate the copy). Leave unset (the default) for a normal single-DB cook.
        void SetCopyForwardSource(content::ContentDatabase& hostCookedDb, CookDb& hostRecords)
        {
            m_hostCookedDb = &hostCookedDb;
            m_hostRecords = &hostRecords;
        }

        /// Records a whole-project Plan() holds back (a plugin's content in the editor): one is
        /// planned only when the dependencies of what is planned reach it, or when it has a cook
        /// record (it cooked before, reached or shown), which keeps it fresh. PlanFor plans what it
        /// is asked for whatever this says. Empty (the default), nothing is held back.
        void SetHeldBack(Function<bool(const content::Instance&)> heldBack) { m_heldBack = Move(heldBack); }
        /// Records a held-back Plan() treats as reached though nothing it plans refers to them (what
        /// the project's or a plugin's settings name), with what they reach in turn.
        void SetHeldBackRoots(Array<Guid> roots) { m_heldBackRoots = Move(roots); }

        /// The project's code, as records to build beside the content's (CodeRecord): each plans,
        /// cooks and is swept as a content record is, under the id what names it makes, with the
        /// record's own bytes where a content record's envelope is hashed. A snapshot the caller
        /// takes (on the thread that owns the registries) before planning. Empty (the default): none.
        void SetCode(Array<CodeRecord> code);

        /// A value folded into each record's recipe (a plugin's version, for its content), so a
        /// change to it cooks the record again. Empty (the default), or a salt of 0, folds nothing.
        void SetRecipeSalt(Function<u64(const content::Instance&)> salt) { m_recipeSalt = Move(salt); }

        /// Scoped plan: the requested roots plus their dependency closure (reads and
        /// references, transitively, so a material's textures cook with it). `force` re-cooks
        /// the roots regardless of cleanliness; closure deps keep the normal clean check.
        /// No orphan sweep (that is a whole-project concern). Lets huge projects cook one
        /// group or asset at a time instead of everything at once.
        [[nodiscard]] CookPlan PlanFor(Span<const Guid> roots, bool force = false);

        /// Compute the dirty set and orphans. `force` marks every buildable instance dirty.
        [[nodiscard]] CookPlan Plan(bool force = false);

    private:
        // A record the cook builds from: a content instance, or a code record (SetCode).
        struct SourceRef
        {
            content::Instance* instance = nullptr;
            const CodeRecord* code = nullptr;

            [[nodiscard]] explicit operator bool() const noexcept { return instance != nullptr || code != nullptr; }
            [[nodiscard]] Guid Id() const { return instance != nullptr ? instance->Id() : code->id; }
            [[nodiscard]] String Path() const { return instance != nullptr ? instance->Path() : code->path; }
            [[nodiscard]] StringView TypeName() const
            {
                return instance != nullptr ? instance->TypeName()
                                           : StringView(reinterpret_cast<const utf8char*>(code->asset->GetType()->name));
            }
        };

        /// Scan one source and append it to the plan when dirty (or forced).
        /// `outDeps` (optional) receives its dependencies even when clean, since PlanFor walks
        /// the closure through clean items too.
        void PlanSource(const SourceRef& source, bool force, CookPlan& plan,
                        HashMap<Guid, i32>& levels, AssetDependencies* outDeps);

    public:
        /// Cook the plan. Items run level-by-level; within a level in parallel when a
        /// JobSystem was provided. Persists the pipeline DB at the end.
        /// Single-threaded callers (CLI, tests): Prepare and builds back to back.
        CookStats Execute(CookPlan& plan, const CookProgress* progress = nullptr);

        /// Phase 1, which must run on the thread that owns the content DBs (the editor's main
        /// thread): sweeps orphans, pre-creates product instances, and snapshots the source
        /// instance pointers the builds need. The DBs' group trees and GUID indices are not
        /// thread-safe; doing any of this on the cook worker races main-thread imports,
        /// deletes, and resource loads (planning or sweeping on the worker while the main thread
        /// mutates the DBs produces garbage deserialization).
        void PrepareProducts(CookPlan& plan);

        /// Phase 2, worker-safe: builds only. No DB queries (every instance pointer was
        /// snapshotted by PrepareProducts); workers read source/product instances they were
        /// handed and write their own product's files.
        CookStats ExecuteBuilds(CookPlan& plan, const CookProgress* progress = nullptr);

    private:
        static void CollectInstances(content::Group* group, Array<content::Instance*>& out);
        // The record `id`: the content database's, else the code's.
        [[nodiscard]] SourceRef FindSource(const Guid& id) const;

        // A code record's own bytes (its serialized form and type), hashed where an envelope's are.
        [[nodiscard]] u64 HashRecord(ISerializable& record) const;


        // Content hash of one source file through the mount, memoized by (size, mtime) against
        // the previous record when the mount supports stat.
        [[nodiscard]] u64 HashSourceFile(StringView path, const CookRecord* previous,
                                         Array<CookFileMemo>& outMemos);

        // What planning knows of one asset: its scan, its envelope's hash and its declared streams'
        // hashes, from its record while its envelope is unchanged, else read. No object is kept,
        // so a plan's memory does not grow with the project: a dirty item reads its object again.
        struct PlannedScan
        {
            bool readable = true; // false: the asset did not read (an unknown type, another version)
            bool notAsset = false;
            String fileName;
            AssetDependencies deps;
            u64 envelopeHash = 0;
            Array<u64> streamHashes; // deps.sourceStreams', in order
            CookScanMemo memo;       // what to keep in the record
        };

        // The asset's scan for this plan, worked out once per plan.
        [[nodiscard]] const PlannedScan& ScanOf(const SourceRef& source, IAssetBuilder& builder);

        // The recipe hash: envelope bytes, file contents, builder version and
        // read-dependency recipes, folded in order. Guarded against read-dependency cycles.
        [[nodiscard]] u64 ComputeRecipe(const SourceRef& source, IAssetBuilder& builder,
                                        const PlannedScan& scan, i32 depth);

        // Depth of the read-dependency chain (level 0 cooks first).
        [[nodiscard]] i32 ReadDepth(const Guid& source, const AssetDependencies& deps,
                                    HashMap<Guid, i32>& levels, i32 depth);

        static void SortByLevel(Array<CookItem>& items);

        static void SortGuids(Array<Guid>& guids);

        // The product instance for an item: mirrored path, same guid, stamped with the
        // builder's product type. Mutates the cooked DB, so main thread only (see Execute).
        [[nodiscard]] content::Instance* EnsureProduct(const CookItem& item);

        // Cook one item into its pre-created product and update its record. Runs on worker
        // threads: no DB mutation here, only reads and the product's own file writes.
        [[nodiscard]] CookItemOutcome CookItem_(CookItem& item);

        // Copy-forward (main thread, in PrepareProducts): if `item` is an invariant product whose
        // host record recipe matches, copy the host product into item.product and stamp the target
        // record. Returns true when carried forward (the item then skips the build).
        [[nodiscard]] bool TryCopyForward(CookItem& item);

        // The cooked-DB group mirroring the source instance's group path.
        [[nodiscard]] content::Group* MirrorGroup(content::Group& sourceGroup);
        IAllocator* m_allocator;

        content::ContentDatabase* m_sourceDb;
        content::ContentDatabase* m_cookedDb;
        BuilderRegistry* m_builders;
        vfs::IFileSystem* m_sources; // nullable: embedded-data projects have no source files
        vfs::IFileSystem* m_cache;   // nullable: no persistence (tests / one-shot cooks)
        JobSystem* m_jobs;           // nullable: serial execution

        Function<bool(const content::Instance&)> m_heldBack; // SetHeldBack; empty: nothing held back
        Array<Guid> m_heldBackRoots;                         // SetHeldBackRoots
        Function<u64(const content::Instance&)> m_recipeSalt; // SetRecipeSalt; empty, or a salt of 0: nothing folded
        CookTarget m_target = HostTarget(); // the export target this driver cooks for
        content::ContentDatabase* m_hostCookedDb = nullptr; // copy-forward source; null = off
        CookDb* m_hostRecords = nullptr;                    // host cook.db; gates the copy by recipe

        Array<CodeRecord> m_code;          // SetCode
        HashMap<Guid, usize> m_codeIndex;  // a code record's index in m_code, by its id
        CookDb m_db{*m_allocator};
        HashMap<Guid, u64> m_recipeMemo;                   // per-Plan recipe cache
        HashMap<Guid, UniquePtr<PlannedScan>> m_scans;     // per-Plan scans (ScanOf)
        HashMap<Guid, Array<CookFileMemo>> m_pendingMemos; // file memos gathered during Plan
        Mutex m_recordMutex;                               // record updates from worker threads
    };

    // The reusable per-target cook step: cook `sourceDb` for `target` into
    // `targetCookedDb`, carrying platform-invariant products forward from an already-cooked
    // `hostCookedDb` (gated by `hostRecords`) instead of recooking them. `targetCache` is the target's
    // own cook.db mount. Both Tools.Cook --target and the web export drive this. `force` re-cooks all.
    // `code` is the project's code records (CookDriver::SetCode).
    [[nodiscard]] inline CookStats CookForTarget(
        IAllocator& allocator, content::ContentDatabase& sourceDb,
        content::ContentDatabase& targetCookedDb,
        content::ContentDatabase& hostCookedDb, CookDb& hostRecords, BuilderRegistry& builders,
        vfs::IFileSystem* sources, vfs::IFileSystem* targetCache, const CookTarget& target,
        JobSystem* jobs = nullptr, bool force = false, Array<CodeRecord> code = {},
        Function<u64(const content::Instance&)> recipeSalt = {})
    {
        CookDriver driver(allocator, sourceDb, targetCookedDb, builders, sources, targetCache,
                          jobs);
        driver.SetCode(Move(code));
        driver.SetRecipeSalt(Move(recipeSalt));
        driver.SetTarget(target);
        driver.SetCopyForwardSource(hostCookedDb, hostRecords);
        CookPlan plan = driver.Plan(force);
        return driver.Execute(plan);
    }
}
