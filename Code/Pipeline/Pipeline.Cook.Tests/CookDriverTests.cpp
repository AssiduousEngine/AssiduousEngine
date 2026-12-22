// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// CookDriver headless tests: the recipe-hash staleness model end to end. The fixture is four
// NativeFileSystem mounts (source DB, cooked DB, sources, cache) under a temp tree, one
// file-reading builder and one dependency-declaring builder.

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"
#include <initializer_list>

import foundation.core;
import foundation.content;
import foundation.vfs;
import pipeline.core;
import pipeline.cook;

using namespace foundation::core;
    using namespace pipeline;
namespace content = foundation::content;
namespace vfs = foundation::vfs;

namespace
{
    // === Test asset types ===

    class CookWidgetAsset final : public Asset
    {
        RTTI_OBJECT(CookWidgetAsset, Asset)
    public:
        i32 quality = 1;
        void Serialize(ISerializer& ar) override
        {
            Asset::Serialize(ar);
            foundation::core::Serialize(ar, "quality", quality);
        }
    };

    class CookWidgetProduct final : public ISerializable
    {
        RTTI_OBJECT(CookWidgetProduct, ISerializable)
    public:
        i32 cookedValue = 0;
        void Serialize(ISerializer& ar) override
        {
            foundation::core::Serialize(ar, "cookedValue", cookedValue);
        }
    };

    class CookWidgetBuilder final : public DefaultAssetBuilder
    {
    public:
        static inline u32 version = 1;
        static inline u64 environment = 0;
        static inline bool fail = false;
        static inline bool unavailable = false; // what it needs is not here (a plugin not loaded)

        [[nodiscard]] const TypeInfo* AssetType() const override
        {
            return &CookWidgetAsset::StaticType();
        }
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &CookWidgetProduct::StaticType();
        }
        [[nodiscard]] u32 Version() const override { return version; }
        [[nodiscard]] u64 EnvironmentHash() const override { return environment; }

