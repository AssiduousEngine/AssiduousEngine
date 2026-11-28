// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The value-pool component manager (sparse set): add/get/has/remove by
// entity, dense contiguous iteration, swap-remove keeping the pack dense, generation
// staleness, the one-per-entity invariant, and manager-driven deferred lifecycle.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include <type_traits>

import foundation.core;
import foundation.scene;

using namespace foundation::core;
using namespace foundation::scene;

namespace
{
    // A plain value component.
    struct Health
    {
        f32 value = 100.0f;
    };

    // A concrete manager that records lifecycle calls (manager-driven hooks).
    class HealthManager : public ComponentManager<Health>
    {
    public:
        int created = 0, initialized = 0, destroyed = 0;

    protected:
        void OnComponentCreated(Health&, EntityHandle) override { ++created; }
        void OnComponentInitialized(Health&, EntityHandle) override { ++initialized; }
        void OnComponentDestroyed(Health&, EntityHandle) override { ++destroyed; }
    };

    constexpr EntityHandle E(u32 i, u32 g = 1) { return EntityHandle{i, g}; }
}

TEST_CASE("add/get/has/remove a component by entity")
{
    HealthManager mgr;
    CHECK_FALSE(mgr.Has(E(0)));
    Health& h = mgr.Add(E(0));
    h.value = 42.0f;
    CHECK(mgr.Has(E(0)));
    CHECK(mgr.Count() == 1);
    CHECK(mgr.Get(E(0))->value == doctest::Approx(42.0f));
    CHECK(mgr.Get(E(1)) == nullptr); // different entity, no component

    mgr.RemoveComponent(E(0));
    CHECK_FALSE(mgr.Has(E(0)));
    CHECK(mgr.Get(E(0)) == nullptr);
    CHECK(mgr.Count() == 0);
}

TEST_CASE("dense storage stays packed across a middle remove (swap-with-last)")
{
    HealthManager mgr;
    mgr.Add(E(0)).value = 10.0f;
    mgr.Add(E(1)).value = 20.0f;
    mgr.Add(E(2)).value = 30.0f;
    CHECK(mgr.Dense().Size() == 3);

    mgr.RemoveComponent(E(1)); // remove the middle one
    CHECK(mgr.Count() == 2);
    CHECK(mgr.Dense().Size() == 2); // still contiguous, no hole
    // remaining components are still reachable by their entity (regardless of order)
    CHECK(mgr.Get(E(0))->value == doctest::Approx(10.0f));
    CHECK(mgr.Get(E(2))->value == doctest::Approx(30.0f));
    CHECK(mgr.Get(E(1)) == nullptr);

    // every dense slot has a live owner with a resolvable component
    u32 seen = 0;
    mgr.ForEach(
        [&](const Health& c, EntityHandle owner)
        {
            ++seen;
            CHECK(mgr.Get(owner) == &c); // owner resolves back to this slot
        });
    CHECK(seen == 2);
}

TEST_CASE("generational staleness: a reused entity slot does not resolve an old handle")
{
    HealthManager mgr;
    mgr.Add(E(5, /*gen*/ 1)).value = 1.0f;
    mgr.RemoveComponent(E(5, 1));
    // slot index 5 reused by a new entity (generation 2) with its own component
    mgr.Add(E(5, 2)).value = 2.0f;

    CHECK(mgr.Get(E(5, 2))->value == doctest::Approx(2.0f)); // current occupant
    CHECK(mgr.Get(E(5, 1)) == nullptr);                      // stale handle: absent
    CHECK_FALSE(mgr.Has(E(5, 1)));
}

