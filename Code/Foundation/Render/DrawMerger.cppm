// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Render - :draw_merger partition
//
// A pass's instanced runs, joined where they record the same commands. Meshes batch by material,
// but many draws do not differ by it: the depth prepass, the shadows and the pick bind no material
// for a plain opaque mesh, so objects each with a material of their own resolve to draws that
// differ only in which instances they read, and are one draw here. What a run resolved to is
// compared rather than its materials, so anything a material does change (its faces, a cut-out, a
// depth program of its own) keeps its runs apart. The forward's runs join the same way where the
// material's constants come from the material table: only its textures are bound.

module;
#include "Core/Prelude.h"

export module foundation.render:draw_merger;

import foundation.core;
import foundation.rhi;
import :pipeline;

using namespace foundation::core;
namespace rhi = foundation::rhi;

export namespace foundation::render
{
    // A run's per-instance record in the pass's layout: sixteen bytes in every pass (the draw
    // offsets, the forward's with the material's row, or the pick's with the entity).
    struct MergedInstance
    {
        u32 words[4] = {};
    };

    // Used from one thread, a pass at a time, and kept for its capacity: Clear, then for each run
    // Open, resolve its draws into the list Open answers (no instances yet), Join, and Add its
    // instances to the group; then Place each group's instances and Emit.
    class InstancedDrawMerger
    {
    public:
        explicit InstancedDrawMerger(IAllocator& allocator) noexcept
            : m_draws(allocator), m_groups(allocator), m_groupByHash(allocator), m_entries(allocator)
        {
        }

        void Clear() noexcept
        {
            m_draws.Clear();
            m_groups.Clear();
            m_groupByHash.Clear();
            m_entries.Clear();
            m_openFirst = 0;
        }

        // Starts a run: its draws (one per submesh range) are resolved into the returned list.
        [[nodiscard]] Array<ResolvedDraw>& Open() noexcept
        {
            m_openFirst = m_draws.Size();
            return m_draws;
        }

        // The group the opened run belongs to, a new one when none records the same; -1 when the
        // run resolved to nothing.
        [[nodiscard]] i32 Join()
        {
            const usize length = m_draws.Size() - m_openFirst;
            if (length == 0)
            {
                return -1;
            }
            const u64 hash = Hash(m_openFirst, length);
            const i32* head = m_groupByHash.Find(hash);
            for (i32 g = head != nullptr ? *head : -1; g >= 0; g = m_groups[static_cast<usize>(g)].nextOfHash)
            {
                const Group& group = m_groups[static_cast<usize>(g)];
                if (Same(m_openFirst, group.firstDraw, length, group.drawCount))
                {
                    m_draws.Resize(m_openFirst); // the run is the group's already
                    return g;
                }
            }
            Group added;
            added.firstDraw = m_openFirst;
            added.drawCount = length;
            added.nextOfHash = head != nullptr ? *head : -1;
            m_groups.PushBack(added);
            const i32 id = static_cast<i32>(m_groups.Size() - 1);
            m_groupByHash.InsertOrAssign(hash, id);
            return id;
        }

        // As Join, but only the group before it can take the run, so draws whose order is seen keep
        // it: instances of one draw are drawn in theirs.
        [[nodiscard]] i32 JoinLast()
        {
            const usize length = m_draws.Size() - m_openFirst;
            if (length == 0)
            {
                return -1;
            }
            if (!m_groups.IsEmpty())
            {
                const Group& last = m_groups[m_groups.Size() - 1];
                if (Same(m_openFirst, last.firstDraw, length, last.drawCount))
                {
                    m_draws.Resize(m_openFirst);
                    return static_cast<i32>(m_groups.Size() - 1);
                }
            }
            Group added;
            added.firstDraw = m_openFirst;
            added.drawCount = length;
            m_groups.PushBack(added);
            return static_cast<i32>(m_groups.Size() - 1);
        }

        // Adds an instance to a group, after those already in it. `Record` is the pass's own
        // sixteen-byte record.
        template <typename Record>
        void Add(i32 group, const Record& record)
        {
            static_assert(sizeof(Record) == sizeof(MergedInstance), "a pass's instance record is 16 bytes");
            Entry entry;
            entry.group = group;
            MemCopy(&entry.instance, &record, sizeof(Record));
            m_entries.PushBack(entry);
            ++m_groups[static_cast<usize>(group)].count;
        }