        [[nodiscard]] Status Build(const Asset& asset, AssetBuildContext& ctx) override
        {
            if (fail)
            {
                return Status{ErrorCode::Unknown};
            }
            if (unavailable)
            {
                return Status{ErrorCode::Unavailable};
            }
            const CookWidgetAsset& wa = static_cast<const CookWidgetAsset&>(asset);
            CookWidgetProduct product;
            product.cookedValue = wa.quality;
            if (!wa.fileName.IsEmpty())
            {
                Result<Array<byte>> bytes = ReadSourceBytes(ctx, wa.fileName.View());
                if (!bytes.HasValue())
                {
                    return Status{bytes.Error()};
                }
                product.cookedValue += static_cast<i32>(bytes.Value().Size());
            }
            return ctx.output->WriteObject(product);
        }
    };

    // An asset that reads one instance and references another (the two dependency kinds).
    class ChainAsset final : public Asset
    {
        RTTI_OBJECT(ChainAsset, Asset)
    public:
        Guid readDep;
        Guid refDep;
        void Serialize(ISerializer& ar) override
        {
            Asset::Serialize(ar);
            foundation::core::Serialize(ar, "readDep", readDep);
            foundation::core::Serialize(ar, "refDep", refDep);
        }
    };

    class ChainBuilder final : public DefaultAssetBuilder
    {
    public:
        static inline bool readsOnlyTheAsset = false;
        static inline u32 scans = 0; // how many times ScanDependencies ran
        static inline bool declaresStream = false; // a "sidecar" stream beside the envelope
        static inline bool buildsCode = false;     // cooks only from code records

        [[nodiscard]] bool BuildsCode() const override { return buildsCode; }

        [[nodiscard]] bool ScanReadsOnlyTheAsset() const override { return readsOnlyTheAsset; }
        [[nodiscard]] const TypeInfo* AssetType() const override
        {
            return &ChainAsset::StaticType();
        }
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &CookWidgetProduct::StaticType();
        }
        void ScanDependencies(const Asset& asset, AssetBuildContext&,
                              AssetDependencies& out) override
        {
            ++scans;
            if (declaresStream)
            {
                out.sourceStreams.PushBack(String(u8"sidecar"));
            }
            const ChainAsset& ca = static_cast<const ChainAsset&>(asset);
            if (ca.readDep != Guid{})
            {
                out.reads.PushBack(ca.readDep);
            }
            if (ca.refDep != Guid{})
            {
                out.references.PushBack(ca.refDep);
            }
        }
        [[nodiscard]] Status Build(const Asset&, AssetBuildContext& ctx) override
        {
            CookWidgetProduct product;
            product.cookedValue = 42;
            return ctx.output->WriteObject(product);
        }
    };

    // A platform-variant asset: its product depends on the export target, so it
    // cooks per target and is salted in the recipe, never copied forward. The product's cookedValue
    // encodes the target (999 for astc, else 100) beside a data sidecar, so a test can see it recooked.
    class VariantAsset final : public Asset
    {
        RTTI_OBJECT(VariantAsset, Asset)
    public:
        void Serialize(ISerializer& ar) override { Asset::Serialize(ar); }
    };

    class VariantBuilder final : public DefaultAssetBuilder
    {
    public:
        [[nodiscard]] const TypeInfo* AssetType() const override
        {
            return &VariantAsset::StaticType();
        }
        [[nodiscard]] const TypeInfo* ProductType() const override
        {
            return &CookWidgetProduct::StaticType();
        }
        [[nodiscard]] BuildVariance Variance() const override
        {
            return BuildVariance::PlatformVariant;
        }
        [[nodiscard]] Status Build(const Asset&, AssetBuildContext& ctx) override
        {
            CookWidgetProduct product;
            product.cookedValue = (ctx.target != nullptr && ctx.target->astc) ? 999 : 100;
            const Status wrote = ctx.output->WriteObject(product);
            if (!wrote.IsOk())
            {
                return wrote;
            }
            // A data sidecar too, so copy-forward's stream copy is exercised for the invariant case.
            const byte payload[1] = {static_cast<byte>(product.cookedValue)};
            return ctx.output->WriteData(u8"data", Span<const byte>(payload, 1));
        }
    };

    void EnsureRegistered()
    {
        static bool done = false;
        if (done)
        {
            return;
        }
        done = true;
        GlobalTypeRegistry().Register(CookWidgetAsset::StaticType());
        GlobalTypeRegistry().Register(CookWidgetProduct::StaticType());
        GlobalTypeRegistry().Register(ChainAsset::StaticType());
        GlobalTypeRegistry().Register(VariantAsset::StaticType());
        RegisterSerializable<CookWidgetAsset>();
        RegisterSerializable<CookWidgetProduct>();
        RegisterSerializable<ChainAsset>();
        RegisterSerializable<VariantAsset>();
    }

    // === Fixture: a temp project tree with the four mounts ===

    struct Fixture
    {
        String root;
        UniquePtr<vfs::NativeFileSystem> contentFs, cookedFs, sourcesFs, cacheFs;
        UniquePtr<content::ContentDatabase> sourceDb, cookedDb;
        BuilderRegistry builders{DefaultAllocator()};

        explicit Fixture(StringView name)
        {
            EnsureRegistered();
            root = String(name);
            RemoveTree();
            for (StringView dir : {u8"Content", u8"Cooked", u8"Sources", u8"Cache"})
            {
                (void)CreateDirectory(root.AsView());
                (void)CreateDirectory(PathJoin(root.AsView(), dir).AsView());
            }
            contentFs = MakeUnique<vfs::NativeFileSystem>(
                DefaultAllocator(), PathJoin(root.AsView(), u8"Content").AsView(), DefaultAllocator());
            cookedFs = MakeUnique<vfs::NativeFileSystem>(
                DefaultAllocator(), PathJoin(root.AsView(), u8"Cooked").AsView(), DefaultAllocator());
            sourcesFs = MakeUnique<vfs::NativeFileSystem>(
                DefaultAllocator(), PathJoin(root.AsView(), u8"Sources").AsView(), DefaultAllocator());
            cacheFs = MakeUnique<vfs::NativeFileSystem>(
                DefaultAllocator(), PathJoin(root.AsView(), u8"Cache").AsView(), DefaultAllocator());
            OpenDbs();

            builders.Register(UniquePtr<IAssetBuilder>(DefaultAllocator().New<CookWidgetBuilder>(),
                                                       DefaultAllocator()));
            builders.Register(UniquePtr<IAssetBuilder>(DefaultAllocator().New<ChainBuilder>(),
                                                       DefaultAllocator()));
            builders.Register(UniquePtr<IAssetBuilder>(DefaultAllocator().New<VariantBuilder>(),
                                                       DefaultAllocator()));
            CookWidgetBuilder::version = 1;
            CookWidgetBuilder::environment = 0;
            CookWidgetBuilder::fail = false;
            CookWidgetBuilder::unavailable = false;
            ChainBuilder::readsOnlyTheAsset = false;
            ChainBuilder::scans = 0;
            ChainBuilder::declaresStream = false;
            ChainBuilder::buildsCode = false;
        }

        ~Fixture() { RemoveTree(); }

        void OpenDbs()
        {
            sourceDb = MakeUnique<content::ContentDatabase>(DefaultAllocator(), DefaultAllocator(), *contentFs,
                                                            BinarySerializerFactory(), u8".xasset");
            cookedDb = MakeUnique<content::ContentDatabase>(DefaultAllocator(), DefaultAllocator(), *cookedFs,
                                                            BinarySerializerFactory(), u8".rasset");
        }

        // Re-open both DBs from disk (a fresh editor session).
        void Reopen()
        {
            sourceDb.Reset();
            cookedDb.Reset();
            OpenDbs();
        }

        [[nodiscard]] CookDriver MakeDriver()
        {
            return CookDriver(DefaultAllocator(), *sourceDb, *cookedDb, builders,
                              sourcesFs.Get(), cacheFs.Get());
        }

        Guid AddWidget(StringView name, i32 quality, StringView file = {})
        {
            content::Instance* inst =
                sourceDb->RootGroup()->CreateInstance(name, CookWidgetAsset::StaticType());
            REQUIRE(inst != nullptr);
            CookWidgetAsset asset;
            asset.quality = quality;
            asset.fileName = foundation::vfs::SourcePath(file);
            REQUIRE(inst->WriteObject(asset).IsOk());
            return inst->Id();
        }

        Guid AddVariant(StringView name)
        {
            content::Instance* inst =
                sourceDb->RootGroup()->CreateInstance(name, VariantAsset::StaticType());
            REQUIRE(inst != nullptr);
            VariantAsset asset;
            REQUIRE(inst->WriteObject(asset).IsOk());
            return inst->Id();
        }

        Guid AddChain(StringView name, const Guid& readDep, const Guid& refDep = {})
        {
            content::Instance* inst =
                sourceDb->RootGroup()->CreateInstance(name, ChainAsset::StaticType());
            REQUIRE(inst != nullptr);
            ChainAsset asset;
            asset.readDep = readDep;
            asset.refDep = refDep;
            REQUIRE(inst->WriteObject(asset).IsOk());
            return inst->Id();
        }

        void WriteSourceFile(StringView name, StringView text)
        {
            REQUIRE(sourcesFs->AsWritable()
                        ->Save(name, Span<const byte>(reinterpret_cast<const byte*>(text.Data()),
                                                      text.Size()))
                        .IsOk());
        }

        [[nodiscard]] i32 CookedValue(const Guid& id)
        {
            RefPtr<ISerializable> obj = cookedDb->ReadObject(id);
            auto* product = Cast<CookWidgetProduct>(obj.Get());
            return (product != nullptr) ? product->cookedValue : -1;
        }

        void RemoveTree()
        {
            // Best-effort recursive cleanup through the native mounts.
            for (StringView dir : {u8"Content", u8"Cooked", u8"Sources", u8"Cache"})
            {
                vfs::NativeFileSystem fs(PathJoin(root.AsView(), dir).AsView(), DefaultAllocator());
                Array<vfs::DirEntry> entries;
                if (fs.AsEnumerable()->Enumerate(u8"", entries).IsOk())
                {
                    for (const vfs::DirEntry& e : entries)
                    {
                        if (!e.isDirectory)
                        {
                            (void)fs.AsWritable()->Delete(e.name.AsView());
                        }
                    }
                }
                (void)RemoveDirectory(PathJoin(root.AsView(), dir).AsView());
            }
            (void)RemoveDirectory(root.AsView());
        }
    };

    // Waits into the next whole second: what was written before it reads as unchanged since a
    // hash taken now (a file's time is in whole seconds, and one written in the second of its hash
    // is not trusted).
    void NextSecond()
    {
        const i64 now = GetUnixTime();
        while (GetUnixTime() == now)
        {
            SleepMilliseconds(20);
        }
    }

    usize PlanDirty(CookDriver& driver)
    {
        CookPlan p = driver.Plan();
        return p.dirty.Size();
    }
}

