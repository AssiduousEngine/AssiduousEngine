// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

#include <doctest/doctest.h>

#include <cstring>

#include "Core/Debug/Assert.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;

using namespace foundation::core;

// --- Containers: Span ------------------------------------------------------

TEST_CASE("containers: Span views contiguous memory")
{
    int values[5] = {10, 20, 30, 40, 50};
    Span<int> s = values;

    CHECK(s.Size() == 5u);
    CHECK_FALSE(s.IsEmpty());
    CHECK(s[0] == 10);
    CHECK(s.Front() == 10);
    CHECK(s.Back() == 50);

    Span<int> mid = s.SubSpan(1, 3);
    CHECK(mid.Size() == 3u);
    CHECK(mid[0] == 20);

    int sum = 0;
    for (int v : s)
    {
        sum += v;
    }
    CHECK(sum == 150);
}

// --- Containers: Array -----------------------------------------------------

TEST_CASE("containers: Array push/access/grow")
{
    Array<int> a;
    CHECK(a.IsEmpty());

    for (int i = 0; i < 100; ++i)
    {
        a.PushBack(i);
    }
    CHECK(a.Size() == 100u);
    CHECK(a.Capacity() >= 100u);
    CHECK(a.Front() == 0);
    CHECK(a.Back() == 99);
    CHECK(a[50] == 50);

    int sum = 0;
    for (int v : a)
    {
        sum += v;
    }
    CHECK(sum == 4950);
}

TEST_CASE("containers: Array emplace, pop, remove")
{
    Array<int> a;
    a.EmplaceBack(1);
    a.EmplaceBack(2);
    a.EmplaceBack(3);
    a.EmplaceBack(4);

    a.RemoveAt(1); // -> {1, 3, 4}
    CHECK(a.Size() == 3u);
    CHECK(a[0] == 1);
    CHECK(a[1] == 3);
    CHECK(a[2] == 4);

    a.RemoveAtSwap(0); // -> {4, 3}
    CHECK(a.Size() == 2u);
    CHECK(a[0] == 4);
    CHECK(a[1] == 3);

    a.PopBack(); // -> {4}
    CHECK(a.Size() == 1u);
    CHECK(a.Back() == 4);
}

TEST_CASE("containers: Array insert")
{
    Array<int> a;
    a.PushBack(1);
    a.PushBack(4);

    a.Insert(1, 2); // middle -> {1, 2, 4}
    CHECK(a.Size() == 3u);
    CHECK(a[0] == 1);
    CHECK(a[1] == 2);
    CHECK(a[2] == 4);

    a.Insert(0, 0); // front  -> {0, 1, 2, 4}
    CHECK(a[0] == 0);
    CHECK(a[1] == 1);

    a.Insert(a.Size(), 5); // end (append) -> {0, 1, 2, 4, 5}
    CHECK(a.Size() == 5u);
    CHECK(a.Back() == 5);
    CHECK(a[3] == 4);
}

// Past one insertion run the sort merges: check order and stability at sizes around the run and
// merge-width boundaries, with many equal keys.
TEST_CASE("containers: Array sort orders and keeps equal keys in order at merge sizes")
{
    const usize sizes[] = {31, 32, 33, 64, 65, 100, 1000, 4097};
    for (usize n : sizes)
    {
        Array<u32> values; // key * 10000 + its original position
        u32 seed = 12345u;
        for (usize i = 0; i < n; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            values.PushBack((seed >> 16) % 17u * 10000u + static_cast<u32>(i));
        }
        values.Sort([](u32 a, u32 b) { return a / 10000u < b / 10000u; }); // by key only
        bool sortedAndStable = true;
        for (usize i = 1; i < n; ++i)
        {
            const u32 prevKey = values[i - 1] / 10000u;
            const u32 key = values[i] / 10000u;
            if (prevKey > key || (prevKey == key && values[i - 1] % 10000u > values[i] % 10000u))
                sortedAndStable = false;
        }
        CHECK(values.Size() == n);
        CHECK(sortedAndStable);
    }
}