        [[nodiscard]] u32 GroupCount() const noexcept { return static_cast<u32>(m_groups.Size()); }

        [[nodiscard]] u32 CountOf(i32 group) const noexcept { return m_groups[static_cast<usize>(group)].count; }

        // Where the group's instances go: room for CountOf records, and their offset in the buffer
        // the draws bind. A group given none is not drawn.
        void Place(i32 group, void* at, u32 byteOffset) noexcept
        {
            Group& placed = m_groups[static_cast<usize>(group)];
            placed.at = static_cast<MergedInstance*>(at);
            placed.byteOffset = byteOffset;
        }

        // Writes every placed group's instances and appends its draws, each reading the group's
        // instances. Answers how many draws it appended.
        u32 Emit(Array<ResolvedDraw>& out)
        {
            for (const Entry& entry : m_entries)
            {
                Group& group = m_groups[static_cast<usize>(entry.group)];
                if (group.at != nullptr)
                {
                    group.at[group.written++] = entry.instance;
                }
            }
            u32 emitted = 0;
            for (const Group& group : m_groups)
            {
                if (group.at == nullptr)
                {
                    continue;
                }
                for (usize d = 0; d < group.drawCount; ++d)
                {
                    ResolvedDraw draw = m_draws[group.firstDraw + d];
                    draw.drawOffset = group.byteOffset;
                    draw.instanceCount = group.count;
                    out.PushBack(draw);
                    ++emitted;
                }
            }
            return emitted;
        }

    private:
        struct Group
        {
            usize firstDraw = 0;
            usize drawCount = 0;
            i32 nextOfHash = -1; // the next group whose draws hash alike, or -1
            u32 count = 0;
            u32 written = 0;
            u32 byteOffset = 0;
            MergedInstance* at = nullptr;
        };

        struct Entry
        {
            i32 group = -1;
            MergedInstance instance;
        };

        [[nodiscard]] u64 Hash(usize first, usize length) const noexcept
        {
            u64 hash = 1469598103934665603ull;
            const auto mix = [&hash](u64 value) { hash = (hash ^ value) * 1099511628211ull; };
            for (usize i = first; i < first + length; ++i)
            {
                const ResolvedDraw& d = m_draws[i];
                mix(d.pso.Key());
                mix(d.materialSet.Key());
                mix(d.vertexBuffer0.Key());
                mix(d.vertexOffset0);
                mix(d.indexBuffer.Key());
                mix(d.indexOffset);
                mix(d.indexCount);
            }
            return hash;
        }

        [[nodiscard]] bool Same(usize a, usize b, usize lengthA, usize lengthB) const noexcept
        {
            if (lengthA != lengthB)
            {
                return false;
            }
            for (usize i = 0; i < lengthA; ++i)
            {
                if (!SameButInstances(m_draws[a + i], m_draws[b + i]))
                {
                    return false;
                }
            }
            return true;
        }

        // Every field of a draw but the instances it reads (drawOffset and instanceCount).
        [[nodiscard]] static bool SameButInstances(const ResolvedDraw& a, const ResolvedDraw& b) noexcept
        {
            return a.pso == b.pso && a.viewSet == b.viewSet && a.viewOffset == b.viewOffset &&
                   a.viewDynamic == b.viewDynamic && a.drawSet == b.drawSet && a.drawDynamic == b.drawDynamic &&
                   a.materialSet == b.materialSet && a.clusterSet == b.clusterSet &&
                   a.alphaThreshold == b.alphaThreshold && a.vertexBuffer0 == b.vertexBuffer0 &&
                   a.vertexOffset0 == b.vertexOffset0 && a.vertexBuffer1 == b.vertexBuffer1 &&
                   a.vertexOffset1 == b.vertexOffset1 && a.indexBuffer == b.indexBuffer &&
                   a.indexOffset == b.indexOffset && a.indexFormat == b.indexFormat && a.indexCount == b.indexCount;
        }

        Array<ResolvedDraw> m_draws;
        Array<Group> m_groups;
        HashMap<u64, i32> m_groupByHash;
        Array<Entry> m_entries;
        usize m_openFirst = 0;
    };
}
