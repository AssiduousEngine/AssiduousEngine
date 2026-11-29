// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.render:mesh_scene's out-of-line definitions (see MeshScene.cppm).
module;
#include "Core/Prelude.h"
#include "Core/Debug/Assert.h"

module foundation.render;

import foundation.core;
import foundation.geometry;  // StaticMesh: a batch holds a reference on its mesh
import foundation.materials; // Material: and on each material

using namespace foundation::core;

namespace foundation::render
{
    namespace
    {
        // The world sphere's radius, as extraction measures it (WorldBoundsRadius): the local box's
        // half diagonal by the world's largest axis scale.
        [[nodiscard]] f32 SphereRadius(const AABB& local, const Float4x4& world)
        {
            const f32 sx = Length(Float3{world.m[0][0], world.m[0][1], world.m[0][2]});
            const f32 sy = Length(Float3{world.m[1][0], world.m[1][1], world.m[1][2]});
            const f32 sz = Length(Float3{world.m[2][0], world.m[2][1], world.m[2][2]});
            return Length(local.Extents()) * Max(sx, Max(sy, sz));
        }

        // Whether `a` and `b` draw in one batch: the same mesh, the same material in every slot, the
        // same category and the same skinned and faded flags, compared exactly.
        [[nodiscard]] bool SameKey(const geometry::StaticMesh* meshA, Span<const RefPtr<materials::Material>> materialsA,
                                   RenderCategory categoryA, bool skinnedA, bool fadedA, const MeshObjectDescription& b)
        {
            if (meshA != b.mesh || categoryA != b.category || skinnedA != b.skinned || fadedA != (b.fade > 0.0f) ||
                materialsA.Size() != b.materials.Size())
            {
                return false;
            }
            for (usize i = 0; i < materialsA.Size(); ++i)
            {
                if (materialsA[i].Get() != b.materials[i])
                {
                    return false;
                }
            }
            return true;
        }
    }

    MeshScene::MeshScene(IAllocator& allocator)
        : m_allocator(&allocator), m_objects(allocator), m_freeObjects(allocator), m_spheres(allocator),
          m_batches(allocator), m_freeBatches(allocator), m_batchesByKey(allocator), m_freeRanges(allocator), m_records(allocator),
          m_slotChanged(allocator), m_changed(allocator), m_movedThisFrame(allocator), m_movedLastFrame(allocator),
          m_overrides(allocator), m_poses(allocator), m_posed(allocator),
          m_casterChanges(allocator), m_boxes(allocator), m_casters(allocator),
          m_placed(allocator)
    {
    }

    // ---- changes ----

    MeshObjectHandle MeshScene::Add(const MeshObjectDescription& description, const Float4x4& world,
                                    const AABB& localBounds)
    {
        if (description.mesh == nullptr || description.materials.IsEmpty())
        {
            return MeshObjectHandle{};
        }
        u32 index;
        if (!m_freeObjects.IsEmpty())
        {
            index = m_freeObjects.Back();
            m_freeObjects.PopBack();
        }
        else
        {
            index = static_cast<u32>(m_objects.Size());
            m_objects.PushBack(Object{});
            m_spheres.PushBack(Float4{0.0f, 0.0f, 0.0f, -1.0f});
            m_poses.PushBack(MeshPose{});
            m_boxes.PushBack(AABB::Empty());
            m_casters.PushBack(0);
        }
        Object& object = m_objects[index];
        object.alive = true;
        object.visible = true;
        object.world = world;
        object.localBounds = localBounds;
        KeepDescription(index, description);
        object.tint = description.color;
        ++m_liveObjects;
        Join(index, FindOrMakeBatch(description, index));
        UpdateSphere(index);
        return MeshObjectHandle{index, object.generation};
    }

    void MeshScene::SetTransform(MeshObjectHandle handle, const Float4x4& world, const AABB& localBounds)
    {
        if (!Live(handle))
        {
            return;
        }
        Object& object = m_objects[handle.index];
        const Float4x4 previous = object.world;
        object.world = world;
        object.localBounds = localBounds;
        UpdateSphere(handle.index);
        WriteRecord(handle.index, previous);
        m_movedThisFrame.PushBack(handle.index); // its previous world catches up next frame
    }