TEST_CASE("manager-driven lifecycle: create immediately, init deferred, destroy on remove")
{
    HealthManager mgr;
    mgr.Add(E(0));
    mgr.Add(E(1));
    CHECK(mgr.created == 2);
    CHECK(mgr.initialized == 0); // not yet: deferred

    mgr.InitializePendingComponents();
    CHECK(mgr.initialized == 2);

    // a component added then removed before init is never initialized
    mgr.Add(E(2));
    mgr.RemoveComponent(E(2));
    mgr.InitializePendingComponents();
    CHECK(mgr.initialized == 2); // still 2
    CHECK(mgr.destroyed == 1);

    // OnEntityDestroyed (the base hook the Scene calls) removes the component
    mgr.OnEntityDestroyed(E(0));
    CHECK_FALSE(mgr.Has(E(0)));
    CHECK(mgr.destroyed == 2);
}

TEST_CASE("component type id is stable + distinct per component type")
{
    HealthManager mgr;
    struct Mana
    {
        f32 v = 0;
    };
    ComponentManager<Mana> manaMgr;
    CHECK(mgr.ComponentType() == &TypeOf<Health>());
    CHECK(mgr.ComponentType() != manaMgr.ComponentType());
}

// The scene-side resolve for `entity.get(Type)`: resolve the manager by the component's
// reflected type, then re-resolve the live component on every access. That is what keeps it
// safe: a re-resolving handle survives the pool's swap-remove, where a cached (borrowed)
// component address would go stale or even point at a different entity's component.
TEST_CASE("scene: FindManagerByComponentType + re-resolution survives swap-remove / growth "
          "(entity.get safety, Correction 1)")
{
    Scene scene(DefaultAllocator(), u8"resolve");
    HealthManager* mgr = scene.AddSystem<HealthManager>();
    const EntityHandle e0 = scene.CreateEntity(u8"e0");
    const EntityHandle e1 = scene.CreateEntity(u8"e1");
    const EntityHandle e2 = scene.CreateEntity(u8"e2");
    mgr->Add(e0).value = 10.0f;
    mgr->Add(e1).value = 20.0f;
    mgr->Add(e2).value = 30.0f;

    // Resolve the manager by the component's reflected type (the entity.get type token).
    ComponentManagerBase* found = scene.FindManagerByComponentType(TypeOf<Health>());
    REQUIRE(found == static_cast<ComponentManagerBase*>(mgr));
    CHECK(scene.FindManagerByComponentType(TypeOf<int>()) == nullptr); // no manager, null

    // Shared-library identity: a clone of the TypeInfo (another library's copy, same id,
    // different address) must route to the same manager.
    const TypeInfo dupHealth = TypeOf<Health>();
    CHECK(scene.FindManagerByComponentType(dupHealth) == found);

    // Cache e2's current component address, which is what a borrowing handle would keep.
    Instance before = found->GetComponentInstance(e2);
    REQUIRE(before.Pointer() != nullptr);
    void* staleAddr = before.Pointer();
    CHECK(static_cast<Health*>(before.Pointer())->value == doctest::Approx(30.0f));

    // Remove another entity's component: swap-remove moves e2's component within the dense pool.
    mgr->RemoveComponent(e1);

    // Re-resolution (what entity.get does per access) still finds e2's real component...
    Instance after = found->GetComponentInstance(e2);
    REQUIRE(after.Pointer() != nullptr);
    CHECK(static_cast<Health*>(after.Pointer())->value == doctest::Approx(30.0f));
    CHECK(after.Pointer() != staleAddr); // ...and it moved, so the cached borrow would be wrong

    // Pool growth (realloc): re-resolution still correct.
    for (int i = 0; i < 32; ++i)
    {
        mgr->Add(scene.CreateEntity(u8"filler")).value = 1.0f;
    }
    Instance grown = found->GetComponentInstance(e2);
    REQUIRE(grown.Pointer() != nullptr);
    CHECK(static_cast<Health*>(grown.Pointer())->value == doctest::Approx(30.0f));

    // Component removed: re-resolution is a clean empty Instance (no-op, no crash).
    mgr->RemoveComponent(e2);
    CHECK(found->GetComponentInstance(e2).Pointer() == nullptr);
}

