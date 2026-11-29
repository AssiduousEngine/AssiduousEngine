// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// MeshScene - what a scene's meshes draw, kept between frames and changed by calls, not rebuilt
// from the scene every frame (Documentation/Specs/retained-render-scene.md).
//
// It holds objects and batches. An object is one mesh at one transform, reached by a handle (index
// and generation) its feeder keeps; its culling data sits in flat arrays by index, apart from the
// rest. A batch is every object drawing with the same mesh, the same materials, the same category
// and the same skinned and faded flags, compared exactly; it holds a reference on its mesh and materials, so
// nothing it draws is freed between a sync and the frame's recording. An object with material
// overrides is a batch of one.
//
// Each batch owns a contiguous range of instance slots, its members packed at the front, so a
// batch whose members are all visible draws its range directly. A batch that fills its range moves
// to one twice the size, one that falls below a quarter moves to one half the size, and freed
// ranges merge with their free neighbours; when free ranges pass half the slots in use, Compact
// moves the batches down. Every record a call changes is listed once for the frame's upload.
//
// It knows nothing of scene::Scene: the feeder (engine.render) turns scene changes into calls.
module;
#include "Core/Prelude.h"

export module foundation.render:mesh_scene;

import foundation.core;
import foundation.geometry;
import foundation.materials;
import :data;
import :instance_table; // GpuInstance: the record each slot holds

using namespace foundation::core;
namespace materials = foundation::materials;
namespace geometry = foundation::geometry;

export namespace foundation::render
{
    /// An object in a MeshScene: its index and the generation it was made in, so a handle kept
    /// past its object's removal reads as gone, never as the object that took its index.
    struct MeshObjectHandle
    {
        static constexpr u32 kNone = 0xFFFFFFFFu;
        u32 index = kNone;
        u32 generation = 0;
        [[nodiscard]] bool IsAssigned() const noexcept { return index != kNone; }
        bool operator==(const MeshObjectHandle&) const noexcept = default;
    };

    /// What an object draws, apart from where: what its batch is chosen by, and what each instance
    /// carries.
    struct MeshObjectDescription
    {
        geometry::StaticMesh* mesh = nullptr;
        // Its material per slot (SubMesh::materialIndex), at least one.
        Span<materials::Material* const> materials;
        RenderCategory category = RenderCategories::Opaque;
        bool skinned = false;
        bool castShadows = true;
        // Material properties of its own (borrowed for the call: the scene keeps a copy), and their
        // version: it draws alone, a batch of one, with material instances of its own, kept by
        // `scene` (the scene's serial) and `entityId`.
        Span<const MaterialPropertyOverride> overrides;
        u32 overrideVersion = 0;
        u64 scene = 0;
        Color color{1.0f, 1.0f, 1.0f, 1.0f}; // linear
        f32 fade = 0.0f;
        f32 lodBias = 0.0f;
        i32 forceLod = -1;
        u64 entityId = 0;
    };

    /// A skinned object's pose this frame: its palette and last frame's (borrowed from its animator
    /// for the frame, as an item's are), and how many bones each holds.
    struct MeshPose
    {
        const Float4x4* current = nullptr;
        const Float4x4* previous = nullptr;
        u32 boneCount = 0;
    };

    /// One object's new place, for SetTransforms.
    struct MeshPlacement
    {
        MeshObjectHandle object;
        Float4x4 world = Float4x4::Identity();
        AABB localBounds;
    };

    /// A batch, as a frame reads it: what it draws with, and the slots its members hold, at
    /// `firstSlot` and on (`memberCount` of them, inside `capacity`).
    struct MeshBatchView
    {
        geometry::StaticMesh* mesh = nullptr;
        Span<const RefPtr<materials::Material>> materials;
        RenderCategory category = RenderCategories::Opaque;
        bool skinned = false;
        bool faded = false; // its members fade (the dithered forward), each by its own amount
        bool alone = false; // an object with overrides, drawn alone
        u32 firstSlot = 0;
        u32 memberCount = 0;
        u32 capacity = 0;
    };