namespace
{
    // An element whose operator& does not answer its address, as COM's ComPtr returns a reference
    // wrapper: the containers must never take an element's address with &.
    struct Wrapped
    {
        i32 value = 0;
        struct Ref
        {
        };
        Ref operator&() const { return Ref{}; }
    };
}

TEST_CASE("containers: an element that overloads operator& is stored, grown, moved, found and removed")
{
    Array<Wrapped> items;
    for (i32 i = 0; i < 40; ++i) // past the first capacities, so it grows
        items.PushBack(Wrapped{i});
    items.EmplaceBack(Wrapped{40});
    items.Insert(0, Wrapped{-1});
    REQUIRE(items.Size() == 42u);
    CHECK(items[0].value == -1);
    CHECK(items[41].value == 40);
    items.RemoveAt(0);
    items.PopBack();
    items.Sort([](const Wrapped& a, const Wrapped& b) { return a.value > b.value; });
    CHECK(items[0].value == 39);
    Array<Wrapped> copy = items;
    CHECK(copy.Size() == 40u);
    items.Resize(3);
    CHECK(items.Size() == 3u);
    items.Clear();
    CHECK(items.IsEmpty());

    HashMap<i32, Wrapped> map;
    map.InsertOrAssign(7, Wrapped{70});
    const Wrapped* found = map.Find(7);
    REQUIRE(found != nullptr);
    CHECK(found->value == 70);
    CHECK(map.Find(8) == nullptr);

    RingBuffer<Wrapped> ring(4);
    (void)ring.PushBack(Wrapped{1});
    (void)ring.PushBack(Wrapped{2});
    CHECK(ring.Front().value == 1);
    Wrapped out;
    CHECK(ring.PopFront(out));
    CHECK(out.value == 1);
    CHECK(ring.Front().value == 2);
}

TEST_CASE("containers: Array sort through a kept buffer allocates only while the buffer grows")
{
    TrackingAllocator tracking(DefaultAllocator());
    Array<i32> values(tracking);
    Array<i32> merged(tracking);
    const auto fill = [&values](u32 seed)
    {
        values.Clear();
        for (i32 i = 0; i < 500; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            values.PushBack(static_cast<i32>(seed >> 20));
        }
    };
    const auto ordered = [&values]()
    {
        for (usize i = 1; i < values.Size(); ++i)
            if (values[i] < values[i - 1])
                return false;
        return true;
    };
    fill(7u);
    values.Sort([](i32 a, i32 b) { return a < b; }, merged);
    CHECK(ordered());
    const usize capacity = merged.Capacity();
    CHECK(capacity >= values.Size());
    // A second sort of the same size reuses the buffer: nothing is allocated.
    fill(99u);
    const u64 before = tracking.TotalAllocations();
    values.Sort([](i32 a, i32 b) { return a < b; }, merged);
    CHECK(ordered());
    CHECK(tracking.TotalAllocations() == before);
    CHECK(merged.Capacity() == capacity);
}

TEST_CASE("containers: Array sort")
{
    Array<int> a;
    a.PushBack(3);
    a.PushBack(1);
    a.PushBack(4);
    a.PushBack(1);
    a.PushBack(5);
    a.PushBack(9);
    a.PushBack(2);
    a.Sort([](int x, int y) { return x < y; }); // ascending
    CHECK(a[0] == 1);
    CHECK(a[1] == 1);
    CHECK(a[2] == 2);
    CHECK(a[3] == 3);
    CHECK(a[6] == 9);

    a.Sort([](int x, int y) { return x > y; }); // descending
    CHECK(a[0] == 9);
    CHECK(a.Back() == 1);

    // Stability: equal keys keep insertion order (pair by first, stable on second).
    Array<int> pairs; // encode (key*10 + tag)
    pairs.PushBack(11);
    pairs.PushBack(12);
    pairs.PushBack(21);
    pairs.PushBack(13);
    pairs.PushBack(22);
    pairs.Sort([](int x, int y) { return (x / 10) < (y / 10); });
    CHECK(pairs[0] == 11);
    CHECK(pairs[1] == 12);
    CHECK(pairs[2] == 13);
    CHECK(pairs[3] == 21);
    CHECK(pairs[4] == 22);
}

