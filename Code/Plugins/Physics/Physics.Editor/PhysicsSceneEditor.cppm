// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Physics - :scene_editor partition.
//
// What physics adds to the scene editor, registered through the editor's providers so the scene
// editor names no physics:
//   - the collider gizmos under "Show Colliders": a rigid body's shape, a compound child's, a
//     character's capsule and a joint's anchor and axis, drawn from component data with no world;
//   - the physics block's collision groups, a section of the scene's settings: a list of groups,
//     each with its name and the groups it collides with (flags named by the groups). A pair
//     collides both ways or neither, so a toggle writes both; a new group collides with every
//     group; and only the last group can be removed, since a body keeps its group by index
//     (removing another would renumber the ones after it, a remap of every body this source does
//     not make). A scene without groups shows one, Default. Every edit is the edit context's
//     MutateSceneSettings, so one undo step;
//   - notes under a component's header: a rigid body whose shape is Cooked with no collision shape
//     set has no collider, and a physics component the active backend cannot run as authored (a
//     character with no character controller, a joint kind, a plane or heightfield shape,
//     continuous collision) says what happens to it instead. Each follows an edit, not only a
//     rebuild.

module;
#include "Core/Prelude.h"

export module editor.physics:scene_editor;

import foundation.core;
import foundation.scene;
import foundation.gui;
import foundation.gui.toolkit;
import engine.physics;
import editor.core;
import editor.scene;

using namespace foundation::core;
namespace scene = foundation::scene;

export namespace editor
{
    /// The note under a rigid body whose shape is Cooked with no collision shape set.
    inline constexpr StringView kPhysicsNoColliderText =
        u8"Shape is Cooked but no collision shape is set - this body has no collider. Assign one (import a mesh with Generate "
        u8"collision, or create a Collision Shape asset).";

    /// Edit-time physics collider wireframe, drawn from the RigidBodyComponent's shape and the
    /// entity transform with no physics world. Drawn for every entity when the "Show Colliders"
    /// toggle is on (ctx.showColliders), nothing when off. This is an editor concern, distinct from
    /// the runtime PhysicsSceneSettings.debugDraw, which draws live Jolt bodies during simulation.
    class PhysicsColliderGizmoRenderer final : public IGizmoRenderer
    {
    public:
        [[nodiscard]] const TypeInfo* ComponentType() const override;
        void Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx) override;
        [[nodiscard]] bool DrawWhenUnselected() const override { return true; }
        [[nodiscard]] bool IsOn(const GizmoContext& ctx) const override { return ctx.showColliders; }
    };

    /// Edit-time compound-child collider wireframe (ColliderComponent). The runtime folds every
    /// descendant ColliderComponent into the nearest ancestor body, so "Show Colliders" draws them
    /// too; a rig that showed only the root shape would suggest the child colliders are not
    /// registered. Drawn at the child's own entity transform, in a distinct colour (compound teal),
    /// under the same toggle as the body renderer.
    class ChildColliderGizmoRenderer final : public IGizmoRenderer
    {
    public:
        [[nodiscard]] const TypeInfo* ComponentType() const override;
        void Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx) override;
        [[nodiscard]] bool DrawWhenUnselected() const override { return true; }
        [[nodiscard]] bool IsOn(const GizmoContext& ctx) const override { return ctx.showColliders; }
    };

    /// Edit-time character-controller capsule (CharacterComponent), from radius and halfHeight and
    /// the entity transform. The companion of PhysicsColliderGizmoRenderer, under the same "Show
    /// Colliders" toggle.
    class CharacterColliderGizmoRenderer final : public IGizmoRenderer
    {
    public:
        [[nodiscard]] const TypeInfo* ComponentType() const override;
        void Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx) override;
        [[nodiscard]] bool DrawWhenUnselected() const override { return true; }
        [[nodiscard]] bool IsOn(const GizmoContext& ctx) const override { return ctx.showColliders; }
    };

    /// Edit-time joint constraint gizmo (JointComponent): the anchor cross, a link line to the
    /// connected target entity, and the hinge or slider axis arrow, from component data and
    /// transforms. Same "Show Colliders" toggle and DebugView as the collider gizmos.
    class JointGizmoRenderer final : public IGizmoRenderer
    {
    public:
        [[nodiscard]] const TypeInfo* ComponentType() const override;
        void Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx) override;
        [[nodiscard]] bool DrawWhenUnselected() const override { return true; }
        [[nodiscard]] bool IsOn(const GizmoContext& ctx) const override { return ctx.showColliders; }
    };

    class CollisionGroupsSource final : public foundation::gui::IPropertySource
    {
    public:
        explicit CollisionGroupsSource(SceneEditContext& edit);

        /// Tells the grid when the groups changed outside it (an undo): their rows when a group came,
        /// went or was renamed, their values when only a mask did.
        void Refresh();

        // === IPropertySource ===
        [[nodiscard]] usize ObjectCount() const override { return 1; }
        void GetProperties(StringView parent, Array<foundation::gui::PropertyInfo>& out) const override;
        [[nodiscard]] foundation::gui::Variant GetValue(StringView path, usize object) const override;
        void BeginEdit(StringView) override {}
        void PreviewEdit(StringView, const foundation::gui::PropertyWrite&) override {}
        void CommitEdit(StringView path, const foundation::gui::PropertyWrite& write) override;
        void CancelEdit(StringView) override {}
        bool EditList(StringView path, const foundation::gui::ListEdit& edit) override;
        [[nodiscard]] foundation::gui::Variant GetDefault(StringView, usize) const override { return foundation::gui::Variant{}; }
        bool Revert(StringView) override { return false; }
        [[nodiscard]] String GetRevertText(StringView) const override { return String{}; }
        [[nodiscard]] String CopyValue(StringView) const override { return String{}; }
        bool PasteValue(StringView, StringView, String& reason) override
        {
            reason = String(u8"A collision group does not paste");
            return false;
        }

    private:
        // A path's group (-1: none) and row ("name", "collides"; empty: the group itself).
        struct Where
        {
            bool list = false;
            i64 group = -1;
            String row;
        };
        [[nodiscard]] static Where Parse(StringView path);
        [[nodiscard]] const engine::physics::PhysicsSceneSettings* Settings() const;
        [[nodiscard]] usize Count() const;
        [[nodiscard]] String NameOf(usize group) const;
        [[nodiscard]] u32 MaskOf(usize group) const;
        [[nodiscard]] u64 Signature() const;
        void Mutate(const Function<void(engine::physics::PhysicsSceneSettings&)>& mutate);

        SceneEditContext* m_edit;
        u64 m_signature = 0;
        ShownState m_shown{EditorRootAllocator()}; // the physics block's values at the last look
    };

    /// Adds the physics gizmos to a scene page's registry (a GizmoRendererProviders provider).
    void AddPhysicsGizmos(GizmoRendererRegistry& registry);
    /// Registers the physics notes and the collision groups section with `registry`.
    void RegisterPhysicsInspectorExtras(InspectorExtrasRegistry& registry);
    /// Takes them out of `registry` again.
    void RemovePhysicsInspectorExtras(InspectorExtrasRegistry& registry);

    /// Registers what physics adds to the scene editor (idempotent): the gizmo provider and the
    /// inspector extras, in the editor's own registries.
    void RegisterPhysicsSceneEditor();
    /// Takes it out again.
    void UnregisterPhysicsSceneEditor();
}
