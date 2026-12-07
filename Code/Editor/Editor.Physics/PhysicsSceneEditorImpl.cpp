// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Physics - :scene_editor partition, its body. See PhysicsSceneEditor.cppm.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module editor.physics;

import foundation.core;
import foundation.resource;
import foundation.scene;
import foundation.render;
import foundation.geometry;
import foundation.gui;
import foundation.gui.toolkit;
import foundation.physics;
import foundation.physics.resource; // CollisionShape (ShapeKind::Cooked outline)
import foundation.heightfield;      // Heightfield (ShapeKind::Heightfield bounds)
import engine.physics;
import editor.core;
import editor.scene;

using namespace foundation::core;
namespace geometry = foundation::geometry;
namespace render = foundation::render;
namespace scene = foundation::scene;
namespace gui = foundation::gui;
using engine::physics::PhysicsSceneSettings;

namespace editor
{
    namespace
    {
        // Shape-wireframe drawing shared by the body and child-collider gizmos: one shape at the
        // entity's world transform (a rigid frame for primitives, scaled for cooked outlines), as
        // the runtime builds the Jolt shapes.
        struct ColliderShapeDraw
        {
            foundation::physics::ShapeKind shape = foundation::physics::ShapeKind::Box;
            Float3 halfExtents{0.5f, 0.5f, 0.5f};
            f32 radius = 0.5f;
            f32 halfHeight = 0.5f;
            f32 planeHalfExtent = 1000.0f;
            const foundation::physics::CollisionShape* cooked = nullptr;
            const foundation::heightfield::Heightfield* heightfield = nullptr;
        };

        // A capsule wireframe that reads as a capsule: cap spheres at +-halfHeight and four side
        // lines. A sphere inside a bounding box would read as a box collider with a sphere in it.
        void DrawWireCapsule(render::debug::DebugDraw& dd, const Float4x4& frame, f32 radius,
                             f32 halfHeight, const Color& color)
        {
            const Float3 top = TransformPoint(Float3{0, halfHeight, 0}, frame);
            const Float3 bottom = TransformPoint(Float3{0, -halfHeight, 0}, frame);
            dd.DrawWireSphere(top, radius, color);
            dd.DrawWireSphere(bottom, radius, color);
            const Float3 offsets[4] = {
                {radius, 0, 0}, {-radius, 0, 0}, {0, 0, radius}, {0, 0, -radius}};
            for (const Float3& o : offsets)
            {
                dd.DrawLine(TransformPoint(Float3{o.x, -halfHeight, o.z}, frame),
                            TransformPoint(Float3{o.x, halfHeight, o.z}, frame), color);
            }
        }