    void MeshScene::SetTransforms(Span<const MeshPlacement> placements)
    {
        const u32 count = static_cast<u32>(placements.Size());
        m_placed.Resize(count);
        // Each object's own data, apart from every other's: its world, bounds and record.
        const auto place = [&](u32 k)
        {
            const MeshPlacement& p = placements[k];
            Placed& placed = m_placed[k];
            placed.live = Live(p.object);
            if (!placed.live)
            {
                return;
            }
            Object& object = m_objects[p.object.index];
            const Float4x4 previous = object.world;
            object.world = p.world;
            object.localBounds = p.localBounds;
            placed.index = p.object.index;
            placed.before = m_spheres[p.object.index];
            placed.caster = ComputeBounds(p.object.index);
            placed.slot = m_batches[object.batch].firstSlot + object.member;
            m_records[placed.slot] = GpuInstance{object.world, previous, object.tint};
            placed.wasMarked = m_slotChanged[placed.slot];
            m_slotChanged[placed.slot] = true;
        };
        if (HasGlobalJobSystem() && count >= kParallelPlacements)
        {
            GlobalJobs().ParallelFor(count, place);
        }
        else
        {
            for (u32 k = 0; k < count; ++k)
            {
                place(k);
            }
        }
        // The shared lists, in order: changed slots, caster changes, the moved.
        for (const Placed& placed : m_placed)
        {
            if (!placed.live)
            {
                continue;
            }
            if (!placed.wasMarked)
            {
                m_changed.PushBack(placed.slot);
            }
            NoteCasterChange(placed.caster, placed.before, m_spheres[placed.index]);
            m_movedThisFrame.PushBack(placed.index);
        }
    }

    void MeshScene::Set(MeshObjectHandle handle, const MeshObjectDescription& description)
    {
        if (!Live(handle) || description.mesh == nullptr || description.materials.IsEmpty())
        {
            return;
        }
        Object& object = m_objects[handle.index];
        const BatchState& current = m_batches[object.batch];
        // An object with overrides stays in its own batch while it keeps them; one without stays
        // in its shared one.
        const bool alone = !description.overrides.IsEmpty();
        const bool sameBatch = (alone ? current.alone == handle.index : current.alone == MeshObjectHandle::kNone) &&
                               SameKey(current.mesh.Get(), Span<const RefPtr<materials::Material>>{current.materials.Data(), current.materials.Size()},
                                       current.category, current.skinned, current.faded, description);
        const bool sameRecord = object.tint == description.color;
        const bool wasCaster = CastsFromBatches(handle.index);
        KeepDescription(handle.index, description);
        object.tint = description.color;
        if (!sameBatch)
        {
            Leave(handle.index);
            Join(handle.index, FindOrMakeBatch(description, handle.index)); // writes its record in its new slot
        }
        else if (!sameRecord)
        {
            WriteRecord(handle.index, m_records[current.firstSlot + object.member].prevWorld);
        }
        // A caster no longer (a material gone to glass, shadows turned off), or newly one: its
        // shadow leaves or comes.
        const bool isCaster = CastsFromBatches(handle.index);
        m_casters[handle.index] = isCaster ? 1u : 0u;
        if (wasCaster != isCaster)
        {
            const Float4 none{0.0f, 0.0f, 0.0f, -1.0f};
            NoteCasterChange(true, wasCaster ? m_spheres[handle.index] : none, isCaster ? m_spheres[handle.index] : none);
        }
    }

    void MeshScene::SetPose(MeshObjectHandle handle, const MeshPose& pose)
    {
        if (handle.index >= m_poses.Size() || m_objects[handle.index].generation != handle.generation)
        {
            return;
        }
        MeshPose& kept = m_poses[handle.index];
        const bool was = kept.current != nullptr;
        const bool is = pose.current != nullptr && pose.boneCount > 0;
        kept = is ? pose : MeshPose{};
        if (is && !was)
        {
            m_posed.PushBack(handle.index);
        }
        else if (!is && was)
        {
            for (usize i = 0; i < m_posed.Size(); ++i)
            {
                if (m_posed[i] == handle.index)
                {
                    m_posed[i] = m_posed.Back();
                    m_posed.PopBack();
                    break;
                }
            }
        }
    }

