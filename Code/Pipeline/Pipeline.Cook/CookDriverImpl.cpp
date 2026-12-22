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

#include <cstring>

module pipeline.cook;

import foundation.core;
import foundation.content;
import foundation.vfs;
import pipeline.core;

using namespace foundation::core;
namespace content = foundation::content;
namespace vfs = foundation::vfs;

namespace pipeline
{
    CookRecord* CookDb::Find(const Guid& source)
    {
        CookRecord* const* r = m_records.Find(source);
        return (r != nullptr) ? *r : nullptr;
    }

    CookRecord& CookDb::Upsert(const Guid& source)
    {
        if (CookRecord* existing = Find(source))
        {
            return *existing;
        }
        auto record = MakeUnique<CookRecord>(*m_allocator);
        record->source = source;
        CookRecord* raw = record.Get();
        m_storage.PushBack(Move(record));
        m_records.InsertOrAssign(source, raw);
        return *raw;
    }

    void CookDb::Remove(const Guid& source)
    {
        m_records.Remove(source);
        for (usize i = 0; i < m_storage.Size(); ++i)
        {
            if (m_storage[i]->source == source)
            {
                m_storage.RemoveAtSwap(i);
                return;
            }
        }
    }

    void CookDb::ForEach(const Function<void(const CookRecord&)>& fn) const
    {
        for (const UniquePtr<CookRecord>& r : m_storage)
        {
            fn(*r);
        }
    }

    void CookDb::Load(vfs::IFileSystem& cache, StringView name)
    {
        m_records.Clear();
        m_storage.Clear();
        UniquePtr<IStream> stream = cache.Open(name, FileMode::Read);
        if (stream.Get() == nullptr)
        {
            return;
        }

        BinarySerializer ar(*stream, SerializeMode::Read);
        u32 version = 0;
        u64 count = 0;
        Serialize(ar, "version", version);
        if (!ar.IsOk() || version != kVersion)
        {
            m_records.Clear();
            m_storage.Clear();
            return;
        }
        Serialize(ar, "count", count);
        for (u64 i = 0; ar.IsOk() && i < count; ++i)
        {
            CookRecord record;
            SerializeRecord(ar, record);
            if (!ar.IsOk())
            {
                break;
            }
            Upsert(record.source) = Move(record);
        }
        if (!ar.IsOk())
        {
            m_records.Clear();
            m_storage.Clear();
        } // corrupt: full re-plan
    }

    Status CookDb::Save(vfs::IFileSystem& cache, StringView name) const
    {
        vfs::IWritableFileSystem* writable = cache.AsWritable();
        if (writable == nullptr)
        {
            return Status{ErrorCode::NotSupported};
        }

        MemoryStream buffer;
        BinarySerializer ar(buffer, SerializeMode::Write);
        u32 version = kVersion;
        u64 count = m_storage.Size();
        Serialize(ar, "version", version);
        Serialize(ar, "count", count);
        for (const UniquePtr<CookRecord>& r : m_storage)
        {
            SerializeRecord(ar, const_cast<CookRecord&>(*r));
        }
        if (!ar.IsOk())
        {
            return Status{ErrorCode::Internal};
        }
        return writable->Save(name, buffer.Bytes());
    }

    void CookDb::SerializeRecord(ISerializer& ar, CookRecord& r)
    {
        Serialize(ar, "source", r.source);
        Serialize(ar, "recipeHash", r.recipeHash);
        Serialize(ar, "failed", r.failed);
        Serialize(ar, "skipped", r.skipped);
        Serialize(ar, "files", r.files);
        Serialize(ar, "reads", r.reads);
        Serialize(ar, "references", r.references);
        Serialize(ar, r.scan);
    }
    CookPlan CookDriver::PlanFor(Span<const Guid> roots, bool force)
    {
        CookPlan plan;
        m_recipeMemo.Clear();
        m_scans.Clear();

        Array<Guid> queue;
        Array<Guid> visited;
        for (const Guid& id : roots)
        {
            queue.PushBack(id);
        }
        HashMap<Guid, i32> levels;
        usize head = 0;
        while (head < queue.Size())
        {
            const Guid id = queue[head++];
            bool seen = false;
            for (const Guid& v : visited)
            {
                if (v == id)
                {
                    seen = true;
                    break;
                }
            }
            if (seen)
            {
                continue;
            }
            visited.PushBack(id);

            const SourceRef source = FindSource(id);
            if (!source)
            {
                continue;
            }
            bool isRoot = false;
            for (const Guid& r : roots)
            {
                if (r == id)
                {
                    isRoot = true;
                    break;
                }
            }

            AssetDependencies deps;
            PlanSource(source, force && isRoot, plan, levels, &deps);
            for (const Guid& dep : deps.reads)
            {
                queue.PushBack(dep);
            }
            for (const Guid& dep : deps.references)
            {
                queue.PushBack(dep);
            }
        }
        SortByLevel(plan.dirty);
        plan.reachable = Move(visited); // the full closure (roots and transitive deps)
        return plan;
    }