TEST_CASE("containers: Array resize and clear")
{
    Array<int> a;
    a.Resize(4); // default-constructed ints (0)
    CHECK(a.Size() == 4u);
    CHECK(a[0] == 0);
    CHECK(a[3] == 0);

    a[2] = 99;
    a.Resize(2); // truncate
    CHECK(a.Size() == 2u);

    const usize capBefore = a.Capacity();
    a.Clear();
    CHECK(a.IsEmpty());
    CHECK(a.Capacity() == capBefore); // clear keeps capacity

    // A first Resize from empty is exact; a growing Resize reserves geometrically, so a buffer
    // grown step by step (a mip chain built level by level) does not reallocate at every step,
    // and the relocation keeps every trivially copyable element.
    Array<u8> bytes;
    bytes.Resize(1000);
    CHECK(bytes.Capacity() == 1000u);
    for (usize i = 0; i < 1000; ++i)
    {
        bytes[i] = static_cast<u8>(i);
    }
    bytes.Resize(1001);
    CHECK(bytes.Capacity() >= 1500u); // 1.5x, not 1001
    const usize grownCapacity = bytes.Capacity();
    bytes.Resize(1400);
    CHECK(bytes.Capacity() == grownCapacity); // within the reserve: no reallocation
    CHECK(bytes[999] == static_cast<u8>(999)); // relocated intact...
    CHECK(bytes[1000] == 0);                   // ...and the new tail value-initialized
    CHECK(bytes[1399] == 0);
}

TEST_CASE("containers: Array manages non-trivial element lifetimes")
{
    struct Item
    {
        static int& Live()
        {
            static int n = 0;
            return n;
        }
        int value;
        explicit Item(int v) : value(v) { ++Live(); }
        Item(const Item& o) : value(o.value) { ++Live(); }
        Item(Item&& o) noexcept : value(o.value) { ++Live(); }
        Item& operator=(const Item&) = default;
        Item& operator=(Item&&) = default;
        ~Item() { --Live(); }
    };

    Item::Live() = 0;
    {
        Array<Item> a;
        for (int i = 0; i < 20; ++i)
        {
            a.EmplaceBack(i);
        } // forces reallocations
        CHECK(Item::Live() == 20);

        Array<Item> copy = a; // deep copy
        CHECK(Item::Live() == 40);

        Array<Item> moved = Move(a); // steals buffer, no new Items
        CHECK(Item::Live() == 40);
        CHECK(moved.Size() == 20u);
    }
    CHECK(Item::Live() == 0); // everything destroyed
}