// The full entity.get(Type) resolver: MakeComponentRef packages {scene, entity, manager} into a
// resolve-mode Variant, so ToInstance() (what a script get/set/call goes through) recomputes the
// live component address every time, joining FindManagerByComponentType and Variant resolve mode.
TEST_CASE("scene: MakeComponentRef gives a RESOLVE Variant that re-resolves the live component")
{
    Scene scene(DefaultAllocator(), u8"ref");
    HealthManager* mgr = scene.AddSystem<HealthManager>();
    const EntityHandle e0 = scene.CreateEntity(u8"e0");
    const EntityHandle e1 = scene.CreateEntity(u8"e1");
    mgr->Add(e0).value = 11.0f;
    mgr->Add(e1).value = 22.0f;

    CHECK(scene.MakeComponentRef(e1, TypeOf<int>()).IsEmpty()); // no manager for that type

    Variant ref = scene.MakeComponentRef(e1, TypeOf<Health>());
    CHECK(ref.IsResolving());
    CHECK(ref.Type() == &TypeOf<Health>());

    Instance i0 = ToInstance(ref);
    REQUIRE(i0.Pointer() != nullptr);
    CHECK(static_cast<Health*>(i0.Pointer())->value == doctest::Approx(22.0f));
    void* stale = i0.Pointer();

    // Swap-remove e0 moves e1's component; the same ref re-resolves to the moved component.
    mgr->RemoveComponent(e0);
    Instance i1 = ToInstance(ref);
    REQUIRE(i1.Pointer() != nullptr);
    CHECK(static_cast<Health*>(i1.Pointer())->value == doctest::Approx(22.0f));
    CHECK(i1.Pointer() != stale);

    // Component removed: the ref resolves to empty (a script get/set/call no-ops).
    mgr->RemoveComponent(e1);
    CHECK(ToInstance(ref).Pointer() == nullptr);
}

// A component handle reads back as its scene and entity (what a binding holding the component by
// value keeps); any other Variant is not one.
TEST_CASE("scene: a component handle reads back as its scene and entity")
{
    Scene scene(DefaultAllocator(), u8"read");
    HealthManager* mgr = scene.AddSystem<HealthManager>();
    const EntityHandle e = scene.CreateEntity(u8"e");
    mgr->Add(e);

    Scene* from = nullptr;
    EntityHandle entity;
    CHECK(ReadComponentRef(scene.MakeComponentRef(e, TypeOf<Health>()), from, entity));
    CHECK(from == &scene);
    CHECK(entity == e);
    CHECK_FALSE(ReadComponentRef(Variant::From<i32>(4), from, entity));
    CHECK_FALSE(ReadComponentRef(Variant{}, from, entity));
}

namespace
{
    // Its destroy hook removes another entity's component and adds one, as a behaviour's onDestroy
    // might, and records what it was handed.
    class ChurningManager final : public ComponentManager<Health>
    {
    public:
        EntityHandle alsoRemove = EntityHandle::Invalid();
        EntityHandle add = EntityHandle::Invalid();
        Array<f32> told;
        bool foundSelf = false;

    protected:
        void OnComponentDestroyed(Health& h, EntityHandle e) override
        {
            told.PushBack(h.value);
            foundSelf = foundSelf || Has(e);
            if (alsoRemove.IsAssigned())
            {
                const EntityHandle other = alsoRemove;
                alsoRemove = EntityHandle::Invalid();
                RemoveComponent(other);
            }
            if (add.IsAssigned())
            {
                Add(add).value = 99.0f;
                add = EntityHandle::Invalid();
            }
        }
    };
}