    CookPlan CookDriver::Plan(bool force)
    {
        CookPlan plan;
        m_recipeMemo.Clear();
        m_scans.Clear();

        // Gather every buildable source instance.
        Array<content::Instance*> instances;
        CollectInstances(m_sourceDb->RootGroup(), instances);

        HashMap<Guid, i32> levels; // read-dep depth per source (0 = no reads)
        if (!m_heldBack)
        {
            for (content::Instance* instance : instances)
            {
                PlanSource(SourceRef{instance, nullptr}, force, plan, levels, nullptr);
            }
        }
        else
        {
            // What is not held back plans, and so does a held-back record that cooked before;
            // the rest waits until the dependencies of what planned reach it.
            HashMap<Guid, content::Instance*> waiting;
            Array<Guid> queue;
            for (content::Instance* instance : instances)
            {
                if (m_heldBack(*instance) && m_db.Find(instance->Id()) == nullptr)
                {
                    waiting.InsertOrAssign(instance->Id(), instance);
                    continue;
                }
                AssetDependencies deps;
                PlanSource(SourceRef{instance, nullptr}, force, plan, levels, &deps);
                for (const Guid& id : deps.reads)
                    queue.PushBack(id);
                for (const Guid& id : deps.references)
                    queue.PushBack(id);
            }
            for (const Guid& root : m_heldBackRoots)
                queue.PushBack(root);
            for (usize head = 0; head < queue.Size() && waiting.Size() > 0; ++head)
            {
                content::Instance** reached = waiting.Find(queue[head]);
                if (reached == nullptr)
                {
                    continue;
                }
                content::Instance* instance = *reached;
                waiting.Remove(queue[head]);
                AssetDependencies deps;
                PlanSource(SourceRef{instance, nullptr}, force, plan, levels, &deps);
                for (const Guid& id : deps.reads)
                    queue.PushBack(id);
                for (const Guid& id : deps.references)
                    queue.PushBack(id);
            }
            plan.heldBack = waiting.Size();
        }

        // The project's code: never held back, its records are what the code is now.
        for (const CodeRecord& record : m_code)
        {
            PlanSource(SourceRef{nullptr, &record}, force, plan, levels, nullptr);
        }

        // Dependency order: stable sort by level (reads cook before their consumers).
        SortByLevel(plan.dirty);

        // Orphan sweep: records whose source instance no longer exists.
        Array<Guid> orphans;
        m_db.ForEach(
            [&](const CookRecord& record)
            {
                if (!FindSource(record.source))
                {
                    orphans.PushBack(record.source);
                }
            });
        plan.orphans = Move(orphans);
        return plan;
    }