RTTI_DEFINE_OBJECT(CookWidgetAsset, "rtti::pipeline::editor::test")
RTTI_DEFINE_OBJECT(CookWidgetProduct, "rtti::pipeline::editor::test")
RTTI_DEFINE_OBJECT(ChainAsset, "rtti::pipeline::editor::test")
RTTI_DEFINE_OBJECT(VariantAsset, "rtti::pipeline::editor::test")

TEST_CASE("cook: full cook then clean; products carry the source guid + product type")
{
    Fixture fx(u8"scratch_cook_test_a");
    fx.WriteSourceFile(u8"a.txt", u8"12345");
    const Guid a = fx.AddWidget(u8"A", 10, u8"a.txt");
    const Guid b = fx.AddWidget(u8"B", 20);

    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    CHECK(plan.dirty.Size() == 2u);
    CHECK(plan.upToDate == 0u);

    CookStats stats = driver.Execute(plan);
    CHECK(stats.cooked == 2u);
    CHECK(stats.failed == 0u);
    // The hot-reload handoff lists exactly the rebuilt products.
    REQUIRE(stats.cookedProducts.Size() == 2u);
    bool sawA = false, sawB = false;
    for (const Guid& g : stats.cookedProducts)
    {
        sawA = sawA || g == a;
        sawB = sawB || g == b;
    }
    CHECK(sawA);
    CHECK(sawB);

    // Product guid = source guid; typed as the builder's product; content is the bake.
    content::Instance* productA = fx.cookedDb->GetInstance(a);
    REQUIRE(productA != nullptr);
    CHECK(productA->TypeName() == StringView(u8"CookWidgetProduct"));
    CHECK(fx.CookedValue(a) == 15); // quality 10 plus 5 file bytes
    CHECK(fx.CookedValue(b) == 20);

    // Everything clean on the next plan.
    CookPlan again = driver.Plan();
    CHECK(again.dirty.IsEmpty());
    CHECK(again.upToDate == 2u);
}

TEST_CASE("cook: source-file edit dirties exactly the consumer; settings + version dirty too")
{
    Fixture fx(u8"scratch_cook_test_b");
    fx.WriteSourceFile(u8"a.txt", u8"12345");
    const Guid a = fx.AddWidget(u8"A", 10, u8"a.txt");
    (void)fx.AddWidget(u8"B", 20);

    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    (void)driver.Execute(plan);
    REQUIRE(PlanDirty(driver) == 0u);

    // File content change (different size, so the stat memo can't false-negative).
    fx.WriteSourceFile(u8"a.txt", u8"1234567");
    CookPlan p1 = driver.Plan();
    REQUIRE(p1.dirty.Size() == 1u);
    CHECK(p1.dirty[0].source == a);
    (void)driver.Execute(p1);
    CHECK(fx.CookedValue(a) == 17);

    // Import-settings change (rewriting the instance's object moves the envelope hash).
    {
        content::Instance* inst = fx.sourceDb->GetInstance(a);
        CookWidgetAsset asset;
        asset.quality = 11;
        asset.fileName = foundation::vfs::SourcePath(u8"a.txt");
        REQUIRE(inst->WriteObject(asset).IsOk());
    }
    CookPlan p2 = driver.Plan();
    REQUIRE(p2.dirty.Size() == 1u);
    (void)driver.Execute(p2);
    CHECK(fx.CookedValue(a) == 18);

    // A builder version bump re-cooks every product of that builder.
    CookWidgetBuilder::version = 2;
    CookPlan p3 = driver.Plan();
    CHECK(p3.dirty.Size() == 2u);
    (void)driver.Execute(p3);

    // So does a change of what the builder compiles against (a script cook's surface).
    CookWidgetBuilder::environment = 0x5EED;
    CookPlan p4 = driver.Plan();
    CHECK(p4.dirty.Size() == 2u);
    (void)driver.Execute(p4);
    CHECK(driver.Plan().dirty.IsEmpty());
}