        void DrawColliderShape(const ColliderShapeDraw& s, const Float4x4& world,
                               const Color& color, render::debug::DebugDraw& dd)
        {
            using foundation::physics::ShapeKind;
            Float3 position, scale;
            Quaternion rotation;
            if (!Decompose(world, position, rotation, scale))
            {
                return;
            }
            // The rigid (unscaled) frame: primitive sizes are absolute half-extents and radii, as
            // in the runtime.
            const Float4x4 rigid = Transform{position, rotation, Float3{1, 1, 1}}.ToMatrix();
            switch (s.shape)
            {
            case ShapeKind::Box:
                dd.DrawTransformedBox(Float3{} - s.halfExtents, s.halfExtents, rigid, color);
                break;
            case ShapeKind::Sphere:
                dd.DrawWireSphere(position, s.radius, color);
                break;
            case ShapeKind::Capsule:
                DrawWireCapsule(dd, rigid, s.radius, s.halfHeight, color);
                break;
            case ShapeKind::Plane:
            {
                const f32 extent = s.planeHalfExtent < 25.0f ? s.planeHalfExtent : 25.0f;
                const i32 kCells = 10;
                for (i32 g = -kCells; g <= kCells; ++g)
                {
                    const f32 off = extent * static_cast<f32>(g) / kCells;
                    dd.DrawLine(TransformPoint(Float3{off, 0, -extent}, rigid),
                                TransformPoint(Float3{off, 0, extent}, rigid), color);
                    dd.DrawLine(TransformPoint(Float3{-extent, 0, off}, rigid),
                                TransformPoint(Float3{extent, 0, off}, rigid), color);
                }
                break;
            }
            case ShapeKind::Heightfield:
                if (s.heightfield != nullptr)
                {
                    const Float2 ws = s.heightfield->WorldSize();
                    dd.DrawTransformedBox(
                        Float3{-ws.x * 0.5f, s.heightfield->MinY(), -ws.y * 0.5f},
                        Float3{ws.x * 0.5f, s.heightfield->MaxY(), ws.y * 0.5f}, rigid, color);
                }
                break;
            case ShapeKind::Cooked:
                if (s.cooked != nullptr)
                {
                    // The outline is authored at unit scale; apply the entity's scale again.
                    const Float4x4 shapeMatrix = Transform{position, rotation, scale}.ToMatrix();
                    const Array<Float3>& outline = s.cooked->outline;
                    for (usize t = 0; t + 2 < outline.Size(); t += 3)
                    {
                        const Float3 a = TransformPoint(outline[t + 0], shapeMatrix);
                        const Float3 b = TransformPoint(outline[t + 1], shapeMatrix);
                        const Float3 d = TransformPoint(outline[t + 2], shapeMatrix);
                        dd.DrawLine(a, b, color);
                        dd.DrawLine(b, d, color);
                        dd.DrawLine(d, a, color);
                    }
                }
                break;
            }
        }
    }