    void CookDriver::PlanSource(const SourceRef& source, bool force, CookPlan& plan,
                                HashMap<Guid, i32>& levels, AssetDependencies* outDeps)
    {
        IAssetBuilder* builder = m_builders->FindByTypeName(source.TypeName());
        if (builder == nullptr)
        {
            if (m_builders->IsStaged(source.TypeName()))
            {
                ++plan.staged;
            }
            else
            {
                ++plan.unbuildable;
            }
            return;
        }
        if (source.instance != nullptr && builder->BuildsCode())
        {
            return; // code cooks from the code records, by key; a code asset is a record of the past
        }

        CookItem item;
        item.source = source.Id();
        item.path = source.Path();
        item.builder = builder;
        item.code = source.code != nullptr;
        const PlannedScan& scan = ScanOf(source, *builder);
        if (!scan.readable)
        {
            if (scan.notAsset)
            {
                LOG_WARNING(u8"Cook", u8"'{}' has a builder but is not an Asset", item.path);
            }
            else
            {
                // Deserialization failed: an unknown type identity, or a source written under
                // another data version (the engine supports only the current one). Print the
                // stored identity and guid so the failure is debuggable from the log alone.
                LOG_WARNING(u8"Cook",
                            u8"'{}' failed to deserialize - stored type '{}'::'{}', guid {} "
                            u8"(unknown type name or a stale data version; delete + re-import "
                            u8"if re-cooking does not recover it)",
                            item.path, source.instance != nullptr ? source.instance->TypeNamespace() : StringView{},
                            source.TypeName(), item.source);
            }
            ++plan.unreadable;
            return;
        }
        item.deps = scan.deps;
        item.scan = scan.memo;
        if (outDeps != nullptr)
        {
            *outDeps = item.deps;
        }

        item.recipeHash = ComputeRecipe(source, *builder, scan, 0);
        item.level = ReadDepth(item.source, item.deps, levels, 0);

        CookRecord* record = m_db.Find(item.source);
        const bool productExists = m_cookedDb->GetInstance(item.source) != nullptr;
        const bool clean = !force && record != nullptr && !record->failed &&
                           record->recipeHash == item.recipeHash && (productExists || record->skipped);
        if (clean)
        {
            // Nothing cooks, so the record keeps what this plan learnt here.
            record->scan = Move(item.scan);
            ++plan.upToDate;
            return;
        }
        // The build needs the object, which the plan does not keep.
        item.asset = source.instance != nullptr ? source.instance->ReadObject() : RefPtr<ISerializable>(source.code->asset);
        if (Cast<Asset>(item.asset.Get()) == nullptr)
        {
            LOG_WARNING(u8"Cook", u8"'{}' did not read for its build", item.path);
            ++plan.unreadable;
            return;
        }
        plan.dirty.PushBack(Move(item));
    }