TEST_CASE("cook: read deps chain hashes + order; references never dirty their consumer")
{
    Fixture fx(u8"scratch_cook_test_c");
    fx.WriteSourceFile(u8"tex.bin", u8"xx");
    const Guid texture = fx.AddWidget(u8"Texture", 1, u8"tex.bin");

    // Material reads the texture; Scene references the texture.
    Guid material, scene;
    {
        content::Instance* inst =
            fx.sourceDb->RootGroup()->CreateInstance(u8"Material", ChainAsset::StaticType());
        ChainAsset asset;
        asset.readDep = texture;
        REQUIRE(inst->WriteObject(asset).IsOk());
        material = inst->Id();
    }
    {
        content::Instance* inst =
            fx.sourceDb->RootGroup()->CreateInstance(u8"Scene", ChainAsset::StaticType());
        ChainAsset asset;
        asset.refDep = texture;
        REQUIRE(inst->WriteObject(asset).IsOk());
        scene = inst->Id();
    }

    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    REQUIRE(plan.dirty.Size() == 3u);

    // Dependency order: the texture (level 0) cooks before the material (level 1).
    usize texIndex = 99, matIndex = 99;
    for (usize i = 0; i < plan.dirty.Size(); ++i)
    {
        if (plan.dirty[i].source == texture)
        {
            texIndex = i;
        }
        if (plan.dirty[i].source == material)
        {
            matIndex = i;
        }
    }
    CHECK(texIndex < matIndex);
    (void)driver.Execute(plan);
    REQUIRE(PlanDirty(driver) == 0u);

    // Editing the texture's file dirties the texture and material (read chain), not the scene.
    fx.WriteSourceFile(u8"tex.bin", u8"xxxx");
    CookPlan p = driver.Plan();
    REQUIRE(p.dirty.Size() == 2u);
    bool sawScene = false;
    for (const CookItem& item : p.dirty)
    {
        sawScene = sawScene || item.source == scene;
    }
    CHECK_FALSE(sawScene);
}

TEST_CASE("cook: failures stay dirty and keep the record failed; orphans are swept")
{
    Fixture fx(u8"scratch_cook_test_d");
    const Guid a = fx.AddWidget(u8"A", 5);

    CookDriver driver = fx.MakeDriver();
    CookWidgetBuilder::fail = true;
    CookPlan plan = driver.Plan();
    CookStats stats = driver.Execute(plan);
    CHECK(stats.failed == 1u);

    // Failed cook: still dirty on the next plan (a failed record never reads clean).
    CHECK(PlanDirty(driver) == 1u);
    CookWidgetBuilder::fail = false;
    CookPlan retry = driver.Plan();
    (void)driver.Execute(retry);
    CHECK(PlanDirty(driver) == 0u);
    CHECK(fx.CookedValue(a) == 5);

    // Orphan: delete the source instance, and the plan sweeps its product and record.
    REQUIRE(fx.sourceDb->DeleteInstance(a).IsOk());
    CookPlan sweep = driver.Plan();
    REQUIRE(sweep.orphans.Size() == 1u);
    CHECK(sweep.orphans[0] == a);
    CookStats swept = driver.Execute(sweep);
    CHECK(swept.orphansSwept == 1u);
    CHECK(fx.cookedDb->GetInstance(a) == nullptr);
    CHECK(driver.Plan().orphans.IsEmpty());
}

// A builder that says what it needs is not here (a script whose language's plugin is not loaded): the
// item is skipped, not failed, and is not cooked again while its recipe holds; what the builder waits
// for is in its recipe (its version here), so it cooks once that arrives.
TEST_CASE("cook: an item whose builder is unavailable is skipped, not failed, and cooks once it is available")
{
    Fixture fx(u8"scratch_cook_test_skipped");
    const Guid a = fx.AddWidget(u8"A", 5);
    CookDriver driver = fx.MakeDriver();
    CookWidgetBuilder::unavailable = true;
    CookPlan plan = driver.Plan();
    const CookStats stats = driver.Execute(plan);
    CHECK(stats.skipped == 1u);
    CHECK(stats.failed == 0u);
    CHECK(stats.cooked == 0u);
    const CookRecord* record = driver.Db().Find(a);
    REQUIRE(record != nullptr);
    CHECK(record->skipped);
    CHECK_FALSE(record->failed);

    CHECK(PlanDirty(driver) == 0u); // not cooked again while nothing it waits for changed
    CookWidgetBuilder::unavailable = false; // the plugin arrives, which changes the builder's version
    CookWidgetBuilder::version = 2;
    CookPlan retry = driver.Plan();
    const CookStats cooked = driver.Execute(retry);
    CHECK(cooked.cooked == 1u);
    CHECK_FALSE(driver.Db().Find(a)->skipped);
    CHECK(PlanDirty(driver) == 0u);
    CHECK(fx.CookedValue(a) == 5);
}

// A type staged as it is (scenes and prefabs) is counted apart from one nothing can build.
TEST_CASE("cook: a source with no builder is unbuildable; one with a builder that does not read is unreadable")
{
    Fixture fx(u8"cook_unreadable_test");
    (void)fx.AddWidget(u8"good", 1);
    (void)fx.AddWidget(u8"bad", 1);
    const char8_t junk[] = u8"this is no widget";
    REQUIRE(fx.contentFs->AsWritable()
                ->Save(u8"bad.xasset", Span<const byte>(reinterpret_cast<const byte*>(junk), sizeof(junk) - 1))
                .IsOk());
    content::Instance* loose = fx.sourceDb->RootGroup()->CreateInstance(u8"loose", CookWidgetProduct::StaticType());
    REQUIRE(loose != nullptr);
    CookWidgetProduct product;
    REQUIRE(loose->WriteObject(product).IsOk());
    CookDriver driver = fx.MakeDriver();
    const CookPlan plan = driver.Plan();
    CHECK(plan.dirty.Size() == 1u); // good
    CHECK(plan.unreadable == 1u);   // bad: it has a builder, and would never cook
    CHECK(plan.unbuildable == 1u);  // loose: nothing builds its type
    CHECK(plan.staged == 0u);

    // Its type staged as it is: no longer unbuildable.
    fx.builders.RegisterStaged(CookWidgetProduct::StaticType());
    CookDriver stagedDriver = fx.MakeDriver();
    const CookPlan stagedPlan = stagedDriver.Plan();
    CHECK(stagedPlan.unbuildable == 0u);
    CHECK(stagedPlan.staged == 1u);
}