TEST_CASE("containers: Array copies trivially copyable and non-trivial elements alike")
{
    // A trivially copyable element is copied as one block; the copy must hold the same values
    // and own its own storage, by construction and by assignment, growing or shrinking.
    struct Pod
    {
        int a;
        float b;
    };
    Array<Pod> pods;
    for (int i = 0; i < 100; ++i)
    {
        pods.PushBack(Pod{i, static_cast<float>(i) * 0.5f});
    }
    Array<Pod> copied = pods;
    REQUIRE(copied.Size() == 100u);
    CHECK(copied.Data() != pods.Data());
    for (usize i = 0; i < copied.Size(); ++i)
    {
        CHECK(copied[i].a == static_cast<int>(i));
        CHECK(copied[i].b == static_cast<float>(i) * 0.5f);
    }
    copied[0].a = -1;
    CHECK(pods[0].a == 0); // its own storage

    Array<u8> small;
    small.PushBack(7);
    Array<u8> bytes(300);
    for (usize i = 0; i < bytes.Size(); ++i)
    {
        bytes[i] = static_cast<u8>(i);
    }
    small = bytes; // grows
    REQUIRE(small.Size() == 300u);
    CHECK(small[0] == 0);
    CHECK(small[299] == static_cast<u8>(299));
    Array<u8> one;
    one.PushBack(9);
    small = one; // shrinks
    REQUIRE(small.Size() == 1u);
    CHECK(small[0] == 9);
    const Array<u8>& self = small;
    small = self; // self-assignment keeps the contents
    REQUIRE(small.Size() == 1u);
    CHECK(small[0] == 9);
    Array<u8> empty;
    small = empty;
    CHECK(small.IsEmpty());
    Array<u8> fromEmpty = empty;
    CHECK(fromEmpty.IsEmpty());

    // A non-trivial element is still copied element by element.
    Array<String> names;
    names.PushBack(String(u8"first"));
    names.PushBack(String(u8"a name long enough to live on the heap, not inline"));
    Array<String> namesCopy;
    namesCopy = names;
    REQUIRE(namesCopy.Size() == 2u);
    CHECK(namesCopy[0].AsView() == u8"first");
    CHECK(namesCopy[1].AsView() == names[1].AsView());
    CHECK(namesCopy[1].Data() != names[1].Data());
}

TEST_CASE("containers: Array honours a custom allocator")
{
    alignas(64) byte buffer[4096];
    LinearAllocator arena(buffer, sizeof(buffer));

    Array<int> a(arena);
    for (int i = 0; i < 10; ++i)
    {
        a.PushBack(i);
    }
    CHECK(a.Size() == 10u);
    CHECK(arena.Used() > 0u);
}

// --- Hash ------------------------------------------------------------------

TEST_CASE("hash: integers and strings hash deterministically")
{
    Hash<int> hi;
    CHECK(hi(42) == hi(42));
    CHECK(hi(42) != hi(43));

    Hash<StringView> hs;
    CHECK(hs(u8"hello") == hs(u8"hello"));
    CHECK(hs(u8"hello") != hs(u8"world"));

    CHECK(HashBytes("abc", 3) == HashBytes("abc", 3));
}

// The published FNV-1a 64 test vectors: the basis is the standard one, and HashBytes, HashText and
// the type ids built on them are the same function.
TEST_CASE("hash: HashBytes and HashText are the published FNV-1a 64")
{
    CHECK(kFnv1a64OffsetBasis == 14695981039346656037ull);
    CHECK(HashBytes("", 0) == 0xcbf29ce484222325ull);
    CHECK(HashBytes("a", 1) == 0xaf63dc4c8601ec8cull);
    CHECK(HashBytes("foobar", 6) == 0x85944171f73967e8ull);
    CHECK(HashText(u8"foobar") == 0x85944171f73967e8ull);
    // A type id chains namespace, "::" and name through the same function.
    u64 chained = HashBytes("rtti::test", 10);
    chained = HashBytes("::", 2, chained);
    chained = HashBytes("Probe", 5, chained);
    CHECK(ComputeTypeId("rtti::test", "Probe") == chained);
    CHECK(ComputeTypeId("rtti::test", "Probe") == HashBytes("rtti::test::Probe", 17));
}

// --- Containers: HashMap ---------------------------------------------------

TEST_CASE("hashmap: insert, find, contains, overwrite")
{
    HashMap<int, int> m;
    CHECK(m.IsEmpty());

    m.InsertOrAssign(1, 100);
    m.InsertOrAssign(2, 200);
    CHECK(m.Size() == 2u);
    CHECK(m.Contains(1));
    CHECK_FALSE(m.Contains(99));

    REQUIRE(m.Find(2) != nullptr);
    CHECK(*m.Find(2) == 200);
    CHECK(m.Find(99) == nullptr);

    m.InsertOrAssign(1, 111); // overwrite
    CHECK(m.Size() == 2u);
    CHECK(*m.Find(1) == 111);
}