    const CookDriver::PlannedScan& CookDriver::ScanOf(const SourceRef& source, IAssetBuilder& builder)
    {
        if (const UniquePtr<PlannedScan>* known = m_scans.Find(source.Id()))
        {
            return **known;
        }
        UniquePtr<PlannedScan> made = MakeUnique<PlannedScan>(*m_allocator);
        PlannedScan& scan = *made;
        if (source.code != nullptr)
        {
            // A code record is in memory: its scan is read every plan, and its own bytes stand where
            // an envelope's are hashed.
            AssetBuildContext scanCtx{*m_allocator};
            scanCtx.sources = m_sources;
            scanCtx.db = m_sourceDb;
            builder.ScanDependencies(*source.code->asset, scanCtx, scan.deps);
            scan.fileName = String(source.code->asset->fileName.View());
            scan.envelopeHash = HashRecord(*source.code->asset);
            scan.memo.fileName = scan.fileName;
            for (const foundation::vfs::SourcePath& file : scan.deps.files)
            {
                scan.memo.files.PushBack(String(file.View()));
            }
            scan.memo.reads = scan.deps.reads;
            scan.memo.references = scan.deps.references;
            return *m_scans.InsertOrAssign(source.code->id, Move(made));
        }
        content::Instance& instance = *source.instance;
        const CookRecord* record = m_db.Find(instance.Id());
        const CookScanMemo* previous = record != nullptr ? &record->scan : nullptr;

        // The envelope is unchanged when its size and last write are as kept, and it was last
        // written before the second its hash was taken (one written in that second could have
        // changed after the hash and kept both).
        vfs::FileStatInfo stat;
        const bool hasStat = instance.StatEnvelope(stat);
        const bool unchanged = hasStat && previous != nullptr && !previous->envelope.path.IsEmpty() &&
                               previous->envelope.size == stat.size &&
                               previous->envelope.modifiedTime == stat.modifiedTime &&
                               previous->envelope.modifiedTime < previous->envelope.hashedAt;
        if (unchanged && previous->kept && builder.ScanReadsOnlyTheAsset())
        {
            scan.fileName = previous->fileName;
            for (const String& file : previous->files)
            {
                scan.deps.files.PushBack(foundation::vfs::SourcePath(file.AsView()));
            }
            scan.deps.sourceStreams = previous->streams;
            scan.deps.reads = previous->reads;
            scan.deps.references = previous->references;
            scan.envelopeHash = previous->envelope.contentHash;
            scan.memo.envelope = previous->envelope;
        }
        else
        {
            RefPtr<ISerializable> object = instance.ReadObject();
            const Asset* asset = Cast<Asset>(object.Get());
            if (asset == nullptr)
            {
                scan.readable = false;
                scan.notAsset = object.Get() != nullptr;
                return *m_scans.InsertOrAssign(instance.Id(), Move(made));
            }
            AssetBuildContext scanCtx{*m_allocator};
            scanCtx.sources = m_sources;
            scanCtx.db = m_sourceDb;
            builder.ScanDependencies(*asset, scanCtx, scan.deps);
            scan.fileName = String(asset->fileName.View());
            if (unchanged)
            {
                scan.envelopeHash = previous->envelope.contentHash;
                scan.memo.envelope = previous->envelope;
            }
            else
            {
                UniquePtr<IStream> envelope = instance.OpenEnvelope();
                scan.envelopeHash = envelope.Get() != nullptr ? detail::HashStream(*envelope) : 0;
                if (hasStat)
                {
                    scan.memo.envelope.path = instance.Path();
                    scan.memo.envelope.size = stat.size;
                    scan.memo.envelope.modifiedTime = stat.modifiedTime;
                    scan.memo.envelope.contentHash = scan.envelopeHash;
                    scan.memo.envelope.hashedAt = GetUnixTime();
                }
            }
        }
        scan.memo.kept = !scan.memo.envelope.path.IsEmpty() && builder.ScanReadsOnlyTheAsset();
        scan.memo.fileName = scan.fileName;
        for (const foundation::vfs::SourcePath& file : scan.deps.files)
        {
            scan.memo.files.PushBack(String(file.View()));
        }
        scan.memo.streams = scan.deps.sourceStreams;
        scan.memo.reads = scan.deps.reads;
        scan.memo.references = scan.deps.references;

        // The declared streams (sidecar files the envelope hash doesn't cover), each kept by its
        // size and last write as the envelope is.
        for (const String& streamName : scan.deps.sourceStreams)
        {
            vfs::FileStatInfo streamStat;
            const bool streamHasStat = instance.StatData(streamName.AsView(), streamStat);
            const CookFileMemo* old = nullptr;
            if (streamHasStat && previous != nullptr)
            {
                for (const CookFileMemo& m : previous->streamMemos)
                {
                    if (m.path == streamName && m.size == streamStat.size &&
                        m.modifiedTime == streamStat.modifiedTime && m.modifiedTime < m.hashedAt)
                    {
                        old = &m;
                        break;
                    }
                }
            }
            if (old != nullptr)
            {
                scan.streamHashes.PushBack(old->contentHash);
                scan.memo.streamMemos.PushBack(*old);
                continue;
            }
            UniquePtr<IStream> stream = instance.ReadData(streamName.AsView());
            const u64 hash = stream.Get() != nullptr ? detail::HashStream(*stream) : 0;
            scan.streamHashes.PushBack(hash);
            if (streamHasStat)
            {
                CookFileMemo memo;
                memo.path = streamName;
                memo.size = streamStat.size;
                memo.modifiedTime = streamStat.modifiedTime;
                memo.contentHash = hash;
                memo.hashedAt = GetUnixTime();
                scan.memo.streamMemos.PushBack(Move(memo));
            }
        }
        return *m_scans.InsertOrAssign(instance.Id(), Move(made));
    }

    CookStats CookDriver::Execute(CookPlan& plan, const CookProgress* progress)
    {
        PrepareProducts(plan);
        return ExecuteBuilds(plan, progress);
    }

    void CookDriver::PrepareProducts(CookPlan& plan)
    {
        for (const Guid& orphan : plan.orphans)
        {
            if (m_cookedDb->GetInstance(orphan) != nullptr)
            {
                (void)m_cookedDb->DeleteInstance(orphan);
            }
            m_db.Remove(orphan);
            ++plan.orphansSweptCount;
        }

        for (CookItem& item : plan.dirty)
        {
            item.product = EnsureProduct(item);
            item.sourceInstance = FindSource(item.source).instance;
            // Platform-invariant copy-forward: carry the product from the host DB when its
            // recipe matches, so only genuinely variant bytes (textures) cook per target.
            item.copiedForward = TryCopyForward(item);
        }
    }