TEST_CASE("cook: pipeline db persists across sessions; corruption degrades to a full re-plan")
{
    Fixture fx(u8"scratch_cook_test_e");
    fx.WriteSourceFile(u8"a.txt", u8"123");
    (void)fx.AddWidget(u8"A", 1, u8"a.txt");
    (void)fx.AddWidget(u8"B", 2);

    {
        CookDriver driver = fx.MakeDriver();
        CookPlan plan = driver.Plan();
        (void)driver.Execute(plan);
    }

    // A fresh session (new driver, reopened DBs) sees everything clean.
    fx.Reopen();
    {
        CookDriver driver = fx.MakeDriver();
        CookPlan plan = driver.Plan();
        CHECK(plan.dirty.IsEmpty());
        CHECK(plan.upToDate == 2u);
    }

    // Corrupt cook.db: everything re-cooks, nothing crashes, output stays correct.
    const byte garbage[7] = {byte{1}, byte{2}, byte{3}, byte{4}, byte{5}, byte{6}, byte{7}};
    REQUIRE(fx.cacheFs->AsWritable()->Save(u8"cook.db", Span<const byte>(garbage, 7)).IsOk());
    {
        CookDriver driver = fx.MakeDriver();
        CookPlan plan = driver.Plan();
        CHECK(plan.dirty.Size() == 2u);
        CookStats stats = driver.Execute(plan);
        CHECK(stats.cooked == 2u);
    }
}

// A wide dependency level cooks in parallel on a real JobSystem. Product instances are
// pre-created serially, because creating them on worker threads would race the content DB's
// group tree and GUID index; workers only read the DB.
TEST_CASE("cook: a wide dependency level cooks in parallel on the JobSystem")
{
    Fixture fx(u8"scratch_cook_test_parallel");
    constexpr i32 kAssets = 48;
    Array<Guid> ids;
    for (i32 i = 0; i < kAssets; ++i)
    {
        String name(u8"W");
        name.PushBack(static_cast<utf8char>('a' + i % 26));
        name.PushBack(static_cast<utf8char>('a' + (i / 26) % 26));
        ids.PushBack(fx.AddWidget(name.AsView(), i));
    }

    JobSystem jobs(DefaultAllocator());
    CookDriver driver(DefaultAllocator(), *fx.sourceDb, *fx.cookedDb, fx.builders, fx.sourcesFs.Get(), fx.cacheFs.Get(),
                      &jobs);

    CookPlan plan = driver.Plan();
    REQUIRE(plan.dirty.Size() == static_cast<usize>(kAssets));
    CookStats stats = driver.Execute(plan);
    CHECK(stats.cooked == static_cast<usize>(kAssets));
    CHECK(stats.failed == 0u);

    // Every product exists with the right content; the follow-up plan is clean.
    for (i32 i = 0; i < kAssets; ++i)
    {
        CHECK(fx.CookedValue(ids[static_cast<usize>(i)]) == i);
    }
    CHECK(driver.Plan().dirty.IsEmpty());
}

TEST_CASE("cook variant axis: target cook recooks variant products + copies invariant ones forward")
{
    // Host cook (BC desktop), then a "web-astc" target cook into a separate DB:
    // the platform-variant product recooks with the target profile (100 becomes 999); the
    // invariant products are carried forward from the host DB, never rebuilt (the cook-stats assertion).
    Fixture fx(u8"scratch_cook_variant");
    fx.WriteSourceFile(u8"a.txt", u8"12345");
    const Guid inv1 = fx.AddWidget(u8"Inv1", 10, u8"a.txt"); // invariant (file-backed)
    const Guid inv2 = fx.AddWidget(u8"Inv2", 20);            // invariant
    const Guid var = fx.AddVariant(u8"Var");                 // platform-variant

    // --- host cook (the always-warm desktop DB) ---
    CookDriver host = fx.MakeDriver();
    CookPlan hostPlan = host.Plan();
    REQUIRE(hostPlan.dirty.Size() == 3u);
    CookStats hostStats = host.Execute(hostPlan);
    CHECK(hostStats.cooked == 3u);
    CHECK(hostStats.copiedForward == 0u);
    CHECK(fx.CookedValue(var) == 100); // host: BC profile (astc=false)

    // --- a per-target cooked DB and its own cook cache ---
    (void)CreateDirectory(PathJoin(fx.root.AsView(), u8"Cooked-astc").AsView());
    (void)CreateDirectory(PathJoin(fx.root.AsView(), u8"Cache-astc").AsView());
    vfs::NativeFileSystem targetCookedFs(PathJoin(fx.root.AsView(), u8"Cooked-astc").AsView(), DefaultAllocator());
    vfs::NativeFileSystem targetCacheFs(PathJoin(fx.root.AsView(), u8"Cache-astc").AsView(), DefaultAllocator());
    content::ContentDatabase targetDb(DefaultAllocator(), targetCookedFs, BinarySerializerFactory(), u8".rasset");

    CookTarget astc{String(u8"web-astc"), /*bc*/ false, /*astc*/ true, /*etc2*/ false};
    CookDriver target(DefaultAllocator(), *fx.sourceDb, targetDb, fx.builders, fx.sourcesFs.Get(), &targetCacheFs);
    target.SetTarget(astc);
    target.SetCopyForwardSource(*fx.cookedDb, host.Db());

    CookPlan targetPlan = target.Plan();
    REQUIRE(targetPlan.dirty.Size() == 3u); // fresh DB: everything is "dirty"
    CookStats targetStats = target.Execute(targetPlan);

    // The key property: exactly the one variant product cooked; the two invariant ones were
    // copied forward, not rebuilt.
    CHECK(targetStats.cooked == 1u);
    CHECK(targetStats.copiedForward == 2u);
    CHECK(targetStats.failed == 0u);

    // The variant product differs per target (ASTC branch); invariants match the host byte for byte.
    auto targetValue = [&](const Guid& id)
    {
        RefPtr<ISerializable> obj = targetDb.ReadObject(id);
        auto* p = Cast<CookWidgetProduct>(obj.Get());
        return (p != nullptr) ? p->cookedValue : -1;
    };
    CHECK(targetValue(var) == 999);          // recooked with the ASTC profile
    CHECK(targetValue(inv1) == fx.CookedValue(inv1)); // copied forward unchanged
    CHECK(targetValue(inv2) == fx.CookedValue(inv2));

    // The copied-forward invariant sidecar came across too (Var's "data" stream).
    UniquePtr<IStream> vdata = targetDb.GetInstance(var)->ReadData(u8"data");
    REQUIRE(vdata);
    CHECK(vdata->Size() == 1);

    // A second target cook is fully clean: nothing recooks, nothing re-copies.
    CHECK(target.Plan().dirty.IsEmpty());
}