TEST_CASE("a destroy hook that removes and adds components of its own manager leaves the pool whole")
{
    ChurningManager mgr;
    mgr.Add(E(0)).value = 1.0f;
    mgr.Add(E(1)).value = 2.0f;
    mgr.Add(E(2)).value = 3.0f;
    mgr.alsoRemove = E(2); // the last one, which the first remove swaps into the hole
    mgr.add = E(3);
    mgr.RemoveComponent(E(0));
    REQUIRE(mgr.told.Size() == 2u);
    CHECK(mgr.told[0] == doctest::Approx(1.0f)); // the removed value, not what took its place
    CHECK(mgr.told[1] == doctest::Approx(3.0f));
    CHECK_FALSE(mgr.foundSelf); // gone from the pool before the hook
    CHECK(mgr.Count() == 2u);
    CHECK_FALSE(mgr.Has(E(0)));
    CHECK_FALSE(mgr.Has(E(2)));
    REQUIRE(mgr.Get(E(1)) != nullptr);
    CHECK(mgr.Get(E(1))->value == doctest::Approx(2.0f));
    REQUIRE(mgr.Get(E(3)) != nullptr);
    CHECK(mgr.Get(E(3))->value == doctest::Approx(99.0f));
}

TEST_CASE("component pool: lookups and walks over 10k components, timed (perf case)")
{
    constexpr u32 kCount = 10000;
    constexpr u32 kRounds = 200;
    HealthManager mgr;
    for (u32 i = 0; i < kCount; ++i)
    {
        mgr.Add(E(i)).value = 1.0f;
    }
    f64 sum = 0.0;
    Stopwatch lookups = Stopwatch::StartNew();
    for (u32 r = 0; r < kRounds; ++r)
    {
        for (u32 i = 0; i < kCount; ++i)
        {
            if (const Health* h = mgr.Get(E(i)))
            {
                sum += h->value;
            }
        }
    }
    const f64 lookupMs = lookups.Elapsed().AsMilliseconds();
    Stopwatch walks = Stopwatch::StartNew();
    for (u32 r = 0; r < kRounds; ++r)
    {
        mgr.ForEach([&sum](const Health& h, EntityHandle) { sum += h.value; });
    }
    const f64 walkMs = walks.Elapsed().AsMilliseconds();
    CHECK(sum == doctest::Approx(2.0 * kCount * kRounds));
    MESSAGE("Get x " << kCount * kRounds << ": " << lookupMs << " ms; ForEach of " << kCount << " x " << kRounds << ": " << walkMs
                     << " ms");

    // The same with one component leaving (removed mid-step, the step not over): every lookup and
    // every walk checks the mark.
    REQUIRE(mgr.MarkLeaving(E(kCount / 2)));
    f64 sumLeaving = 0.0;
    Stopwatch leavingLookups = Stopwatch::StartNew();
    for (u32 r = 0; r < kRounds; ++r)
    {
        for (u32 i = 0; i < kCount; ++i)
        {
            if (const Health* h = mgr.Get(E(i)))
            {
                sumLeaving += h->value;
            }
        }
    }
    const f64 leavingLookupMs = leavingLookups.Elapsed().AsMilliseconds();
    Stopwatch leavingWalks = Stopwatch::StartNew();
    for (u32 r = 0; r < kRounds; ++r)
    {
        mgr.ForEach([&sumLeaving](const Health& h, EntityHandle) { sumLeaving += h.value; });
    }
    const f64 leavingWalkMs = leavingWalks.Elapsed().AsMilliseconds();
    CHECK(sumLeaving == doctest::Approx(2.0 * (kCount - 1) * kRounds));
    MESSAGE("one leaving: Get x " << kCount * kRounds << ": " << leavingLookupMs << " ms; ForEach of " << kCount << " x " << kRounds
                                  << ": " << leavingWalkMs << " ms");
}

// A pointer from Get stays good while the storage revision is unchanged: it changes on every add
// and removal (each may move the pool), never on a read or a write through a component.
TEST_CASE("scene: a component manager's storage revision changes when a component may move")
{
    Scene scene(DefaultAllocator(), u8"revision");
    HealthManager* mgr = scene.AddSystem<HealthManager>();
    const EntityHandle a = scene.CreateEntity(u8"a");
    const EntityHandle b = scene.CreateEntity(u8"b");

    const u64 empty = mgr->StorageRevision();
    mgr->Add(a).value = 1.0f;
    const u64 one = mgr->StorageRevision();
    CHECK(one != empty);
    Health* held = mgr->Edit(a);
    held->value = 5.0f; // reads and writes leave it
    CHECK(mgr->Get(a) != nullptr);
    CHECK(mgr->StorageRevision() == one);
    mgr->Add(b).value = 2.0f;
    CHECK(mgr->StorageRevision() != one);
    const u64 two = mgr->StorageRevision();
    mgr->RemoveComponent(a); // b swaps into a's slot
    CHECK(mgr->StorageRevision() != two);
    CHECK(mgr->Get(b)->value == doctest::Approx(2.0f));
}