    bool CookDriver::TryCopyForward(CookItem& item)
    {
        if (m_hostCookedDb == nullptr || item.product == nullptr || item.builder == nullptr)
        {
            return false;
        }
        if (item.builder->Variance() != BuildVariance::PlatformInvariant)
        {
            return false; // variant products (textures) must cook per target
        }
        // The host must hold a current, non-failed product with the same recipe. Because invariant
        // builders are unsalted, matching recipes mean identical inputs, so the host bytes are
        // exactly what we would cook. (An invariant product that reads variant content gets a
        // salted read-dep recipe, so its hashes differ here and it correctly recooks.)
        const CookRecord* hostRec = (m_hostRecords != nullptr) ? m_hostRecords->Find(item.source)
                                                               : nullptr;
        if (hostRec == nullptr || hostRec->failed || hostRec->recipeHash != item.recipeHash)
        {
            return false;
        }
        if (m_cookedDb->CopyContentForward(*item.product, *m_hostCookedDb, item.source).IsOk())
        {
            // Stamp the target record now (main thread) so the next target cook sees it clean.
            CookRecord& record = m_db.Upsert(item.source);
            record.recipeHash = item.recipeHash;
            record.failed = false;
            if (Array<CookFileMemo>* memos = m_pendingMemos.Find(item.source))
            {
                record.files = Move(*memos);
            }
            record.reads = item.deps.reads;
            record.references = item.deps.references;
            record.scan = item.scan;
            return true;
        }
        return false;
    }

    CookStats CookDriver::ExecuteBuilds(CookPlan& plan, const CookProgress* progress)
    {
        CookStats stats;
        stats.orphansSwept = plan.orphansSweptCount;

        Array<CookItemOutcome> results;
        results.Resize(plan.dirty.Size());
        usize done = 0;
        usize begin = 0;
        while (begin < plan.dirty.Size())
        {
            // The half-open range of the current dependency level.
            usize end = begin;
            while (end < plan.dirty.Size() && plan.dirty[end].level == plan.dirty[begin].level)
            {
                ++end;
            }

            // Copy-forward items were already filled in PrepareProducts (main thread); they skip
            // the worker build entirely and count as succeeded.
            if (m_jobs != nullptr && end - begin > 1)
            {
                m_jobs->ParallelFor(static_cast<u32>(end - begin), [&, begin](u32 i)
                                    {
                                        CookItem& it = plan.dirty[begin + i];
                                        results[begin + i] = it.copiedForward ? CookItemOutcome::Built : CookItem_(it);
                                    });
            }
            else
            {
                for (usize i = begin; i < end; ++i)
                {
                    results[i] =
                        plan.dirty[i].copiedForward ? CookItemOutcome::Built : CookItem_(plan.dirty[i]);
                }
            }

            for (usize i = begin; i < end; ++i)
            {
                const bool built = results[i] == CookItemOutcome::Built;
                if (results[i] == CookItemOutcome::Failed)
                {
                    ++stats.failed;
                }
                else if (results[i] == CookItemOutcome::Skipped)
                {
                    ++stats.skipped;
                }
                else if (plan.dirty[i].copiedForward)
                {
                    ++stats.copiedForward;
                }
                else
                {
                    ++stats.cooked;
                }
                if (built)
                {
                    stats.cookedProducts.PushBack(plan.dirty[i].source);
                }
                ++done;
                if (progress != nullptr && progress->onItem)
                {
                    progress->onItem(done, plan.dirty.Size(), plan.dirty[i].path.AsView(), results[i]);
                }
            }
            begin = end;
        }

        if (m_cache != nullptr)
        {
            const Status saved = m_db.Save(*m_cache);
            if (!saved.IsOk())
            {
                LOG_WARNING(u8"Cook", u8"pipeline db save failed");
            }
        }
        return stats;
    }

    void CookDriver::CollectInstances(content::Group* group, Array<content::Instance*>& out)
    {
        if (group == nullptr)
        {
            return;
        }
        for (content::Instance* instance : group->Instances())
        {
            out.PushBack(instance);
        }
        for (content::Group* child : group->Groups())
        {
            CollectInstances(child, out);
        }
    }