TEST_CASE("cook variant axis: an invariant product that READS variant content recooks per target")
{
    // The salt must propagate through read-deps (CookDriverImpl folds each read's recipe). An
    // invariant builder whose product reads a variant product's content is effectively variant: its
    // recipe differs per target, so copy-forward must decline and it recooks; otherwise the target
    // DB would inherit host-BC-derived bytes.
    Fixture fx(u8"scratch_cook_variant_readchain");
    const Guid var = fx.AddVariant(u8"Var");         // platform-variant
    (void)fx.AddChain(u8"Reader", var);              // invariant builder, reads the variant
    const Guid plain = fx.AddWidget(u8"Plain", 7);   // invariant, reads nothing: copies forward

    CookDriver host = fx.MakeDriver();
    CookPlan hostPlan = host.Plan();
    CookStats hostStats = host.Execute(hostPlan);
    REQUIRE(hostStats.failed == 0u);
    REQUIRE(hostStats.cooked == 3u);

    (void)CreateDirectory(PathJoin(fx.root.AsView(), u8"Cooked-astc").AsView());
    (void)CreateDirectory(PathJoin(fx.root.AsView(), u8"Cache-astc").AsView());
    vfs::NativeFileSystem targetCookedFs(PathJoin(fx.root.AsView(), u8"Cooked-astc").AsView(), DefaultAllocator());
    vfs::NativeFileSystem targetCacheFs(PathJoin(fx.root.AsView(), u8"Cache-astc").AsView(), DefaultAllocator());
    content::ContentDatabase targetDb(DefaultAllocator(), targetCookedFs, BinarySerializerFactory(), u8".rasset");

    CookTarget astc{String(u8"web-astc"), false, true, false};
    CookDriver target(DefaultAllocator(), *fx.sourceDb, targetDb, fx.builders, fx.sourcesFs.Get(), &targetCacheFs);
    target.SetTarget(astc);
    target.SetCopyForwardSource(*fx.cookedDb, host.Db());

    CookPlan targetPlan = target.Plan();
    CookStats targetStats = target.Execute(targetPlan);

    // Var (variant) and Reader (reads var, salted recipe mismatch) both recook; only Plain copies.
    CHECK(targetStats.cooked == 2u);
    CHECK(targetStats.copiedForward == 1u);
    CHECK(targetStats.failed == 0u);

    // Plain (no variant input) came across unchanged.
    RefPtr<ISerializable> plainObj = targetDb.ReadObject(plain);
    auto* plainProduct = Cast<CookWidgetProduct>(plainObj.Get());
    REQUIRE(plainProduct != nullptr);
    CHECK(plainProduct->cookedValue == fx.CookedValue(plain));
}

TEST_CASE("cook: a same-size rewrite in the second of the last cook recooks; a product data version bump recooks")
{
    // The memo trusted a file with the same size and whole-second time, so a rewrite of the same
    // size inside the second the hash was taken kept the old product.
    Fixture fx(u8"scratch_cook_test_racy");
    fx.WriteSourceFile(u8"a.txt", u8"12345");
    const Guid a = fx.AddWidget(u8"A", 10, u8"a.txt");
    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    (void)driver.Execute(plan);

    fx.WriteSourceFile(u8"a.txt", u8"54321"); // same size, almost surely the same second
    CookPlan rewritten = driver.Plan();
    REQUIRE(rewritten.dirty.Size() == 1u);
    CHECK(rewritten.dirty[0].source == a);
    (void)driver.Execute(rewritten);

    // The recipe had the builder's version and not the data version of what it writes, so a
    // product format change that nobody mirrored into the builder's number kept old products.
    auto& product = const_cast<TypeInfo&>(CookWidgetProduct::StaticType());
    const u32 was = product.dataVersion;
    CookPlan settled = driver.Plan();
    (void)driver.Execute(settled); // whatever the last plan left
    product.dataVersion = was + 1;
    CHECK(driver.Plan().dirty.Size() == 1u);
    product.dataVersion = was;
}