TEST_CASE("hashmap: remove and tombstone reuse")
{
    HashMap<int, int> m;
    for (int i = 0; i < 50; ++i)
    {
        m.InsertOrAssign(i, i * 10);
    }
    CHECK(m.Size() == 50u);

    CHECK(m.Remove(25));
    CHECK_FALSE(m.Remove(25)); // already gone
    CHECK(m.Size() == 49u);
    CHECK_FALSE(m.Contains(25));

    m.InsertOrAssign(25, 999); // reuse
    CHECK(m.Contains(25));
    CHECK(*m.Find(25) == 999);

    // All other keys still findable after rehashes.
    for (int i = 0; i < 50; ++i)
    {
        REQUIRE(m.Find(i) != nullptr);
        CHECK(*m.Find(i) == (i == 25 ? 999 : i * 10));
    }
}

TEST_CASE("hashmap: grows and iterates")
{
    HashMap<int, int> m;
    int expectedSum = 0;
    for (int i = 0; i < 500; ++i)
    {
        m.InsertOrAssign(i, i);
        expectedSum += i;
    }
    CHECK(m.Size() == 500u);

    int sum = 0;
    int count = 0;
    for (auto& entry : m)
    {
        sum += entry.value;
        ++count;
    }
    CHECK(count == 500);
    CHECK(sum == expectedSum);
}

TEST_CASE("hashmap: string keys")
{
    HashMap<String, int> ages;
    ages.InsertOrAssign(String(u8"alice"), 30);
    ages.InsertOrAssign(String(u8"bob"), 25);

    REQUIRE(ages.Find(String(u8"alice")) != nullptr);
    CHECK(*ages.Find(String(u8"alice")) == 30);
    CHECK(*ages.Find(String(u8"bob")) == 25);
    CHECK(ages.Find(String(u8"carol")) == nullptr);
}

TEST_CASE("hashmap: manages non-trivial value lifetimes")
{
    struct Val
    {
        static int& Live()
        {
            static int n = 0;
            return n;
        }
        int v;
        explicit Val(int x = 0) : v(x) { ++Live(); }
        Val(const Val& o) : v(o.v) { ++Live(); }
        Val(Val&& o) noexcept : v(o.v) { ++Live(); }
        Val& operator=(const Val&) = default;
        Val& operator=(Val&&) = default;
        ~Val() { --Live(); }
    };

    Val::Live() = 0;
    {
        HashMap<int, Val> m;
        for (int i = 0; i < 30; ++i)
        {
            m.InsertOrAssign(i, Val{i});
        } // forces rehashes
        CHECK(m.Size() == 30u);
        m.Remove(5);
        CHECK(m.Size() == 29u);
    }
    CHECK(Val::Live() == 0); // all destroyed across rehash/remove/clear
}

// --- Containers: HashSet ---------------------------------------------------

TEST_CASE("hashset: insert, contains, remove, dedupe")
{
    HashSet<int> set;
    CHECK(set.IsEmpty());

    CHECK(set.Insert(5));       // newly inserted
    CHECK_FALSE(set.Insert(5)); // already present
    CHECK(set.Insert(7));
    CHECK(set.Size() == 2u);

    CHECK(set.Contains(5));
    CHECK_FALSE(set.Contains(99));

    CHECK(set.Remove(5));
    CHECK_FALSE(set.Remove(5));
    CHECK_FALSE(set.Contains(5));
    CHECK(set.Size() == 1u);
}