    void MeshScene::KeepDescription(u32 objectIndex, const MeshObjectDescription& description)
    {
        Object& object = m_objects[objectIndex];
        object.description = description;
        object.description.materials = {}; // a borrowed span: the batch keeps the materials
        if (description.overrides.IsEmpty())
        {
            (void)m_overrides.Remove(objectIndex);
            object.description.overrides = {};
            return;
        }
        // A copy of its own: the caller's span is borrowed (a component's array may move).
        Array<MaterialPropertyOverride> copy(*m_allocator);
        for (const MaterialPropertyOverride& o : description.overrides)
        {
            copy.PushBack(o);
        }
        Array<MaterialPropertyOverride>& kept = m_overrides.InsertOrAssign(objectIndex, Move(copy));
        object.description.overrides = Span<const MaterialPropertyOverride>{kept.Data(), kept.Size()};
    }

    void MeshScene::SetVisible(MeshObjectHandle handle, bool visible)
    {
        if (!Live(handle) || m_objects[handle.index].visible == visible)
        {
            return;
        }
        m_objects[handle.index].visible = visible;
        UpdateSphere(handle.index);
    }

    void MeshScene::Remove(MeshObjectHandle handle)
    {
        if (!Live(handle))
        {
            return;
        }
        const bool caster = CastsFromBatches(handle.index);
        const Float4 before = m_spheres[handle.index];
        Leave(handle.index);
        SetPose(handle, MeshPose{}); // off the posed list, while the handle still names it
        Object& object = m_objects[handle.index];
        object.alive = false;
        ++object.generation;
        object.description = {};
        (void)m_overrides.Remove(handle.index);
        m_spheres[handle.index] = Float4{0.0f, 0.0f, 0.0f, -1.0f};
        m_boxes[handle.index] = AABB::Empty();
        m_casters[handle.index] = 0;
        NoteCasterChange(caster, before, m_spheres[handle.index]); // its shadow leaves
        m_freeObjects.PushBack(handle.index);
        --m_liveObjects;
    }

    void MeshScene::BeginFrame()
    {
        m_casterChanges.Clear(); // last frame's, read by last frame's shadows
        for (const u32 slot : m_changed)
        {
            if (slot < m_slotChanged.Size())
            {
                m_slotChanged[slot] = false;
            }
        }
        m_changed.Clear();
        m_movedLastFrame = Move(m_movedThisFrame);
        m_movedThisFrame = Array<u32>(*m_allocator);
        // Last frame's moves: the record's previous world catches up to its world, so the motion
        // vector is zero again once the object rests.
        for (const u32 index : m_movedLastFrame)
        {
            if (index < m_objects.Size() && m_objects[index].alive)
            {
                WriteRecord(index, m_objects[index].world);
            }
        }
    }

    // ---- reads ----

    bool MeshScene::IsValid(MeshObjectHandle handle) const noexcept { return Live(handle); }

    Span<const Float4> MeshScene::Spheres() const noexcept
    {
        return Span<const Float4>{m_spheres.Data(), m_spheres.Size()};
    }

    u32 MeshScene::BatchOf(MeshObjectHandle handle) const noexcept
    {
        return Live(handle) ? m_objects[handle.index].batch : kNoBatch;
    }

    u32 MeshScene::SlotOf(MeshObjectHandle handle) const noexcept
    {
        if (!Live(handle))
        {
            return InstanceTable::kNoSlot;
        }
        const Object& object = m_objects[handle.index];
        return m_batches[object.batch].firstSlot + object.member;
    }

    bool MeshScene::IsBatch(u32 batch) const noexcept
    {
        return batch < m_batches.Size() && m_batches[batch].alive;
    }

    MeshBatchView MeshScene::Batch(u32 batch) const noexcept
    {
        if (!IsBatch(batch))
        {
            return MeshBatchView{};
        }
        const BatchState& b = m_batches[batch];
        return MeshBatchView{b.mesh.Get(), Span<const RefPtr<materials::Material>>{b.materials.Data(), b.materials.Size()},
                             b.category, b.skinned, b.faded, b.alone != MeshObjectHandle::kNone, b.firstSlot,
                             static_cast<u32>(b.members.Size()), b.capacity};
    }