TEST_CASE("cook: a scan its builder keeps is taken again while the asset's envelope is unchanged")
{
    // Every recook read and scanned every asset, so one import in a project of thousands of assets
    // waited tens of seconds for the cook.
    Fixture fx(u8"scratch_cook_test_kept_scan");
    ChainBuilder::readsOnlyTheAsset = true;
    const Guid w = fx.AddWidget(u8"W", 1);
    const Guid c = fx.AddChain(u8"C", w);
    NextSecond();
    {
        CookDriver driver = fx.MakeDriver();
        CookPlan plan = driver.Plan();
        CHECK(plan.dirty.Size() == 2u);
        (void)driver.Execute(plan);

        ChainBuilder::scans = 0;
        CHECK(PlanDirty(driver) == 0u);
        CHECK(ChainBuilder::scans == 0u);
    }

    // A new session takes it from the cook db.
    fx.Reopen();
    CookDriver driver = fx.MakeDriver();
    CHECK(PlanDirty(driver) == 0u);
    CHECK(ChainBuilder::scans == 0u);

    // What it reads changing still recooks it: the read's recipe is chained as before.
    content::Instance* widget = fx.sourceDb->GetInstance(w);
    REQUIRE(widget != nullptr);
    CookWidgetAsset changed;
    changed.quality = 2;
    REQUIRE(widget->WriteObject(changed).IsOk());
    CookPlan reread = driver.Plan();
    CHECK(reread.dirty.Size() == 2u);
    CHECK(ChainBuilder::scans == 0u);
    (void)driver.Execute(reread);

    // Its own envelope changing reads and scans it again.
    content::Instance* chain = fx.sourceDb->GetInstance(c);
    REQUIRE(chain != nullptr);
    ChainAsset moved;
    moved.readDep = w;
    moved.refDep = w;
    REQUIRE(chain->WriteObject(moved).IsOk());
    CookPlan rescanned = driver.Plan();
    CHECK(ChainBuilder::scans == 1u);
    REQUIRE(rescanned.dirty.Size() == 1u);
    CHECK(rescanned.dirty[0].source == c);
    CHECK(rescanned.dirty[0].deps.references.Size() == 1u);
}

TEST_CASE("cook: a builder that does not keep its scan scans every plan")
{
    Fixture fx(u8"scratch_cook_test_rescan");
    const Guid w = fx.AddWidget(u8"W", 1);
    (void)fx.AddChain(u8"C", w);
    NextSecond();
    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    (void)driver.Execute(plan);
    ChainBuilder::scans = 0;
    CHECK(PlanDirty(driver) == 0u);
    CHECK(ChainBuilder::scans == 1u);

    // The builder starting to keep it: the record holds no kept scan yet, so the plan scans once
    // and the clean item's record keeps what it found; the next plan takes that.
    ChainBuilder::readsOnlyTheAsset = true;
    CHECK(PlanDirty(driver) == 0u);
    CHECK(ChainBuilder::scans == 2u);
    CHECK(PlanDirty(driver) == 0u);
    CHECK(ChainBuilder::scans == 2u);

    // And stopping: a scan the record keeps is not taken for a builder that no longer allows it.
    ChainBuilder::readsOnlyTheAsset = false;
    CHECK(PlanDirty(driver) == 0u);
    CHECK(ChainBuilder::scans == 3u);
}

TEST_CASE("cook: a declared stream rewritten under an unchanged envelope recooks its asset")
{
    // The envelope's kept scan is taken again, but the stream it names is checked on its own.
    Fixture fx(u8"scratch_cook_test_kept_stream");
    ChainBuilder::readsOnlyTheAsset = true;
    ChainBuilder::declaresStream = true;
    const Guid w = fx.AddWidget(u8"W", 1);
    const Guid c = fx.AddChain(u8"C", w);
    content::Instance* chain = fx.sourceDb->GetInstance(c);
    REQUIRE(chain != nullptr);
    const byte first[] = {byte{1}, byte{2}, byte{3}};
    REQUIRE(chain->WriteData(u8"sidecar", Span<const byte>(first, 3)).IsOk());
    NextSecond();
    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    CHECK(plan.dirty.Size() == 2u);
    (void)driver.Execute(plan);
    ChainBuilder::scans = 0;
    CHECK(PlanDirty(driver) == 0u);
    CHECK(ChainBuilder::scans == 0u);

    // The same size, other bytes, a later second: the envelope is untouched, the stream is not.
    NextSecond();
    const byte second[] = {byte{4}, byte{5}, byte{6}};
    REQUIRE(chain->WriteData(u8"sidecar", Span<const byte>(second, 3)).IsOk());
    CookPlan rewritten = driver.Plan();
    CHECK(ChainBuilder::scans == 0u);
    REQUIRE(rewritten.dirty.Size() == 1u);
    CHECK(rewritten.dirty[0].source == c);
}