TEST_CASE("component forms: Get reads, Edit writes, and each iteration says which it is")
{
    HealthManager mgr;
    mgr.Add(E(0)).value = 1.0f;
    mgr.Add(E(1)).value = 2.0f;
    static_assert(std::is_same_v<decltype(mgr.Get(E(0))), const Health*>, "Get hands out a read-only component");
    static_assert(std::is_same_v<decltype(mgr.Edit(E(0))), Health*>, "Edit hands out a writable one");

    REQUIRE(mgr.Edit(E(0)) != nullptr);
    mgr.Edit(E(0))->value = 5.0f;
    CHECK(mgr.Get(E(0))->value == 5.0f);
    CHECK(mgr.Edit(E(7)) == nullptr); // absent, as Get

    f32 sum = 0.0f;
    mgr.ForEach([&](const Health& h, EntityHandle) { sum += h.value; });
    CHECK(sum == 7.0f);
    mgr.ForEachEdit([](Health& h, EntityHandle) { h.value += 1.0f; });
    mgr.ForEachUnmarked([](Health& h, EntityHandle) { h.value *= 2.0f; });
    for (Health& h : mgr.DenseUnmarked())
        h.value -= 1.0f;
    CHECK(mgr.Get(E(0))->value == 11.0f); // (5 + 1) * 2 - 1
    CHECK(mgr.Dense()[1].value == 5.0f);  // (2 + 1) * 2 - 1

    // Reflection: the read form and the write form reach the same component.
    CHECK(mgr.GetComponentInstance(E(1)).Pointer() == mgr.EditComponentInstance(E(1)).Pointer());
    CHECK(mgr.EditComponentInstance(E(9)).IsEmpty());
}

namespace
{
    bool Listed(Span<const EntityHandle> marked, EntityHandle entity)
    {
        for (const EntityHandle listed : marked)
            if (listed == entity)
                return true;
        return false;
    }
}

TEST_CASE("marking: off by default, and then every write form lists the component once")
{
    HealthManager mgr;
    (void)mgr.Add(E(0));
    (void)mgr.Add(E(1));
    (void)mgr.Add(E(2));
    mgr.Edit(E(0))->value = 3.0f;
    CHECK(mgr.Marked().IsEmpty()); // off: no list kept
    CHECK_FALSE(mgr.IsMarking());

    mgr.SetMarking(true);
    CHECK(mgr.Marked().IsEmpty());
    (void)mgr.Get(E(0));
    mgr.ForEach([](const Health&, EntityHandle) {});
    for (Health& h : mgr.DenseUnmarked())
        h.value += 0.0f;
    mgr.ForEachUnmarked([](Health&, EntityHandle) {});
    (void)mgr.GetComponentInstance(E(1));
    CHECK(mgr.Marked().IsEmpty()); // reads and the unmarked forms do not mark

    mgr.Edit(E(0))->value = 4.0f;
    mgr.Edit(E(0))->value = 5.0f;
    REQUIRE(mgr.Marked().Size() == 1u); // marked twice, listed once
    CHECK(mgr.Marked()[0] == E(0));
    (void)mgr.EditComponentInstance(E(1));
    CHECK(Listed(mgr.Marked(), E(1)));
    mgr.ClearMarked();
    CHECK(mgr.Marked().IsEmpty());

    mgr.ForEachEdit([](Health&, EntityHandle) {});
    CHECK(mgr.Marked().Size() == 3u);
    mgr.ClearMarked();

    mgr.Mark(E(2)); // a writer with no typed access (a script's property set)
    CHECK(Listed(mgr.Marked(), E(2)));
    mgr.ClearMarked();

    (void)mgr.Add(E(3)); // added: its caller fills it in after the hook
    CHECK(Listed(mgr.Marked(), E(3)));
    mgr.ClearMarked();
    REQUIRE(mgr.MarkLeaving(E(3)));
    (void)mgr.Add(E(3)); // given back in the same step: no hook tells of it
    CHECK(Listed(mgr.Marked(), E(3)));

    mgr.SetMarking(false);
    CHECK(mgr.Marked().IsEmpty()); // turned off: the list goes
    mgr.Edit(E(0))->value = 1.0f;
    CHECK(mgr.Marked().IsEmpty());
}