    u64 CookDriver::HashSourceFile(StringView path, const CookRecord* previous,
                                   Array<CookFileMemo>& outMemos)
    {
        CookFileMemo memo;
        memo.path = String(path);

        vfs::FileStatInfo stat;
        const bool hasStat = m_sources != nullptr && m_sources->AsStat() != nullptr &&
                             m_sources->AsStat()->Stat(path, stat);
        if (hasStat && previous != nullptr)
        {
            for (const CookFileMemo& old : previous->files)
            {
                // The same size and time are proof only for a file last modified before the second
                // its hash was taken: one written in that second could have changed after the hash
                // and kept both (the time is in whole seconds).
                if (old.path == path && old.size == stat.size &&
                    old.modifiedTime == stat.modifiedTime && old.modifiedTime < old.hashedAt)
                {
                    memo = old; // untouched since last cook: reuse the content hash
                    outMemos.PushBack(Move(memo));
                    return outMemos[outMemos.Size() - 1].contentHash;
                }
            }
        }

        u64 hash = 0; // missing file hashes as 0 (the recipe still changes when it appears)
        if (m_sources != nullptr)
        {
            UniquePtr<IStream> stream = m_sources->Open(path, FileMode::Read);
            if (stream.Get() != nullptr)
            {
                hash = detail::HashStream(*stream);
            }
        }
        memo.contentHash = hash;
        memo.hashedAt = GetUnixTime();
        if (hasStat)
        {
            memo.size = stat.size;
            memo.modifiedTime = stat.modifiedTime;
        }
        outMemos.PushBack(Move(memo));
        return hash;
    }

    u64 CookDriver::ComputeRecipe(const SourceRef& source, IAssetBuilder& builder,
                                  const PlannedScan& scan, i32 depth)
    {
        const Guid id = source.Id();
        if (const u64* memo = m_recipeMemo.Find(id))
        {
            return *memo;
        }
        if (depth > 64)
        {
            LOG_WARNING(u8"Cook", u8"read-dependency cycle at '{}'", source.Path());
            return 0;
        }

        u64 h = HashBytes(nullptr, 0);

        // 1. The source envelope (import settings, identity, embedded stream directory).
        h = detail::FoldHash(h, 'E', scan.envelopeHash);
        // 1b. What the owner folds in for it (a plugin's version, for its content).
        if (m_recipeSalt && source.instance != nullptr)
        {
            h = detail::FoldHash(h, 'P', m_recipeSalt(*source.instance));
        }

        // 2. Source files: the implicit fileName and declared extras, in declaration order.
        const CookRecord* previous = m_db.Find(id);
        Array<CookFileMemo> memos;
        if (!scan.fileName.IsEmpty())
        {
            h = detail::FoldHash(h, 'F', HashSourceFile(scan.fileName.AsView(), previous, memos));
        }
        for (const foundation::vfs::SourcePath& file : scan.deps.files)
        {
            h = detail::FoldHash(h, 'F', HashSourceFile(file.View(), previous, memos));
        }
        m_pendingMemos.InsertOrAssign(id, Move(memos));

        // 2b. Declared embedded streams (sidecar files the envelope hash doesn't cover).
        for (const u64 streamHash : scan.streamHashes)
        {
            h = detail::FoldHash(h, 'S', streamHash);
        }

        // 3. Builder version, and the data version of what it writes (the product type and its
        // bases): a product format that changes recooks even when the builder's own number is
        // not bumped with it.
        h = detail::FoldHash(h, 'V', builder.Version());
        for (const TypeInfo* product = builder.ProductType(); product != nullptr; product = product->base)
        {
            h = detail::FoldHash(h, 'D', product->dataVersion);
        }

        // 3a. What the build compiles against (the script surface), when the builder has one.
        if (const u64 environment = builder.EnvironmentHash(); environment != 0)
        {
            h = detail::FoldHash(h, 'X', environment);
        }

        // 3b. Platform salt: only variant builders are salted by the target, so
        // the same source produces a distinct product per target (BC or ASTC) while invariant
        // products keep a target-independent recipe and copy forward unchanged.
        if (builder.Variance() == BuildVariance::PlatformVariant)
        {
            h = detail::FoldHash(
                h, 'T', HashBytes(m_target.id.Data(), m_target.id.Size(), HashBytes(nullptr, 0)));
        }

        // 4. Read deps (sorted by Guid for determinism), chained recursively.
        Array<Guid> reads(scan.deps.reads);
        SortGuids(reads);
        for (const Guid& read : reads)
        {
            u64 readRecipe = 0;
            if (const SourceRef dep = FindSource(read))
            {
                if (IAssetBuilder* depBuilder = m_builders->FindByTypeName(dep.TypeName()))
                {
                    const PlannedScan& depScan = ScanOf(dep, *depBuilder);
                    if (depScan.readable)
                    {
                        readRecipe = ComputeRecipe(dep, *depBuilder, depScan, depth + 1);
                    }
                }
            }
            h = detail::FoldHash(h, 'R', readRecipe);
            h = detail::FoldHash(h, 'G', read.high);
            h = detail::FoldHash(h, 'g', read.low);
        }

        m_recipeMemo.InsertOrAssign(id, h);
        return h;
    }

