// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Engine::Render - the `:mesh_feed` partition.
///
/// MeshSceneFeeder keeps a render::MeshScene in step with a scene's mesh components. Once a
/// frame, where extraction runs, it turns what changed into calls: the mesh manager's marks (a
/// component added, written, read in or set by a script) and removals, the scene's moved list
/// and its activity list, the palette sources' posed meshes, and the few meshes that change every
/// frame (a skinned mesh's posed bounds). A mesh at rest costs it
/// nothing. What it gives an object is what extraction gives the mesh's item: the same world
/// sphere, mesh, materials, category, colour and fade.
module;
#include "Core/Prelude.h"

export module engine.render:mesh_feed;

import foundation.core;
import foundation.scene;
import foundation.render;
import foundation.materials;
import foundation.resource; // ResourceManager: a reload or a late load is seen through its product generation
import :components;

using namespace foundation::core;

export namespace engine::render
{
    namespace scene = foundation::scene;

    class MeshSceneFeeder
    {
    public:
        /// `resources` (optional) is what the scene's references resolve through: when its product
        /// generation moves (a reload, a late load, an eviction), the next Sync describes every mesh
        /// again, since a product swapped behind a reference marks no component.
        MeshSceneFeeder(IAllocator& allocator, scene::Scene& scene, foundation::render::MeshScene& meshes,
                        const foundation::resource::ResourceManager* resources = nullptr);
        ~MeshSceneFeeder();
        MeshSceneFeeder(const MeshSceneFeeder&) = delete;
        MeshSceneFeeder& operator=(const MeshSceneFeeder&) = delete;

        /// Brings the mesh scene up to date, once a frame after the scene's transforms are current.
        /// The first call, or the first after the scene gains a mesh manager, adds every mesh.
        void Sync();

        /// Another resource manager (the editor replaces its own): every mesh is described again
        /// at the next Sync, through the new one.
        void SetResources(const foundation::resource::ResourceManager* resources) noexcept
        {
            m_resources = resources;
            m_productGeneration = ~u64{0};
        }

        /// The meshes with a slot the mesh scene does not draw (a blended one): their items are
        /// still extracted each frame (ExtractMeshItemsInto), for depth order against sprites and
        /// particles.
        [[nodiscard]] Span<const scene::EntityHandle> ItemMeshes() const noexcept
        {
            return Span<const scene::EntityHandle>{m_itemMeshes.Data(), m_itemMeshes.Size()};
        }

        /// Compares the mesh scene with `extracted`, a fresh extraction of the same scene
        /// (ExtractSceneInto) after Sync: every item the mesh scene draws (DrawnFromMeshScene) has
        /// its entity's object, at the same sphere, with the same mesh, first material, colour and
        /// fade, in a batch that draws its category; and no more objects are visible than those
        /// items' meshes. Returns how many differ, the first described in `first`. A missed change
        /// is a stale mesh, which extraction cannot have: this finds one.
        [[nodiscard]] u32 Compare(const foundation::render::ExtractedScene& extracted, String* first = nullptr) const;

        /// The object the mesh scene holds for `entity`'s mesh, or an unassigned handle.
        [[nodiscard]] foundation::render::MeshObjectHandle ObjectOf(scene::EntityHandle entity) const noexcept;

        /// The meshes waiting for their mesh to resolve, each listed once.
        [[nodiscard]] usize PendingCount() const noexcept { return m_pending.Size(); }

    private:
        struct Held
        {
            scene::EntityHandle entity = scene::EntityHandle::Invalid();
            foundation::render::MeshObjectHandle object;
            const void* mesh = nullptr; // the mesh it was placed with: another one's bounds differ
            bool skinned = false;
            bool items = false; // listed in m_itemMeshes
            u64 placed = 0;     // the sync that last placed it (each is placed once a sync)
        };
        // A mesh this sync places (moved, or skinned), and where its new place is worked out.
        struct Placing
        {
            scene::EntityHandle entity;
            const MeshComponent* component = nullptr;
            foundation::render::MeshObjectHandle object;
            bool skinned = false;
        };
        void PlaceAll();
        void ListItems(Held& held, bool items);

        void Start(MeshComponentManager& manager);
        void AddOrSet(scene::EntityHandle entity, const MeshComponent& component);
        void Drop(scene::EntityHandle entity);
        void Place(scene::EntityHandle entity, const MeshComponent& component);
        [[nodiscard]] bool Visible(scene::EntityHandle entity, const MeshComponent& component) const;
        [[nodiscard]] Held* Find(scene::EntityHandle entity) noexcept;

        IAllocator* m_allocator;
        scene::Scene* m_scene;
        foundation::render::MeshScene* m_meshes;
        const foundation::resource::ResourceManager* m_resources;
        u64 m_productGeneration = 0; // the resources' generation the meshes were last described at
        MeshComponentManager* m_manager = nullptr;
        scene::Scene::ChangeListId m_moved;
        scene::Scene::ChangeListId m_activity;
        Array<Held> m_held;                     // by entity index
        Array<scene::EntityHandle> m_skinned;   // their posed bounds change every frame
        Array<scene::EntityHandle> m_pending;   // a mesh not resolved yet: tried again each frame
        Array<scene::EntityHandle> m_pendingOf; // by entity index, the entity m_pending lists there
        Array<scene::EntityHandle> m_itemMeshes; // ItemMeshes
        Array<materials::Material*> m_slots;    // scratch: a description's materials
        u64 m_syncSerial = 0;
        u64 m_posedVersion = 0; // scene::SkinningPaletteVersion when last asked
        Array<Placing> m_toPlace;                            // scratch: this sync's placements
        Array<foundation::render::MeshPlacement> m_placements;
        Array<foundation::render::MeshPose> m_poses;
    };
}