// A plugin's content in the editor's cook: held back until what is planned reaches it, cooked when
// shown (a scoped plan asks for it) and kept fresh after, cooked again when its salt (its plugin's
// version) changes, and swept when it goes (the plugin turned off).
TEST_CASE("cook driver: a held-back record cooks when reached or once shown, again on a new salt, and is swept when gone")
{
    Fixture f(u8"scratch_cook_held_back");
    const Guid glass = f.AddWidget(u8"heldGlass", 1);
    const Guid lonely = f.AddWidget(u8"heldLonely", 1);
    const Guid lamp = f.AddChain(u8"lamp", Guid{}, glass); // the project's own, referring to the plugin's glass
    const Guid named = f.AddWidget(u8"heldNamed", 1);     // nothing refers to it; a setting names it

    CookDriver driver = f.MakeDriver();
    driver.SetHeldBack([](const content::Instance& instance) { return instance.Name().StartsWith(u8"held"); });
    u64 salt = 1;
    driver.SetRecipeSalt([&salt](const content::Instance& instance) -> u64 { return instance.Name().StartsWith(u8"held") ? salt : 0; });
    const auto planned = [](const CookPlan& plan, const Guid& id)
    {
        for (const CookItem& item : plan.dirty)
            if (item.source == id)
                return true;
        return false;
    };

    Array<Guid> roots;
    roots.PushBack(named);
    driver.SetHeldBackRoots(Move(roots));
    CookPlan first = driver.Plan();
    CHECK(planned(first, named)); // a root of the held-back plan
    CHECK(planned(first, lamp));
    CHECK(planned(first, glass)); // reached through the lamp's reference
    CHECK_FALSE(planned(first, lonely));
    CHECK(first.heldBack == 1u);
    (void)driver.Execute(first);
    CHECK(f.CookedValue(glass) == 1); // the widget builder cooks its quality
    CHECK(f.CookedValue(lonely) == -1);

    // Shown: a scoped plan cooks it, and from then on the whole plan keeps it fresh.
    CookPlan shown = driver.PlanFor(Span<const Guid>(&lonely, 1));
    CHECK(planned(shown, lonely));
    (void)driver.Execute(shown);
    CookPlan settled = driver.Plan();
    CHECK(settled.dirty.IsEmpty());
    CHECK(settled.heldBack == 0u);
    CHECK(settled.upToDate == 4u);

    // A new plugin version cooks its content again, and nothing of the project's.
    salt = 2;
    CookPlan updated = driver.Plan();
    CHECK(planned(updated, glass));
    CHECK(planned(updated, lonely));
    CHECK_FALSE(planned(updated, lamp));
    (void)driver.Execute(updated);
    REQUIRE(f.sourceDb->DeleteInstance(named).IsOk());

    // The plugin turned off: its records leave the sources, and their products are swept.
    REQUIRE(f.sourceDb->DeleteInstance(glass).IsOk());
    REQUIRE(f.sourceDb->DeleteInstance(lonely).IsOk());
    CookPlan off = driver.Plan();
    CHECK(off.orphans.Size() == 3u);
}

TEST_CASE("cook driver: a code record plans, cooks, reads a content record and is swept when it goes, as content's do")
{
    Fixture fx(u8"scratch_cook_test_code");
    const Guid widget = fx.AddWidget(u8"Widget", 7);
    const Guid coin{0x1234, 0x5678};
    const auto code = [&](const Guid& reads)
    {
        RefPtr<ChainAsset> chain = MakeRef<ChainAsset>(DefaultAllocator());
        chain->readDep = reads; // a code record reading a content record
        Array<CodeRecord> records;
        records.PushBack(CodeRecord{coin, String(u8"Code/Pickups/Coin.as"), chain, String(u8"angelscript"), String(u8"Pickups/Coin.as")});
        return records;
    };

    CookDriver driver = fx.MakeDriver();
    driver.SetCode(code(widget));
    CookPlan plan = driver.Plan();
    REQUIRE(plan.dirty.Size() == 2u);
    CHECK(plan.dirty[0].source == widget); // what it reads cooks first
    CHECK(plan.dirty[1].source == coin);
    CookStats stats = driver.Execute(plan);
    CHECK(stats.cooked == 2u);
    CHECK(fx.CookedValue(coin) == 42);
    content::Instance* product = fx.cookedDb->GetInstance(coin);
    REQUIRE(product != nullptr);
    CHECK(product->Path() == u8"Code/Pickups/Coin.as"); // where its path says
    CHECK(driver.Plan().dirty.IsEmpty());

    // The record itself changes (it reads nothing now): it cooks again.
    driver.SetCode(code(Guid{}));
    CHECK(PlanDirty(driver) == 1u);
    CookPlan changed = driver.Plan();
    (void)driver.Execute(changed);

    // A content record it reads changes: it cooks again.
    driver.SetCode(code(widget));
    CookPlan reread = driver.Plan();
    (void)driver.Execute(reread);
    content::Instance* read = fx.sourceDb->GetInstance(widget);
    CookWidgetAsset edited;
    edited.quality = 8;
    REQUIRE(read->WriteObject(edited).IsOk());
    CHECK(PlanDirty(driver) == 2u);
    CookPlan again = driver.Plan();
    (void)driver.Execute(again);

    // Gone from the code: swept as any source that goes.
    driver.SetCode({});
    CookPlan sweep = driver.Plan();
    REQUIRE(sweep.orphans.Size() == 1u);
    CHECK(sweep.orphans[0] == coin);
    (void)driver.Execute(sweep);
    CHECK(fx.cookedDb->GetInstance(coin) == nullptr);
}

// Code cooks from code records alone: a content record of a type whose builder builds code (a code
// asset an older project kept) is not planned, while the same asset given as a code record cooks.
TEST_CASE("cook driver: a content record whose builder builds code is passed by; its code record cooks")
{
    Fixture fx(u8"scratch_cook_test_builds_code");
    ChainBuilder::buildsCode = true;
    const Guid old = fx.AddChain(u8"OldCode", Guid{});
    const Guid coin{0x4321, 0x8765};
    CookDriver driver = fx.MakeDriver();
    CookPlan plan = driver.Plan();
    CHECK(plan.dirty.IsEmpty());

    Array<CodeRecord> records;
    records.PushBack(CodeRecord{coin, String(u8"Code/Coin.as"), MakeRef<ChainAsset>(DefaultAllocator()), String(u8"angelscript"),
                                String(u8"Coin.as")});
    driver.SetCode(Move(records));
    CookPlan withCode = driver.Plan();
    REQUIRE(withCode.dirty.Size() == 1u);
    CHECK(withCode.dirty[0].source == coin);
    (void)driver.Execute(withCode);
    CHECK(fx.CookedValue(coin) == 42);
    CHECK(fx.CookedValue(old) == -1);
}