TEST_CASE("hashset: grows and iterates keys")
{
    HashSet<int> set;
    int expectedSum = 0;
    for (int i = 0; i < 200; ++i)
    {
        set.Insert(i);
        expectedSum += i;
    }
    CHECK(set.Size() == 200u);

    int sum = 0;
    int count = 0;
    for (int key : set)
    {
        sum += key;
        ++count;
    }
    CHECK(count == 200);
    CHECK(sum == expectedSum);
}

TEST_CASE("hashset: string keys")
{
    HashSet<String> set;
    CHECK(set.Insert(String(u8"alpha")));
    CHECK(set.Insert(String(u8"beta")));
    CHECK_FALSE(set.Insert(String(u8"alpha")));

    CHECK(set.Contains(String(u8"beta")));
    CHECK_FALSE(set.Contains(String(u8"gamma")));
    CHECK(set.Size() == 2u);
}

// --- Containers: RingBuffer ------------------------------------------------

TEST_CASE("ringbuffer: FIFO push/pop, full and empty")
{
    RingBuffer<int> ring(3);
    CHECK(ring.IsEmpty());
    CHECK(ring.Capacity() == 3u);

    CHECK(ring.PushBack(1));
    CHECK(ring.PushBack(2));
    CHECK(ring.PushBack(3));
    CHECK(ring.IsFull());
    CHECK_FALSE(ring.PushBack(4)); // rejected when full

    CHECK(ring.Front() == 1);
    CHECK(ring.Back() == 3);

    int out = 0;
    CHECK(ring.PopFront(out));
    CHECK(out == 1);
    CHECK(ring.PopFront(out));
    CHECK(out == 2);
    CHECK(ring.Size() == 1u);

    out = -1;
    CHECK(ring.PopFront(out));
    CHECK(out == 3);
    CHECK(ring.IsEmpty());
    CHECK_FALSE(ring.PopFront(out)); // empty
}

TEST_CASE("ringbuffer: wraps around with interleaved push/pop")
{
    RingBuffer<int> ring(3);
    int out = 0;
    // Cycle well past capacity to exercise index wrap-around.
    for (int i = 0; i < 20; ++i)
    {
        CHECK(ring.PushBack(i));
        CHECK(ring.PopFront(out));
        CHECK(out == i);
    }
    CHECK(ring.IsEmpty());
}

TEST_CASE("ringbuffer: manages non-trivial element lifetimes")
{
    struct Item
    {
        static int& Live()
        {
            static int n = 0;
            return n;
        }
        int v;
        explicit Item(int x = 0) : v(x) { ++Live(); }
        Item(const Item& o) : v(o.v) { ++Live(); }
        Item(Item&& o) noexcept : v(o.v) { ++Live(); }
        Item& operator=(const Item&) = default;
        Item& operator=(Item&&) = default;
        ~Item() { --Live(); }
    };

    Item::Live() = 0;
    {
        RingBuffer<Item> ring(4);
        ring.PushBack(Item{1});
        ring.PushBack(Item{2});
        ring.PushBack(Item{3});
        CHECK(Item::Live() == 3);

        Item out{0};
        ring.PopFront(out);
        CHECK(out.v == 1);
    }
    CHECK(Item::Live() == 0); // all destroyed
}

// --- Containers: IntrusiveList ---------------------------------------------

namespace
{
    struct ListItem : IntrusiveListNode
    {
        int value;
        explicit ListItem(int v) : value(v) {}
    };
}

TEST_CASE("intrusivelist: push/iterate/remove without owning")
{
    ListItem a{1};
    ListItem b{2};
    ListItem c{3};

    IntrusiveList<ListItem> list;
    CHECK(list.IsEmpty());

    list.PushBack(a);
    list.PushBack(b);
    list.PushBack(c);
    CHECK(list.Size() == 3u);
    CHECK(list.Front()->value == 1);
    CHECK(list.Back()->value == 3);

    int sum = 0;
    for (ListItem& item : list)
    {
        sum += item.value;
    }
    CHECK(sum == 6);

    // Remove the middle element (O(1), given the node).
    list.Remove(b);
    CHECK(list.Size() == 2u);
    int order[2] = {0, 0};
    int i = 0;
    for (ListItem& item : list)
    {
        order[i++] = item.value;
    }
    CHECK(order[0] == 1);
    CHECK(order[1] == 3);

    // PushFront orders before existing.
    ListItem head{0};
    list.PushFront(head);
    CHECK(list.Front()->value == 0);

    list.Clear();
    CHECK(list.IsEmpty());
}