TEST_CASE("marking: a removed component leaves the list, and the one swapped into its slot keeps its own mark")
{
    HealthManager mgr;
    mgr.SetMarking(true);
    (void)mgr.Add(E(0));
    (void)mgr.Add(E(1));
    (void)mgr.Add(E(2));
    mgr.ClearMarked();
    mgr.Edit(E(0))->value = 1.0f; // marked, then removed: E(2) swaps into its slot
    mgr.Remove(E(0));
    CHECK(mgr.Marked().IsEmpty());
    CHECK(mgr.Get(E(2)) != nullptr);

    mgr.Edit(E(2))->value = 2.0f; // the last one marked, then another removed before it
    mgr.Remove(E(1));
    REQUIRE(mgr.Marked().Size() == 1u);
    CHECK(mgr.Marked()[0] == E(2));
    mgr.Edit(E(2))->value = 3.0f; // still listed: no second entry
    CHECK(mgr.Marked().Size() == 1u);

    mgr.ClearMarked();
    mgr.Edit(E(2))->value = 4.0f;
    mgr.Remove(E(2));
    (void)mgr.Add(E(2)); // back, and marked as added: listed once
    CHECK(mgr.Marked().Size() == 1u);
}

TEST_CASE("marking: in Debug, a component written round Edit is caught by the consumer's check")
{
    HealthManager mgr;
    mgr.SetMarking(true);
    (void)mgr.Add(E(0));
    (void)mgr.Add(E(1));
    mgr.ClearMarked();
    // What the consumer holds: every component's value as last synced.
    f32 held[2] = {100.0f, 100.0f};
    int mismatches = 0;
    mgr.SetMarkCheck(
        [&](const Health& h, EntityHandle e)
        {
            const bool same = h.value == held[e.index];
            mismatches += same ? 0 : 1;
            return same;
        });
    (void)mgr.Marked();
    CHECK(mismatches == 0);
    mgr.Edit(E(0))->value = 7.0f;                 // marked: not the check's business
    mgr.DenseUnmarked()[1].value = 8.0f;          // the bypass
    (void)mgr.Marked();
#if BUILD_DEBUG
    CHECK(mismatches == 1); // E(1) reported (and logged), E(0) passed by as marked
#else
    CHECK(mismatches == 0); // the check runs in Debug builds only
#endif
}

TEST_CASE("marking: a removed component is listed as removed until ClearMarked, and nothing is listed with marking off")
{
    HealthManager mgr;
    (void)mgr.Add(E(0));
    (void)mgr.Add(E(1));
    mgr.Remove(E(0));
    CHECK(mgr.Removed().IsEmpty()); // off: no list
    mgr.SetMarking(true);
    mgr.Remove(E(1));
    REQUIRE(mgr.Removed().Size() == 1u);
    CHECK(mgr.Removed()[0] == E(1));
    (void)mgr.Add(E(1)); // back again: in both lists, the consumer drops then adds
    CHECK(Listed(mgr.Marked(), E(1)));
    CHECK(mgr.Removed().Size() == 1u);
    mgr.ClearMarked();
    CHECK(mgr.Removed().IsEmpty());
}