    const TypeInfo* PhysicsColliderGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::physics::RigidBodyComponent>();
    }

    // Draws the collider's shape wireframe from the component data and the entity's world
    // transform, with no physics world or Jolt body (edit time). Colours are static (dynamic green,
    // static and kinematic blue, trigger yellow), since there is no live body to ask whether it is
    // awake.
    void PhysicsColliderGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                            GizmoContext& ctx)
    {
        if (!ctx.showColliders) // the editor "Show Colliders" toggle (runtime debug draw is separate)
        {
            return;
        }
        const auto* body = component.TryGet<engine::physics::RigidBodyComponent>();
        if (body == nullptr)
        {
            return;
        }
        using foundation::physics::MotionKind;

        const Color color = !ctx.entityEffectivelyActive
                                ? Color{0.45f, 0.45f, 0.45f, 1.0f} // dimmed: sim will skip it
                            : body->isTrigger ? Color{1.0f, 0.8f, 0.2f, 1.0f}
                            : body->motion == MotionKind::Dynamic ? Color{0.3f, 1.0f, 0.4f, 1.0f}
                                                                  : Color{0.4f, 0.6f, 1.0f, 1.0f};
        ColliderShapeDraw s;
        s.shape = body->shape;
        s.halfExtents = body->halfExtents;
        s.radius = body->radius;
        s.halfHeight = body->halfHeight;
        s.planeHalfExtent = body->planeHalfExtent;
        s.cooked = body->collisionShape.Get();
        s.heightfield = body->heightfield.Get();
        DrawColliderShape(s, ctx.scene->GetWorldMatrix(owner), color, *ctx.debug);
    }

    const TypeInfo* ChildColliderGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::physics::ColliderComponent>();
    }

    void ChildColliderGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                          GizmoContext& ctx)
    {
        if (!ctx.showColliders)
        {
            return;
        }
        const auto* collider = component.TryGet<engine::physics::ColliderComponent>();
        if (collider == nullptr)
        {
            return;
        }
        // Compound teal sets the children apart from the body's own shape, so a rig reads as one
        // body and its folded children rather than a pile of wireframes. Dimmed when the entity is
        // effectively inactive (the simulation never folds it in).
        const Color color = ctx.entityEffectivelyActive ? Color{0.25f, 0.85f, 0.8f, 1.0f}
                                                        : Color{0.45f, 0.45f, 0.45f, 1.0f};
        ColliderShapeDraw s;
        s.shape = collider->shape;
        s.halfExtents = collider->halfExtents;
        s.radius = collider->radius;
        s.halfHeight = collider->halfHeight;
        s.planeHalfExtent = collider->planeHalfExtent;
        s.cooked = collider->collisionShape.Get();
        s.heightfield = collider->heightfield.Get();
        DrawColliderShape(s, ctx.scene->GetWorldMatrix(owner), color, *ctx.debug);
    }

    const TypeInfo* CharacterColliderGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::physics::CharacterComponent>();
    }

    // The character controller's capsule from radius and halfHeight at the entity position, in a
    // fixed colour (edit time has no live controller to ask for the on-ground state).
    void CharacterColliderGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                              GizmoContext& ctx)
    {
        if (!ctx.showColliders)
        {
            return;
        }
        const auto* ch = component.TryGet<engine::physics::CharacterComponent>();
        if (ch == nullptr)
        {
            return;
        }
        const Float3 position = detail::WorldPosition(ctx.scene->GetWorldMatrix(owner));
        const Color color = ctx.entityEffectivelyActive
                                ? Color{0.2f, 0.9f, 0.9f, 1.0f}  // cyan
                                : Color{0.45f, 0.45f, 0.45f, 1.0f}; // dimmed: sim will skip it
        const Float4x4 frame =
            Transform{position, Quaternion::Identity, Float3::One}.ToMatrix();
        DrawWireCapsule(*ctx.debug, frame, ch->radius, ch->halfHeight, color);
    }

    const TypeInfo* JointGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::physics::JointComponent>();
    }

    // The joint anchor (a cross), a link line to the connected target (a nil target means the
    // ancestor or the world, and is not drawn), and the hinge or slider axis (an arrow), all from
    // JointComponent data and the transform.
    void JointGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                  GizmoContext& ctx)
    {
        if (!ctx.showColliders)
        {
            return;
        }
        const auto* joint = component.TryGet<engine::physics::JointComponent>();
        if (joint == nullptr)
        {
            return;
        }
        using foundation::physics::JointKind;
        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Float3 anchor = TransformPoint(joint->localAnchor, world);
        const Color color = ctx.entityEffectivelyActive
                                ? Color{1.0f, 0.5f, 0.1f, 1.0f}     // orange
                                : Color{0.45f, 0.45f, 0.45f, 1.0f}; // dimmed: sim will skip it
        render::debug::DebugDraw& dd = *ctx.debug;
        dd.DrawCross(anchor, 0.25f, color);
        // Link to the connected body (a nil target means the nearest ancestor or the world; drawn
        // only when resolved).
        if (!joint->targetEntity.id.IsNil())
        {
            const scene::EntityHandle target = ctx.scene->FindEntity(joint->targetEntity.id);
            if (target.IsAssigned())
            {
                dd.DrawLine(anchor, detail::WorldPosition(ctx.scene->GetWorldMatrix(target)), color);
            }
        }
        // Hinge: the rotation axis; Slider: the slide direction. A short arrow either side of the
        // anchor.
        if (joint->kind == JointKind::Hinge || joint->kind == JointKind::Slider)
        {
            const Float3 axisEnd = TransformPoint(joint->localAnchor + joint->localAxis, world);
            Float3 dir = axisEnd - anchor;
            const f32 len = Length(dir);
            if (len > 1e-4f)
            {
                dir = dir * (1.0f / len);
                dd.DrawArrow(anchor - dir * 0.5f, anchor + dir * 0.5f, color, 0.1f);
            }
        }
    }

    namespace
    {
        constexpr StringView kGroups = u8"groups";
        constexpr u32 kEveryGroup = 0xFFFFFFFFu;

        u64 Mix(u64 hash, u64 value) { return (hash ^ value) * 1099511628211ull; }
    }

    // === CollisionGroupsSource ===

    CollisionGroupsSource::CollisionGroupsSource(SceneEditContext& edit) : m_edit(&edit) { m_signature = Signature(); }

    const PhysicsSceneSettings* CollisionGroupsSource::Settings() const
    {
        foundation::scene::SceneSystem* system = m_edit->FindSystemBySettingsType(&TypeOf<PhysicsSceneSettings>());
        return system != nullptr ? static_cast<const PhysicsSceneSettings*>(system->SettingsInstance()) : nullptr;
    }

    // At least one: a scene without groups has Default, colliding with everything.
    usize CollisionGroupsSource::Count() const
    {
        const PhysicsSceneSettings* settings = Settings();
        return settings != nullptr ? Max<usize>(1u, settings->groupNames.Size()) : 0u;
    }

    String CollisionGroupsSource::NameOf(usize group) const
    {
        const PhysicsSceneSettings* settings = Settings();
        if (settings != nullptr && group < settings->groupNames.Size() && !settings->groupNames[group].IsEmpty())
            return settings->groupNames[group];
        return group == 0 ? String(u8"Default") : Format(u8"Group {}", group);
    }

    // A group without a mask of its own collides with everything.
    u32 CollisionGroupsSource::MaskOf(usize group) const
    {
        const PhysicsSceneSettings* settings = Settings();
        return settings != nullptr && group < settings->groupCollides.Size() ? settings->groupCollides[group] : kEveryGroup;
    }

    u64 CollisionGroupsSource::Signature() const
    {
        u64 hash = Mix(1469598103934665603ull, Count());
        for (usize i = 0; i < Count(); ++i)
            hash = Mix(hash, Hash<String>{}(NameOf(i)));
        return hash;
    }

    namespace
    {
        // The settings block of `type`, as the scene serializes it (nothing when the scene has none).
        void WriteBlock(SceneEditContext& edit, const TypeInfo& type, ISerializer& ar)
        {
            if (foundation::scene::SceneSystem* system = edit.FindSystemBySettingsType(&type))
                system->SerializeSettings(ar);
        }
    }

    void CollisionGroupsSource::Refresh()
    {
        // Called every frame while the scene is selected: the grid hears of it only when a value moved.
        const bool moved = m_shown.Take([this](ISerializer& ar) { WriteBlock(*m_edit, TypeOf<PhysicsSceneSettings>(), ar); });
        const u64 signature = Signature();
        if (signature != m_signature)
        {
            m_signature = signature;
            NotifyPropertiesChanged(); // the flags are named by the groups
        }
        else if (moved)
            NotifyValuesChanged();
    }

    void CollisionGroupsSource::Mutate(const Function<void(PhysicsSceneSettings&)>& mutate)
    {
        // Every group named and masked first, so an edit never leaves a row without its own.
        const usize count = Count();
        Array<String> names;
        Array<u32> masks;
        for (usize i = 0; i < count; ++i)
        {
            names.PushBack(NameOf(i));
            masks.PushBack(MaskOf(i));
        }
        (void)m_edit->MutateSceneSettings(&TypeOf<PhysicsSceneSettings>(), [&](foundation::scene::SceneSystem& system)
                                          {
                                              auto* settings = static_cast<PhysicsSceneSettings*>(system.SettingsInstance());
                                              if (settings == nullptr)
                                                  return;
                                              settings->groupNames = names;
                                              settings->groupCollides = masks;
                                              mutate(*settings);
                                          });
        Refresh();
    }

    CollisionGroupsSource::Where CollisionGroupsSource::Parse(StringView path)
    {
        Where where;
        if (!path.StartsWith(kGroups))
            return where;
        StringView rest = path.SubStr(kGroups.Size(), path.Size() - kGroups.Size());
        if (rest.IsEmpty())
        {
            where.list = true;
            return where;
        }
        if (rest[0] != u8'.')
            return where;
        rest = rest.SubStr(1, rest.Size() - 1);
        usize at = 0;
        i64 index = 0;
        while (at < rest.Size() && rest[at] >= u8'0' && rest[at] <= u8'9')
            index = index * 10 + (rest[at++] - u8'0');
        if (at == 0)
            return where;
        where.group = index;
        if (at + 1 < rest.Size())
            where.row = String(rest.SubStr(at + 1, rest.Size() - at - 1));
        return where;
    }

    void CollisionGroupsSource::GetProperties(StringView parent, Array<gui::PropertyInfo>& out) const
    {
        const usize count = Count();
        if (count == 0)
            return;
        if (parent.IsEmpty())
        {
            gui::PropertyInfo list;
            list.Name = String(kGroups);
            list.DisplayName = String(u8"Collision Groups");
            list.Description = String(u8"A body's group is its index here; a pair of groups collides both ways or neither.");
            list.Kind = gui::PropertyKind::List;
            list.ListOps = gui::PropertyListAdd | gui::PropertyListRemove;
            list.MaxCount = foundation::physics::kCollisionGroupCount;
            out.PushBack(Move(list));
            // Which pairs collide, as a grid of the groups.
            gui::PropertyInfo matrix;
            matrix.Name = String(u8"matrix");
            matrix.DisplayName = String(u8"Collides");
            matrix.Description = String(u8"Where a group's row and another's column meet: whether the two collide (both ways).");
            matrix.Kind = gui::PropertyKind::Group;
            matrix.Hint = String(u8"CollisionMatrix");
            out.PushBack(Move(matrix));
            return;
        }
        const Where where = Parse(parent);
        if (where.list)
        {
            for (usize i = 0; i < count; ++i)
            {
                gui::PropertyInfo group;
                group.Name = Format(u8"{}", i);
                group.DisplayName = Format(u8"{}: {}", i, NameOf(i));
                group.Kind = gui::PropertyKind::Group;
                out.PushBack(Move(group));
            }
            return;
        }
        if (where.group < 0 || static_cast<usize>(where.group) >= count || !where.row.IsEmpty())
            return;
        // A group's row: its name (which pairs collide is the matrix's grid, read and written
        // through each group's `collides`, a hidden row).
        gui::PropertyInfo name;
        name.Name = String(u8"name");
        name.DisplayName = String(u8"Name");
        name.Kind = gui::PropertyKind::String;
        out.PushBack(Move(name));
    }

    gui::Variant CollisionGroupsSource::GetValue(StringView path, usize object) const
    {
        (void)object;
        const Where where = Parse(path);
        if (where.list || path == StringView(u8"matrix"))
            return gui::Variant(static_cast<i64>(Count()));
        if (where.group < 0 || static_cast<usize>(where.group) >= Count())
            return gui::Variant{};
        const usize group = static_cast<usize>(where.group);
        if (where.row == StringView(u8"name"))
            return gui::Variant(NameOf(group).AsView());
        if (where.row == StringView(u8"collides"))
        {
            const u64 shown = Count() >= 32 ? u64{kEveryGroup} : (u64{1} << Count()) - 1u;
            return gui::Variant(static_cast<i64>(MaskOf(group) & shown));
        }
        return gui::Variant{};
    }

    void CollisionGroupsSource::CommitEdit(StringView path, const gui::PropertyWrite& write)
    {
        const Where where = Parse(path);
        if (where.group < 0 || static_cast<usize>(where.group) >= Count())
            return;
        const usize group = static_cast<usize>(where.group);
        if (where.row == StringView(u8"name"))
        {
            const String name(Trim(write.Value.AsString()));
            Mutate([group, name](PhysicsSceneSettings& settings) { settings.groupNames[group] = name; });
            return;
        }
        if (where.row == StringView(u8"collides"))
        {
            const u64 value = static_cast<u64>(write.Value.AsInt());
            const u64 mask = write.Mask;
            Mutate([group, value, mask](PhysicsSceneSettings& settings)
                   {
                       for (usize other = 0; other < settings.groupCollides.Size(); ++other)
                       {
                           if ((mask & (u64{1} << other)) == 0)
                               continue;
                           const bool collides = (value & (u64{1} << other)) != 0;
                           // Both ways: the pair's two rows.
                           u32& mine = settings.groupCollides[group];
                           u32& theirs = settings.groupCollides[other];
                           mine = collides ? mine | (1u << other) : mine & ~(1u << other);
                           theirs = collides ? theirs | (1u << group) : theirs & ~(1u << group);
                       }
                   });
        }
    }

    bool CollisionGroupsSource::EditList(StringView path, const gui::ListEdit& edit)
    {
        if (!Parse(path).list)
            return false;
        const usize count = Count();
        if (edit.Kind == gui::ListEdit::Op::Insert)
        {
            // At the end, whatever place was asked: a body's group is its index.
            if (count >= foundation::physics::kCollisionGroupCount)
                return false;
            Mutate([count](PhysicsSceneSettings& settings)
                   {
                       settings.groupNames.PushBack(Format(u8"Group {}", count));
                       settings.groupCollides.PushBack(kEveryGroup);
                       for (u32& mask : settings.groupCollides)
                           mask |= 1u << count; // every group collides with the new one
                   });
            return true;
        }
        if (edit.Kind == gui::ListEdit::Op::Remove)
        {
            if (count <= 1 || edit.Index + 1 != count)
                return false; // only the last: the others keep their bodies' indices
            const usize last = count - 1;
            Mutate([last](PhysicsSceneSettings& settings)
                   {
                       settings.groupNames.RemoveAt(last);
                       settings.groupCollides.RemoveAt(last);
                       for (u32& mask : settings.groupCollides)
                           mask |= 1u << last; // a group added there later collides with everything
                   });
            return true;
        }
        return false;
    }

    namespace
    {
        void AddNoCollider(InspectorExtras& extras)
        {
            InspectorExtras* at = &extras;
            extras.AddNotice(u8"Collision", [at]() -> String
                             {
                                 SceneEditContext& edit = at->Edit();
                                 auto* bodies = edit.Scene().GetSystem<engine::physics::RigidBodyComponentManager>();
                                 for (const Guid& id : at->Entities())
                                 {
                                     const foundation::scene::EntityHandle e = edit.Resolve(id);
                                     engine::physics::RigidBodyComponent* body = bodies != nullptr && e.IsAssigned() ? bodies->Edit(e) : nullptr;
                                     if (body != nullptr && body->shape == foundation::physics::ShapeKind::Cooked && body->collisionShape.id.IsNil())
                                         return String(kPhysicsNoColliderText);
                                 }
                                 return String{};
                             });
        }

        String Unsupported(StringView backend, const foundation::physics::PhysicsFeatures& features,
                                  const engine::physics::RigidBodyComponent& c)
        {
            return engine::physics::RigidBodyUnsupported(backend, features, c);
        }
        String Unsupported(StringView backend, const foundation::physics::PhysicsFeatures& features,
                                  const engine::physics::ColliderComponent& c)
        {
            return engine::physics::ColliderUnsupported(backend, features, c);
        }
        String Unsupported(StringView backend, const foundation::physics::PhysicsFeatures& features,
                                  const engine::physics::JointComponent& c)
        {
            return engine::physics::JointUnsupported(backend, features, c);
        }
        String Unsupported(StringView backend, const foundation::physics::PhysicsFeatures& features,
                                  const engine::physics::CharacterComponent&)
        {
            return engine::physics::CharacterUnsupported(backend, features);
        }

        // What the active physics backend cannot run of the component, while that holds.
        template <typename Manager>
        void AddUnsupported(InspectorExtras& extras)
        {
            InspectorExtras* at = &extras;
            extras.AddNotice(u8"Physics backend", [at]() -> String
                             {
                                 foundation::physics::IPhysicsBackend* backend = engine::physics::ActivePhysicsBackend(EditorRootAllocator());
                                 if (backend == nullptr)
                                     return String{};
                                 const foundation::physics::PhysicsFeatures features = backend->Features();
                                 SceneEditContext& edit = at->Edit();
                                 auto* components = edit.Scene().GetSystem<Manager>();
                                 for (const Guid& id : at->Entities())
                                 {
                                     const foundation::scene::EntityHandle e = edit.Resolve(id);
                                     const auto* c = components != nullptr && e.IsAssigned() ? components->Get(e) : nullptr;
                                     if (c == nullptr)
                                         continue;
                                     String why = Unsupported(backend->Id(), features, *c);
                                     if (!why.IsEmpty())
                                         return why;
                                 }
                                 return String{};
                             });
        }

        // The physics block's collision groups (reflection does not show them).
        void AddCollisionGroups(InspectorExtras& extras)
        {
            auto source = MakeUnique<CollisionGroupsSource>(EditorRootAllocator(), extras.Edit());
            CollisionGroupsSource* raw = source.Get();
            extras.AddSection(Move(source), [raw]() { raw->Refresh(); });
        }
    }

    void AddPhysicsGizmos(GizmoRendererRegistry& registry)
    {
        IAllocator& allocator = EditorRootAllocator();
        registry.Register(UniquePtr<IGizmoRenderer>(allocator.New<PhysicsColliderGizmoRenderer>(), allocator));
        registry.Register(UniquePtr<IGizmoRenderer>(allocator.New<ChildColliderGizmoRenderer>(), allocator));
        registry.Register(UniquePtr<IGizmoRenderer>(allocator.New<CharacterColliderGizmoRenderer>(), allocator));
        registry.Register(UniquePtr<IGizmoRenderer>(allocator.New<JointGizmoRenderer>(), allocator));
    }

    void RegisterPhysicsInspectorExtras(InspectorExtrasRegistry& registry)
    {
        registry.Register(TypeOf<engine::physics::RigidBodyComponent>(), [](InspectorExtras& extras) { AddNoCollider(extras); });
        registry.Register(TypeOf<engine::physics::RigidBodyComponent>(),
                          [](InspectorExtras& extras) { AddUnsupported<engine::physics::RigidBodyComponentManager>(extras); });
        registry.Register(TypeOf<engine::physics::ColliderComponent>(),
                          [](InspectorExtras& extras) { AddUnsupported<engine::physics::ColliderComponentManager>(extras); });
        registry.Register(TypeOf<engine::physics::JointComponent>(),
                          [](InspectorExtras& extras) { AddUnsupported<engine::physics::JointComponentManager>(extras); });
        registry.Register(TypeOf<engine::physics::CharacterComponent>(),
                          [](InspectorExtras& extras) { AddUnsupported<engine::physics::CharacterComponentManager>(extras); });
        registry.Register(TypeOf<PhysicsSceneSettings>(), [](InspectorExtras& extras) { AddCollisionGroups(extras); });
    }

    void RemovePhysicsInspectorExtras(InspectorExtrasRegistry& registry)
    {
        registry.Remove(TypeOf<engine::physics::RigidBodyComponent>());
        registry.Remove(TypeOf<engine::physics::ColliderComponent>());
        registry.Remove(TypeOf<engine::physics::JointComponent>());
        registry.Remove(TypeOf<engine::physics::CharacterComponent>());
        registry.Remove(TypeOf<PhysicsSceneSettings>());
    }

    void RegisterPhysicsSceneEditor()
    {
        GizmoRendererProviders::Get().Register(&AddPhysicsGizmos);
        RemovePhysicsInspectorExtras(InspectorExtrasRegistry::Get()); // registered once, whoever asks twice
        RegisterPhysicsInspectorExtras(InspectorExtrasRegistry::Get());
    }

    void UnregisterPhysicsSceneEditor()
    {
        GizmoRendererProviders::Get().Unregister(&AddPhysicsGizmos);
        RemovePhysicsInspectorExtras(InspectorExtrasRegistry::Get());
    }
}