    /// Whether any of a batch's slots draws in `category` (an unresolved slot draws as slot 0), as
    /// extraction splits a mesh into an item per category its slots draw in.
    [[nodiscard]] inline bool BatchDrawsIn(const MeshBatchView& batch, RenderCategory category) noexcept
    {
        const materials::Material* first = batch.materials.IsEmpty() ? nullptr : batch.materials[0].Get();
        for (const RefPtr<materials::Material>& slot : batch.materials)
        {
            const materials::Material* m = slot.Get() != nullptr ? slot.Get() : first;
            if (MeshSlotCategory(m, batch.faded ? 1.0f : 0.0f) == category)
            {
                return true;
            }
        }
        return batch.materials.IsEmpty() && category == batch.category;
    }

    /// Whether a batch's slots draw in more than one category (a pane's glass blended, its frame
    /// opaque): each category's draw then takes only its own slots' submeshes.
    [[nodiscard]] inline bool BatchSplitsCategories(const MeshBatchView& batch) noexcept
    {
        const materials::Material* first = batch.materials.IsEmpty() ? nullptr : batch.materials[0].Get();
        for (const RefPtr<materials::Material>& slot : batch.materials)
        {
            const materials::Material* m = slot.Get() != nullptr ? slot.Get() : first;
            if (MeshSlotCategory(m, batch.faded ? 1.0f : 0.0f) != batch.category)
            {
                return true;
            }
        }
        return false;
    }

    /// Whether the mesh scene's batch path draws a batch's members (the camera views' opaque and
    /// masked plain meshes, faded or not, with overrides of their own or not, and the opaque and
    /// masked slots of a mesh split by category), skinned or not. The item path draws everything else (a
    /// split mesh's blended slots among it), and leaves out exactly the items DrawnFromMeshScene
    /// names, so nothing is drawn twice or missed.
    [[nodiscard]] inline bool BatchPathDraws(const MeshBatchView& batch) noexcept
    {
        return (BatchDrawsIn(batch, RenderCategories::Opaque) || BatchDrawsIn(batch, RenderCategories::Masked));
    }

    /// The same, asked of an extracted item: a plain mesh's item (or one category's item of a
    /// split mesh) drawn opaque or masked.
    [[nodiscard]] inline bool DrawnFromMeshScene(const RenderData& item) noexcept
    {
        if (item.kind != RenderDataKind::Mesh)
        {
            return false;
        }
        const auto& mesh = static_cast<const MeshRenderData&>(item);
        return !mesh.multiMesh &&
               (mesh.category == RenderCategories::Opaque || mesh.category == RenderCategories::Masked);
    }

    class MeshScene
    {
    public:
        /// No batch.
        static constexpr u32 kNoBatch = 0xFFFFFFFFu;
        /// The smallest range a batch is given.
        static constexpr u32 kMinRange = 4;

        explicit MeshScene(IAllocator& allocator);
        MeshScene(const MeshScene&) = delete;
        MeshScene& operator=(const MeshScene&) = delete;

        // ---- changes ----

        /// Adds an object; null mesh or no material is refused (an unassigned handle).
        [[nodiscard]] MeshObjectHandle Add(const MeshObjectDescription& description, const Float4x4& world,
                                           const AABB& localBounds);
        /// Moves an object: its culling data and its record. The record's previous world is the
        /// world it had, and catches up at the next BeginFrame.
        void SetTransform(MeshObjectHandle object, const Float4x4& world, const AABB& localBounds);
        /// The same for many objects at once (a frame's moved and skinned meshes), each object at
        /// most once: the per-object work runs across the job system when there is enough of it.
        void SetTransforms(Span<const MeshPlacement> placements);
        /// Below this many placements SetTransforms stays on the calling thread.
        static constexpr u32 kParallelPlacements = 256;
        /// Anything but the transform; may move the object to another batch. A description that
        /// changes nothing does nothing.
        void Set(MeshObjectHandle object, const MeshObjectDescription& description);
        /// Its entity's effective activity: a hidden object keeps its batch and its slot, and is
        /// culled always.
        void SetVisible(MeshObjectHandle object, bool visible);
        void Remove(MeshObjectHandle object);