    Span<const u32> MeshScene::BatchMembers(u32 batch) const noexcept
    {
        if (!IsBatch(batch))
        {
            return {};
        }
        return Span<const u32>{m_batches[batch].members.Data(), m_batches[batch].members.Size()};
    }

    Span<const GpuInstance> MeshScene::Records() const noexcept
    {
        return Span<const GpuInstance>{m_records.Data(), m_records.Size()};
    }

    Span<const u32> MeshScene::ChangedSlots() const noexcept
    {
        return Span<const u32>{m_changed.Data(), m_changed.Size()};
    }

    u32 MeshScene::SlotSpan() const noexcept { return m_span; }

    u32 MeshScene::FreeSlots() const noexcept
    {
        u32 free = 0;
        for (const Range& range : m_freeRanges)
        {
            free += range.count;
        }
        return free;
    }

    bool MeshScene::Compact()
    {
        const u32 free = FreeSlots();
        if (free == 0 || free * 2 <= m_span - free)
        {
            return false;
        }
        // The live batches in slot order, each moved down to the end of the one before it: a move
        // goes only down, so the records are copied front to back without overwriting one not yet read.
        Array<u32> order(*m_allocator);
        for (u32 b = 0; b < m_batches.Size(); ++b)
        {
            if (m_batches[b].alive)
            {
                order.PushBack(b);
            }
        }
        for (usize i = 1; i < order.Size(); ++i)
        {
            for (usize j = i; j > 0 && m_batches[order[j - 1]].firstSlot > m_batches[order[j]].firstSlot; --j)
            {
                const u32 swapped = order[j];
                order[j] = order[j - 1];
                order[j - 1] = swapped;
            }
        }
        u32 cursor = 0;
        for (const u32 b : order)
        {
            BatchState& batch = m_batches[b];
            if (batch.firstSlot != cursor)
            {
                for (u32 k = 0; k < batch.members.Size(); ++k)
                {
                    m_records[cursor + k] = m_records[batch.firstSlot + k];
                    MarkSlot(cursor + k);
                }
                batch.firstSlot = cursor;
            }
            cursor += batch.capacity;
        }
        m_freeRanges.Clear();
        m_span = cursor;
        m_records.Resize(m_span);
        m_slotChanged.Resize(m_span, false);
        // A slot listed as changed past the new span names nothing now.
        usize kept = 0;
        for (usize i = 0; i < m_changed.Size(); ++i)
        {
            if (m_changed[i] < m_span)
            {
                m_changed[kept++] = m_changed[i];
            }
        }
        m_changed.Resize(kept);
        return true;
    }

    // ---- inside ----

    bool MeshScene::Live(MeshObjectHandle handle) const noexcept
    {
        return handle.index < m_objects.Size() && m_objects[handle.index].alive &&
               m_objects[handle.index].generation == handle.generation;
    }

    u32 MeshScene::FindOrMakeBatch(const MeshObjectDescription& description, u32 objectIndex)
    {
        const u64 hash = KeyHash(description);
        if (description.overrides.IsEmpty())
        {
            if (const Array<u32>* candidates = m_batchesByKey.Find(hash))
            {
                for (const u32 b : *candidates)
                {
                    const BatchState& batch = m_batches[b];
                    if (SameKey(batch.mesh.Get(), Span<const RefPtr<materials::Material>>{batch.materials.Data(), batch.materials.Size()},
                                batch.category, batch.skinned, batch.faded, description))
                    {
                        return b;
                    }
                }
            }
        }
        u32 b;
        if (!m_freeBatches.IsEmpty())
        {
            b = m_freeBatches.Back();
            m_freeBatches.PopBack();
        }
        else
        {
            b = static_cast<u32>(m_batches.Size());
            m_batches.PushBack(BatchState{});
        }
        BatchState& batch = m_batches[b];
        batch.alive = true;
        batch.mesh = RefPtr<geometry::StaticMesh>(description.mesh);
        batch.materials = Array<RefPtr<materials::Material>>(*m_allocator);
        for (materials::Material* material : description.materials)
        {
            batch.materials.PushBack(RefPtr<materials::Material>(material));
        }
        batch.category = description.category;
        batch.skinned = description.skinned;
        batch.faded = description.fade > 0.0f;
        batch.alone = !description.overrides.IsEmpty() ? objectIndex : MeshObjectHandle::kNone;
        batch.firstSlot = 0;
        batch.capacity = 0;
        batch.members = Array<u32>(*m_allocator);
        ++m_liveBatches;
        if (batch.alone == MeshObjectHandle::kNone)
        {
            if (Array<u32>* candidates = m_batchesByKey.Find(hash))
            {
                candidates->PushBack(b);
            }
            else
            {
                Array<u32> one(*m_allocator);
                one.PushBack(b);
                m_batchesByKey.InsertOrAssign(hash, one);
            }
        }
        return b;
    }