namespace
{
    // Long enough to live on the heap, so a read of a freed one shows.
    String Long(StringView tag)
    {
        String s(tag);
        s.Append(u8" and enough text after it to leave the inline storage behind");
        return s;
    }
}

TEST_CASE("array: an element of its own pushed, emplaced, inserted or resized from survives the growth")
{
    Array<String> a;
    a.PushBack(Long(u8"first"));
    while (a.Size() < 70) // grows several times, each time pushing an element of its own
    {
        a.PushBack(a[0]);
    }
    for (const String& s : a)
    {
        CHECK(s == Long(u8"first"));
    }
    Array<String> e;
    e.PushBack(Long(u8"e"));
    while (e.Size() < 40)
    {
        (void)e.EmplaceBack(e.Back());
    }
    CHECK(e.Back() == Long(u8"e"));

    // Insert from its own element, with and without growth: the shift does not move it first.
    Array<String> ins;
    ins.PushBack(Long(u8"a"));
    ins.PushBack(Long(u8"b"));
    ins.PushBack(Long(u8"c"));
    ins.Insert(0, ins[2]); // c a b c
    REQUIRE(ins.Size() == 4u);
    CHECK(ins[0] == Long(u8"c"));
    CHECK(ins[1] == Long(u8"a"));
    CHECK(ins[3] == Long(u8"c"));
    while (ins.Size() < ins.Capacity())
    {
        ins.PushBack(Long(u8"pad"));
    }
    ins.Insert(1, ins[1]); // full: grows, and inserts what was at 1
    CHECK(ins[1] == Long(u8"a"));
    CHECK(ins[2] == Long(u8"a"));

    Array<String> r;
    r.PushBack(Long(u8"fill"));
    r.Resize(50, r[0]);
    CHECK(r[49] == Long(u8"fill"));
}

TEST_CASE("string: its own text appended or inserted survives the growth and the shift")
{
    String small(u8"abcd"); // inline: growing writes the heap pointer over the inline text
    small.Append(small.AsView());
    CHECK(small == StringView(u8"abcdabcd"));
    String s = Long(u8"x");
    const String twice = [&]()
    {
        String t = Long(u8"x");
        t.Append(Long(u8"x").AsView());
        return t;
    }();
    s.Append(s.AsView());
    CHECK(s == twice);
    String in(u8"abc");
    in.Insert(1, in.AsView()); // a + abc + bc
    CHECK(in == StringView(u8"aabcbc"));
}

TEST_CASE("hashmap: a value of its own inserted under a new key survives the rehash")
{
    HashMap<u32, String> m;
    m.InsertOrAssign(0u, Long(u8"zero"));
    for (u32 k = 1; k < 200; ++k) // rehashes many times, each insert copying an entry of its own
    {
        m.InsertOrAssign(k, *m.Find(0u));
    }
    REQUIRE(m.Size() == 200u);
    CHECK(*m.Find(199u) == Long(u8"zero"));
    CHECK(*m.Find(0u) == Long(u8"zero"));
    m.InsertOrAssign(5u, *m.Find(5u)); // assigning an entry its own value
    CHECK(*m.Find(5u) == Long(u8"zero"));
}

namespace
{
    struct ListNode
    {
        i32 value = 0;
        UniquePtr<ListNode> next;
    };

    struct SharedNode : RefCounted
    {
        i32 value = 0;
        RefPtr<SharedNode> next;
    };
}