        /// A frame begins: the objects moved in the last one have their previous world caught up
        /// (their records are listed once more), and the changed list starts empty.
        void BeginFrame();

        // ---- reads ----

        [[nodiscard]] bool IsValid(MeshObjectHandle object) const noexcept;
        [[nodiscard]] u32 ObjectCount() const noexcept { return m_liveObjects; }
        [[nodiscard]] u32 BatchCount() const noexcept { return m_liveBatches; }
        /// Per object index: xyz the world centre, w the radius, negative for no object or a hidden
        /// one (never visible).
        [[nodiscard]] Span<const Float4> Spheres() const noexcept;
        [[nodiscard]] u32 BatchOf(MeshObjectHandle object) const noexcept;
        [[nodiscard]] u32 SlotOf(MeshObjectHandle object) const noexcept;
        [[nodiscard]] bool IsBatch(u32 batch) const noexcept;
        /// A skinned object's pose, given every frame it is drawn (its palettes are the frame's);
        /// an empty pose takes it off the posed list.
        void SetPose(MeshObjectHandle handle, const MeshPose& pose);
        [[nodiscard]] const MeshPose& Pose(u32 objectIndex) const noexcept { return m_poses[objectIndex]; }
        /// Whether each object (by index) casts a shadow from the batches: shadows on, and a batch the
        /// batch path draws (a mesh all blended casts none). 1 or 0.
        [[nodiscard]] Span<const u8> Casters() const noexcept { return Span<const u8>{m_casters.Data(), m_casters.Size()}; }
        /// Each object's world box by index, as extraction gives an item (empty when hidden or none):
        /// what shadows land on, which the cascades fit to.
        [[nodiscard]] Span<const AABB> WorldBoxes() const noexcept { return Span<const AABB>{m_boxes.Data(), m_boxes.Size()}; }
        /// This frame's shadow casters that appeared, moved or went (since BeginFrame): each one's
        /// sphere before and after, whichever it had. Cached shadows redraw what these touch.
        [[nodiscard]] Span<const Float4> CasterChanges() const noexcept
        {
            return Span<const Float4>{m_casterChanges.Data(), m_casterChanges.Size()};
        }
        /// The objects with a pose, whose bones the frame uploads.
        [[nodiscard]] Span<const u32> Posed() const noexcept { return Span<const u32>{m_posed.Data(), m_posed.Size()}; }
        /// One past the highest batch index (some below it may be free: IsBatch).
        [[nodiscard]] u32 BatchIndexEnd() const noexcept { return static_cast<u32>(m_batches.Size()); }
        /// What an object was described with (its materials span is not kept: see the batch).
        [[nodiscard]] const MeshObjectDescription& Description(u32 objectIndex) const noexcept
        {
            return m_objects[objectIndex].description;
        }
        [[nodiscard]] MeshBatchView Batch(u32 batch) const noexcept;
        /// The object index at each of a batch's member slots, in slot order.
        [[nodiscard]] Span<const u32> BatchMembers(u32 batch) const noexcept;

        /// The instance records by slot, and the slots changed since BeginFrame, each once.
        [[nodiscard]] Span<const GpuInstance> Records() const noexcept;
        [[nodiscard]] Span<const u32> ChangedSlots() const noexcept;
        /// The slots the ranges span (in use and free).
        [[nodiscard]] u32 SlotSpan() const noexcept;
        /// Free slots inside the span, in ranges no batch holds.
        [[nodiscard]] u32 FreeSlots() const noexcept;
        /// Moves every batch down to close the free ranges, in slot order, when the free slots pass
        /// half the slots in use. True when it moved any.
        bool Compact();