    u64 MeshScene::KeyHash(const MeshObjectDescription& description)
    {
        u64 hash = HashBytes(&description.mesh, sizeof(description.mesh));
        const u64 rest[3] = {static_cast<u64>(description.category), description.skinned ? 1u : 0u,
                             description.fade > 0.0f ? 1u : 0u};
        hash = HashBytes(rest, sizeof(rest), hash);
        for (materials::Material* material : description.materials)
        {
            hash = HashBytes(&material, sizeof(material), hash);
        }
        return hash;
    }

    u64 MeshScene::KeyHash(const BatchState& batch)
    {
        const geometry::StaticMesh* mesh = batch.mesh.Get();
        u64 hash = HashBytes(&mesh, sizeof(mesh));
        const u64 rest[3] = {static_cast<u64>(batch.category), batch.skinned ? 1u : 0u, batch.faded ? 1u : 0u};
        hash = HashBytes(rest, sizeof(rest), hash);
        for (const RefPtr<materials::Material>& material : batch.materials)
        {
            const materials::Material* pointer = material.Get();
            hash = HashBytes(&pointer, sizeof(pointer), hash);
        }
        return hash;
    }

    void MeshScene::Join(u32 objectIndex, u32 b)
    {
        if (m_batches[b].members.Size() == m_batches[b].capacity)
        {
            Resize(b, Max(kMinRange, m_batches[b].capacity * 2u));
        }
        BatchState& batch = m_batches[b];
        Object& object = m_objects[objectIndex];
        object.batch = b;
        object.member = static_cast<u32>(batch.members.Size());
        batch.members.PushBack(objectIndex);
        WriteRecord(objectIndex, object.world); // a new place: no motion on its first frame
    }

    void MeshScene::Leave(u32 objectIndex)
    {
        Object& object = m_objects[objectIndex];
        const u32 b = object.batch;
        if (b == kNoBatch)
        {
            return;
        }
        BatchState& batch = m_batches[b];
        const u32 member = object.member;
        const u32 last = static_cast<u32>(batch.members.Size()) - 1u;
        if (member != last)
        {
            // The last member fills the hole, its record with it: the members stay packed.
            const u32 moved = batch.members[last];
            batch.members[member] = moved;
            m_objects[moved].member = member;
            m_records[batch.firstSlot + member] = m_records[batch.firstSlot + last];
            MarkSlot(batch.firstSlot + member);
        }
        batch.members.PopBack();
        object.batch = kNoBatch;
        if (batch.members.IsEmpty())
        {
            GiveRange(batch.firstSlot, batch.capacity);
            if (batch.alone == MeshObjectHandle::kNone)
            {
                if (Array<u32>* candidates = m_batchesByKey.Find(KeyHash(batch)))
                {
                    for (usize i = 0; i < candidates->Size(); ++i)
                    {
                        if ((*candidates)[i] == b)
                        {
                            candidates->RemoveAt(i);
                            break;
                        }
                    }
                    if (candidates->IsEmpty())
                    {
                        (void)m_batchesByKey.Remove(KeyHash(batch));
                    }
                }
            }
            batch = BatchState{};
            m_freeBatches.PushBack(b);
            --m_liveBatches;
            return;
        }
        if (batch.capacity > kMinRange && batch.members.Size() < batch.capacity / 4u)
        {
            Resize(b, Max(kMinRange, batch.capacity / 2u));
        }
    }