    i32 CookDriver::ReadDepth(const Guid& source, const AssetDependencies& deps,
                              HashMap<Guid, i32>& levels, i32 depth)
    {
        if (const i32* known = levels.Find(source))
        {
            return *known;
        }
        if (depth > 64)
        {
            return depth;
        } // cycle guard (already warned in ComputeRecipe)
        i32 level = 0;
        for (const Guid& read : deps.reads)
        {
            const SourceRef dep = FindSource(read);
            if (!dep)
            {
                continue;
            }
            IAssetBuilder* depBuilder = m_builders->FindByTypeName(dep.TypeName());
            if (depBuilder == nullptr)
            {
                continue;
            }
            const PlannedScan& depScan = ScanOf(dep, *depBuilder);
            if (!depScan.readable)
            {
                continue;
            }
            const i32 depLevel = ReadDepth(read, depScan.deps, levels, depth + 1);
            if (depLevel + 1 > level)
            {
                level = depLevel + 1;
            }
        }
        levels.InsertOrAssign(source, level);
        return level;
    }

    void CookDriver::SortByLevel(Array<CookItem>& items)
    {
        // Insertion sort (stable; plans are small and mostly ordered).
        for (usize i = 1; i < items.Size(); ++i)
        {
            usize j = i;
            while (j > 0 && items[j - 1].level > items[j].level)
            {
                CookItem tmp = Move(items[j - 1]);
                items[j - 1] = Move(items[j]);
                items[j] = Move(tmp);
                --j;
            }
        }
    }

    void CookDriver::SortGuids(Array<Guid>& guids)
    {
        for (usize i = 1; i < guids.Size(); ++i)
        {
            usize j = i;
            auto less = [](const Guid& a, const Guid& b)
            { return a.high < b.high || (a.high == b.high && a.low < b.low); };
            while (j > 0 && less(guids[j], guids[j - 1]))
            {
                const Guid tmp = guids[j - 1];
                guids[j - 1] = guids[j];
                guids[j] = tmp;
                --j;
            }
        }
    }

    content::Instance* CookDriver::EnsureProduct(const CookItem& item)
    {
        const TypeInfo* productType =
            (item.builder != nullptr) ? item.builder->ProductType() : nullptr;
        if (productType == nullptr)
        {
            return nullptr;
        }
        const StringView typeName(reinterpret_cast<const utf8char*>(productType->name));

        if (content::Instance* existing = m_cookedDb->GetInstance(item.source))
        {
            // Identity guard: a guid collision across generations (a replayed guid
            // sequence, say) can leave this guid on a different product type. Writing this
            // item's product into it would cross-type the envelope, and readers would then
            // deserialize garbage. Recreate it with the right type instead.
            if (existing->TypeName() == typeName)
            {
                return existing;
            }
            (void)m_cookedDb->DeleteInstance(item.source);
        }
        const SourceRef source = FindSource(item.source);
        if (!source)
        {
            return nullptr;
        }
        // A content record's product mirrors its group; a code record's goes where its path says.
        content::Group* group = nullptr;
        String name;
        if (source.instance != nullptr)
        {
            group = MirrorGroup(source.instance->OwningGroup());
            name = String(source.instance->Name());
        }
        else
        {
            const StringView path = source.code->path.AsView();
            group = m_cookedDb->RootGroup();
            usize start = 0;
            for (usize i = 0; i < path.Size(); ++i)
            {
                if (path[i] != utf8char('/'))
                    continue;
                if (i > start)
                    group = group->CreateGroup(path.SubStr(start, i - start));
                start = i + 1;
            }
            name = String(path.SubStr(start, path.Size() - start));
        }

        // Same guard for a name collision: CreateInstanceWithId returns an existing
        // same-named instance regardless of its id, so a stale product from a previous
        // source generation (not yet swept) would silently keep its old guid, breaking
        // the invariant that a product's guid is its source's. Remove it first.
        if (content::Instance* stale = group->GetInstance(name.AsView()))
        {
            if (stale->Id() != item.source)
            {
                (void)m_cookedDb->DeleteInstance(stale->Id());
            }
        }
        return group->CreateInstanceWithId(item.source, name.AsView(), *productType);
    }