    private:
        struct Object
        {
            u32 generation = 0;
            bool alive = false;
            bool visible = true;
            u32 batch = kNoBatch;
            u32 member = 0; // its place in the batch's members
            Float4x4 world = Float4x4::Identity();
            AABB localBounds;
            Color tint{1.0f, 1.0f, 1.0f, 1.0f};
            // Its materials span is not kept (see BatchState); its overrides span reads the scene's
            // own copy (m_overrides).
            MeshObjectDescription description;
        };
        struct BatchState
        {
            bool alive = false;
            RefPtr<geometry::StaticMesh> mesh;
            Array<RefPtr<materials::Material>> materials;
            RenderCategory category = RenderCategories::Opaque;
            bool skinned = false;
            bool faded = false;
            u32 alone = MeshObjectHandle::kNone; // an object with overrides: its batch alone
            u32 firstSlot = 0;
            u32 capacity = 0;
            Array<u32> members; // object indices, in slot order
        };
        struct Range
        {
            u32 first = 0;
            u32 count = 0;
        };

        [[nodiscard]] bool Live(MeshObjectHandle object) const noexcept;
        [[nodiscard]] u32 FindOrMakeBatch(const MeshObjectDescription& description, u32 objectIndex);
        [[nodiscard]] static u64 KeyHash(const MeshObjectDescription& description);
        [[nodiscard]] static u64 KeyHash(const BatchState& batch);
        void Join(u32 objectIndex, u32 batch);
        void Leave(u32 objectIndex);
        void Resize(u32 batch, u32 capacity);
        [[nodiscard]] u32 TakeRange(u32 count);
        void GiveRange(u32 first, u32 count);
        void WriteRecord(u32 objectIndex, const Float4x4& previousWorld);
        void MarkSlot(u32 slot);
        void UpdateSphere(u32 objectIndex);
        void KeepDescription(u32 objectIndex, const MeshObjectDescription& description);
        [[nodiscard]] bool CastsFromBatches(u32 objectIndex) const noexcept;
        // An object's sphere, box and caster flag from its world and bounds; whether it casts.
        bool ComputeBounds(u32 objectIndex);
        // SetTransforms' per-object state between its parallel and serial halves.
        struct Placed
        {
            Float4 before;
            u32 index = 0;
            u32 slot = 0;
            bool live = false;
            bool caster = false;
            bool wasMarked = false;
        };
        void NoteCasterChange(bool caster, const Float4& before, const Float4& after);

        IAllocator* m_allocator;
        Array<Object> m_objects;
        Array<u32> m_freeObjects;
        Array<Float4> m_spheres;
        Array<BatchState> m_batches;
        Array<u32> m_freeBatches;
        // Shared batches by a hash of their key, each hash's batches compared exactly: finding an
        // object's batch costs the few that share its hash, not every batch.
        HashMap<u64, Array<u32>> m_batchesByKey;
        Array<Range> m_freeRanges; // by first slot, none adjacent
        Array<GpuInstance> m_records;
        Array<bool> m_slotChanged;
        Array<u32> m_changed;
        Array<u32> m_movedThisFrame; // object indices whose previous world catches up next frame
        Array<u32> m_movedLastFrame;
        HashMap<u32, Array<MaterialPropertyOverride>> m_overrides; // by object index: the few that have them
        Array<MeshPose> m_poses; // by object index
        Array<u32> m_posed;      // the object indices with a pose
        Array<Float4> m_casterChanges; // CasterChanges
        Array<AABB> m_boxes;           // WorldBoxes
        Array<u8> m_casters;           // Casters
        Array<Placed> m_placed;        // SetTransforms' scratch
        u32 m_span = 0;
        u32 m_liveObjects = 0;
        u32 m_liveBatches = 0;
    };
}