TEST_CASE("pointers: head = head->next takes the next node before freeing the head")
{
    UniquePtr<ListNode> head = MakeUnique<ListNode>(DefaultAllocator());
    head->value = 1;
    head->next = MakeUnique<ListNode>(DefaultAllocator());
    head->next->value = 2;
    head->next->next = MakeUnique<ListNode>(DefaultAllocator());
    head->next->next->value = 3;
    head = Move(head->next); // the old head, and the member moved from, go after
    REQUIRE(head);
    CHECK(head->value == 2);
    REQUIRE(head->next);
    CHECK(head->next->value == 3);

    RefPtr<SharedNode> shared = MakeRef<SharedNode>(DefaultAllocator());
    shared->value = 1;
    shared->next = MakeRef<SharedNode>(DefaultAllocator());
    shared->next->value = 2;
    shared->next->next = MakeRef<SharedNode>(DefaultAllocator());
    shared->next->next->value = 3;
    shared = shared->next; // copy: the old head is released after the next is held
    REQUIRE(shared);
    CHECK(shared->value == 2);
    shared = Move(shared->next); // move
    REQUIRE(shared);
    CHECK(shared->value == 3);
}

namespace
{
    struct PlainBase
    {
        int value = 0;
    };
    struct PlainDerived : PlainBase
    {
        Array<int> owned;
    };
    struct VirtualBase
    {
        virtual ~VirtualBase() = default;
    };
    struct VirtualDerived : VirtualBase
    {
    };
}

TEST_CASE("unique ptr: a derived pointer converts only to a base with a virtual destructor")
{
    // The converting move asked only that U derive from T, so a base without a virtual destructor
    // took a derived object and destroyed it as the base: the derived members leaked.
    static_assert(__is_constructible(UniquePtr<VirtualBase>, UniquePtr<VirtualDerived>&&));
    static_assert(!__is_constructible(UniquePtr<PlainBase>, UniquePtr<PlainDerived>&&));
    UniquePtr<VirtualBase> held = MakeUnique<VirtualDerived>(DefaultAllocator());
    CHECK(held.Get() != nullptr);
}

namespace
{
    // Counts its constructions and destructions, to see which slots an InlineArray made.
    struct Counted
    {
        static inline int made = 0;
        static inline int destroyed = 0;
        int value = 0;

        explicit Counted(int v) : value(v) { ++made; }
        Counted(const Counted& other) : value(other.value) { ++made; }
        Counted(Counted&& other) noexcept : value(other.value)
        {
            other.value = -1;
            ++made;
        }
        Counted& operator=(const Counted&) = default;
        ~Counted() { ++destroyed; }
    };
}

TEST_CASE("containers: InlineArray constructs only what is added and destroys it with itself")
{
    Counted::made = 0;
    Counted::destroyed = 0;
    {
        InlineArray<Counted, 16> list;
        CHECK(list.IsEmpty());
        CHECK(Counted::made == 0); // no slot is made until it is added
        Counted kept(7);
        list.Add(kept);
        list.Add(Counted(9));
        CHECK(kept.value == 7);
        REQUIRE(list.Size() == 2u);
        CHECK(list[0].value == 7);
        CHECK(list[1].value == 9);
        int sum = 0;
        for (const Counted& item : list)
            sum += item.value;
        CHECK(sum == 16);
        CHECK(list.AsSpan().Size() == 2u);
        CHECK(list.AsSpan()[1].value == 9);
        CHECK(Counted::made == 4); // kept, the temporary, and the two in the list
    }
    CHECK(Counted::destroyed == Counted::made); // the list's two went with it

    InlineArray<Counted, 2> full;
    full.Add(Counted(1));
    full.Add(Counted(2));
    CHECK(full.IsFull());
    full.Clear();
    CHECK(full.IsEmpty());
    full.Add(Counted(3));
    CHECK(full[0].value == 3);
}