    CookItemOutcome CookDriver::CookItem_(CookItem& item)
    {
        content::Instance* source = item.sourceInstance; // snapshotted (no DB query off-thread)
        Asset* asset = Cast<Asset>(item.asset.Get());
        content::Instance* product = item.product;
        if ((source == nullptr && !item.code) || asset == nullptr || product == nullptr)
        {
            return CookItemOutcome::Failed;
        }

        AssetBuildContext ctx{*m_allocator};
        ctx.sources = m_sources;
        ctx.source = source;
        ctx.output = product;
        ctx.db = m_cookedDb;      // cross-refs resolve against already-cooked products
        ctx.sourceDb = m_sourceDb; // cross-asset source reads (envelopes and raw sidecars)
        ctx.target = &m_target;   // the export target being produced
        ctx.jobs = m_jobs;        // data-parallel work inside the build (null = inline)
        const Stopwatch buildClock = Stopwatch::StartNew();
        const Status built = item.builder->Build(*asset, ctx);
        LOG_INFO(u8"Cook", u8"'{}' built in {} ms", item.path,
                 static_cast<i64>(buildClock.Elapsed().AsMilliseconds()));

        // Record the recipe, memoized file hashes and deps; failures keep the last good
        // product but stay dirty (failed record never satisfies a clean check).
        ScopedLock lock(m_recordMutex);
        CookRecord& record = m_db.Upsert(item.source);
        record.recipeHash = item.recipeHash;
        const bool skipped = built.Code() == ErrorCode::Unavailable; // the builder said why
        record.failed = !built.IsOk() && !skipped;
        record.skipped = skipped;
        if (Array<CookFileMemo>* memos = m_pendingMemos.Find(item.source))
        {
            record.files = Move(*memos);
        }
        record.reads = item.deps.reads;
        record.references = item.deps.references;
        record.scan = item.scan;
        if (record.failed)
        {
            LOG_ERROR(u8"Cook", u8"'{}' failed to cook", item.path);
        }
        // Release the deserialized source now: keeping every item's object (full mesh vertex
        // blobs, texture tables) alive until the whole cook finishes runs large scenes
        // out of memory.
        item.asset = RefPtr<ISerializable>{};
        return built.IsOk() ? CookItemOutcome::Built : skipped ? CookItemOutcome::Skipped : CookItemOutcome::Failed;
    }

    void CookDriver::SetCode(Array<CodeRecord> code)
    {
        m_code = Move(code);
        m_codeIndex.Clear();
        for (usize i = 0; i < m_code.Size(); ++i)
        {
            m_codeIndex.InsertOrAssign(m_code[i].id, i);
        }
    }

    CookDriver::SourceRef CookDriver::FindSource(const Guid& id) const
    {
        if (content::Instance* found = m_sourceDb->GetInstance(id))
        {
            return SourceRef{found, nullptr};
        }
        const usize* at = m_codeIndex.Find(id);
        return at != nullptr ? SourceRef{nullptr, &m_code[*at]} : SourceRef{};
    }

    u64 CookDriver::HashRecord(ISerializable& record) const
    {
        MemoryStream bytes(*m_allocator);
        {
            BinarySerializer writer(bytes, SerializeMode::Write);
            record.Serialize(writer);
        }
        (void)bytes.Seek(0, SeekOrigin::Begin);
        const char* type = record.GetType()->name;
        return HashBytes(type, std::strlen(type), detail::HashStream(bytes));
    }

    content::Group* CookDriver::MirrorGroup(content::Group& sourceGroup)
    {
        Array<StringView> chain;
        for (content::Group* g = &sourceGroup; g != nullptr && !g->Name().IsEmpty();
             g = g->Parent())
        {
            chain.PushBack(g->Name());
        }
        content::Group* group = m_cookedDb->RootGroup();
        for (usize i = chain.Size(); i > 0; --i)
        {
            group = group->CreateGroup(chain[i - 1]);
        }
        return group;
    }
}