    void MeshScene::Resize(u32 b, u32 capacity)
    {
        const u32 first = TakeRange(capacity); // before the old range is given back: they never overlap
        BatchState& batch = m_batches[b];
        for (u32 k = 0; k < batch.members.Size(); ++k)
        {
            m_records[first + k] = m_records[batch.firstSlot + k];
            MarkSlot(first + k);
        }
        if (batch.capacity > 0)
        {
            GiveRange(batch.firstSlot, batch.capacity);
        }
        batch.firstSlot = first;
        batch.capacity = capacity;
    }

    u32 MeshScene::TakeRange(u32 count)
    {
        for (usize i = 0; i < m_freeRanges.Size(); ++i)
        {
            Range& range = m_freeRanges[i];
            if (range.count >= count)
            {
                const u32 first = range.first;
                range.first += count;
                range.count -= count;
                if (range.count == 0)
                {
                    m_freeRanges.RemoveAt(i);
                }
                return first;
            }
        }
        const u32 first = m_span;
        m_span += count;
        m_records.Resize(m_span);
        m_slotChanged.Resize(m_span, false);
        return first;
    }

    void MeshScene::GiveRange(u32 first, u32 count)
    {
        if (count == 0)
        {
            return;
        }
        // Kept in slot order, merged with a free neighbour on either side.
        usize at = 0;
        while (at < m_freeRanges.Size() && m_freeRanges[at].first < first)
        {
            ++at;
        }
        m_freeRanges.Insert(at, Range{first, count});
        if (at + 1 < m_freeRanges.Size() && m_freeRanges[at].first + m_freeRanges[at].count == m_freeRanges[at + 1].first)
        {
            m_freeRanges[at].count += m_freeRanges[at + 1].count;
            m_freeRanges.RemoveAt(at + 1);
        }
        if (at > 0 && m_freeRanges[at - 1].first + m_freeRanges[at - 1].count == m_freeRanges[at].first)
        {
            m_freeRanges[at - 1].count += m_freeRanges[at].count;
            m_freeRanges.RemoveAt(at);
        }
    }

    void MeshScene::WriteRecord(u32 objectIndex, const Float4x4& previousWorld)
    {
        const Object& object = m_objects[objectIndex];
        const u32 slot = m_batches[object.batch].firstSlot + object.member;
        m_records[slot] = GpuInstance{object.world, previousWorld, object.tint};
        MarkSlot(slot);
    }

    void MeshScene::MarkSlot(u32 slot)
    {
        if (!m_slotChanged[slot])
        {
            m_slotChanged[slot] = true;
            m_changed.PushBack(slot);
        }
    }

    void MeshScene::UpdateSphere(u32 objectIndex)
    {
        const Float4 before = m_spheres[objectIndex];
        const bool caster = ComputeBounds(objectIndex);
        NoteCasterChange(caster, before, m_spheres[objectIndex]);
    }

    bool MeshScene::ComputeBounds(u32 objectIndex)
    {
        const Object& object = m_objects[objectIndex];
        if (!object.alive || !object.visible)
        {
            m_spheres[objectIndex] = Float4{0.0f, 0.0f, 0.0f, -1.0f};
            m_boxes[objectIndex] = AABB::Empty();
        }
        else
        {
            const Float3 center = TransformPoint(object.localBounds.Center(), object.world);
            m_spheres[objectIndex] = Float4{center.x, center.y, center.z, SphereRadius(object.localBounds, object.world)};
            m_boxes[objectIndex] = TransformAABB(object.localBounds, object.world);
        }
        const bool caster = CastsFromBatches(objectIndex);
        m_casters[objectIndex] = caster ? 1u : 0u;
        return caster;
    }

    bool MeshScene::CastsFromBatches(u32 objectIndex) const noexcept
    {
        const Object& object = m_objects[objectIndex];
        return object.alive && object.batch != kNoBatch && object.description.castShadows &&
               BatchPathDraws(Batch(object.batch));
    }

    void MeshScene::NoteCasterChange(bool caster, const Float4& before, const Float4& after)
    {
        if (!caster || (before.x == after.x && before.y == after.y && before.z == after.z && before.w == after.w))
        {
            return;
        }
        if (before.w >= 0.0f)
        {
            m_casterChanges.PushBack(before); // where it was: its old shadow leaves the cache
        }
        if (after.w >= 0.0f)
        {
            m_casterChanges.PushBack(after);
        }
    }
}
