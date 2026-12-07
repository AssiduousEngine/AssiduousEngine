// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Scene - :component_gizmos partition.
//
// IGizmoRenderer and its registry: per-component-type viewport gizmos drawn through debug-draw. The
// reflection probe gizmo draws a wire box from halfExtents, as probes are boxes. DrawWhenUnselected
// defaults to false, so unselected lights do not all draw their range spheres; entity markers
// already anchor unselected entities. The interface is type-erased on reflection Instances (there
// is no Component base class), so a renderer looks its data up from the manager's
// GetComponentInstance.

module;
#include "Core/Prelude.h"

module editor.scene;

import foundation.core;
import foundation.scene;
import foundation.render;
import foundation.geometry;
import engine.render;
import engine.spline;
import engine.animation;
import foundation.animation; // kMaxAimBones
import foundation.spline;

using namespace foundation::core;
namespace geometry = foundation::geometry;
namespace render = foundation::render;
namespace scene = foundation::scene;

namespace editor
{
    GizmoRendererProviders& GizmoRendererProviders::Get()
    {
        static GizmoRendererProviders providers;
        return providers;
    }

    const TypeInfo* CameraGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::render::CameraComponent>();
    }

    void CameraGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                   GizmoContext& ctx)
    {
        const auto* camera = component.TryGet<engine::render::CameraComponent>();
        if (camera == nullptr)
        {
            return;
        }

        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Float3 position = detail::WorldPosition(world);
        const Float3 forward = detail::WorldForward(world);
        const Float3 up = (Abs(forward.y) < 0.99f) ? Float3{0, 1, 0} : Float3{0, 0, 1};

        // Short preview frustum (clamped far) so scene cameras stay readable; an orthographic
        // camera draws as the box it sees.
        engine::render::CameraComponent preview = *camera;
        preview.nearZ = Max(camera->nearZ, 0.01f);
        preview.farZ = Min(camera->farZ, 8.0f);
        const Float4x4 view = Float4x4::LookAtRH(position, position + forward, up);
        const Float4x4 proj = engine::render::MakeCameraProjection(preview, camera->aspect);
        ctx.debug->DrawFrustum(Inverse(view * proj), Color{0.9f, 0.9f, 0.9f, 1.0f});
    }
    const TypeInfo* DecalGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::render::DecalComponent>();
    }

    void DecalGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                  GizmoContext& ctx)
    {
        const auto* decal = component.TryGet<engine::render::DecalComponent>();
        if (decal == nullptr)
        {
            return;
        }

        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Float3 position = detail::WorldPosition(world);
        render::debug::DebugDraw& dd = *ctx.debug;
        const Color color{1.0f, 0.75f, 0.2f, 1.0f};

        const Float3 he = decal->size * 0.5f;
        dd.DrawTransformedBox(Float3{} - he, he, world, color);
        // Projection direction: local +Z (the opposite of the camera-style forward).
        const Float3 projDir = Float3{} - detail::WorldForward(world);
        dd.DrawArrow(position, position + projDir * (he.z + 0.35f), color, 0.12f);
    }

    const TypeInfo* SplineGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::spline::SplineComponent>();
    }
    void SplineGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                   GizmoContext& ctx)
    {
        const auto* spline = component.TryGet<engine::spline::SplineComponent>();
        if (spline == nullptr)
        {
            return;
        }
        const auto& curve = spline->curve;
        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Color curveColor{0.35f, 0.85f, 1.0f, 1.0f};
        const u32 segments = curve.SegmentCount();
        if (segments > 0)
        {
            const u32 steps = segments * foundation::spline::kSplineCurveSamplesPerSegment;
            Float3 previous = TransformPoint(curve.Evaluate(0.0f), world);
            for (u32 i = 1; i <= steps; ++i)
            {
                const f32 t =
                    curve.MaxT() * static_cast<f32>(i) / static_cast<f32>(steps);
                const Float3 position = TransformPoint(curve.Evaluate(t), world);
                ctx.debug->DrawLine(previous, position, curveColor);
                previous = position;
            }
        }
        for (const foundation::spline::SplinePoint& point : curve.points)
        {
            ctx.debug->DrawWireSphere(TransformPoint(point.position, world), 0.1f,
                                      Color{1.0f, 0.85f, 0.2f, 1.0f}, 12);
        }
    }

    void GizmoRendererRegistry::Register(UniquePtr<IGizmoRenderer> renderer)
    {
        if (renderer)
        {
            m_renderers.PushBack(Move(renderer));
        }
    }

    IGizmoRenderer* GizmoRendererRegistry::Find(const TypeInfo* componentType) const
    {
        for (const UniquePtr<IGizmoRenderer>& r : m_renderers)
        {
            if (r->ComponentType() == componentType)
            {
                return r.Get();
            }
        }
        return nullptr;
    }

    void GizmoRendererRegistry::DrawEntity(scene::EntityHandle entity, bool selected,
                                           GizmoContext& ctx) const
    {
        if (ctx.scene == nullptr || ctx.debug == nullptr || !entity.IsAssigned())
        {
            return;
        }
        ctx.entityEffectivelyActive = ctx.scene->IsEffectivelyActive(entity);
        ctx.scene->ForEachManager(
            [&](scene::ComponentManagerBase& mgr)
            {
                if (!mgr.HasComponent(entity))
                {
                    return;
                }
                IGizmoRenderer* renderer = Find(mgr.ComponentType());
                if (renderer == nullptr)
                {
                    return;
                }
                if (!selected && !renderer->DrawWhenUnselected())
                {
                    return;
                }
                const Instance component = mgr.GetComponentInstance(entity);
                if (!component.IsEmpty())
                {
                    renderer->Draw(component, entity, ctx);
                }
            });
    }

    void GizmoRendererRegistry::DrawScene(scene::Scene& scene, Span<const Guid> selected, GizmoContext& ctx) const
    {
        if (ctx.debug == nullptr)
        {
            return;
        }
        ctx.scene = &scene;
        // The selection: every component's gizmo, as DrawEntity draws one entity.
        for (const Guid& id : selected)
        {
            const scene::EntityHandle entity = scene.FindEntity(id);
            if (entity.IsAssigned())
            {
                DrawEntity(entity, true, ctx);
            }
        }
        // The rest: only the renderers that draw unselected and are on, each over the owners of its
        // own component. Asking every entity of every manager would cost a forty-thousand-mesh scene
        // most of a frame to draw nothing.
        HashSet<Guid> chosen;
        bool selectionKnown = false;
        for (const UniquePtr<IGizmoRenderer>& renderer : m_renderers)
        {
            if (!renderer->DrawWhenUnselected() || !renderer->IsOn(ctx))
            {
                continue;
            }
            scene::ComponentManagerBase* manager = scene.FindManagerByComponentType(*renderer->ComponentType());
            if (manager == nullptr)
            {
                continue;
            }
            if (!selectionKnown)
            {
                for (const Guid& id : selected)
                {
                    chosen.Insert(id);
                }
                selectionKnown = true;
            }
            for (const scene::EntityHandle owner : manager->OwnerHandles())
            {
                // The raw pool holds components leaving this frame too: they are passed by.
                if (!manager->HasComponent(owner) || chosen.Contains(scene.GetEntityId(owner)))
                {
                    continue;
                }
                const Instance component = manager->GetComponentInstance(owner);
                if (!component.IsEmpty())
                {
                    ctx.entityEffectivelyActive = scene.IsEffectivelyActive(owner);
                    renderer->Draw(component, owner, ctx);
                }
            }
        }
    }

    const TypeInfo* LightGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::render::LightComponent>();
    }

    void LightGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                  GizmoContext& ctx)
    {
        const auto* light = component.TryGet<engine::render::LightComponent>();
        if (light == nullptr)
        {
            return;
        }

        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Float3 position = detail::WorldPosition(world);
        const Float3 forward = detail::WorldForward(world);
        render::debug::DebugDraw& dd = *ctx.debug;
        const Color color{Clamp(light->color.r, 0.0f, 1.0f), Clamp(light->color.g, 0.0f, 1.0f),
                          Clamp(light->color.b, 0.0f, 1.0f), 1.0f};

        switch (light->type)
        {
        case engine::render::LightType::Directional:
        {
            detail::DrawCenterCross(dd, position, 0.3f, color);
            const Float3 tip = position + forward * 1.5f;
            dd.DrawArrow(position, tip, color, 0.2f);
            break;
        }
        case engine::render::LightType::Point:
        {
            dd.DrawWireSphere(position, light->range, color, 24);
            detail::DrawCenterCross(dd, position, 0.15f, color);
            break;
        }
        case engine::render::LightType::Spot:
        {
            const f32 tipDist = Max(light->range, 0.1f);
            const Float3 tipCenter = position + forward * tipDist;
            const f32 tipRadius = tipDist * Tan(light->outerAngle);

            const Float3 up = (Abs(forward.y) < 0.99f) ? Float3{0, 1, 0} : Float3{0, 0, 1};
            const Float3 right = Normalized(Cross(forward, up));
            const Float3 trueUp = Cross(right, forward);

            dd.DrawCircle(tipCenter, right, trueUp, tipRadius, color, 24);
            dd.DrawLine(position, tipCenter + right * tipRadius, color);
            dd.DrawLine(position, tipCenter - right * tipRadius, color);
            dd.DrawLine(position, tipCenter + trueUp * tipRadius, color);
            dd.DrawLine(position, tipCenter - trueUp * tipRadius, color);
            break;
        }
        }
    }
    const TypeInfo* ReflectionProbeGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::render::ReflectionProbeComponent>();
    }

    void ReflectionProbeGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                            GizmoContext& ctx)
    {
        const auto* probe = component.TryGet<engine::render::ReflectionProbeComponent>();
        if (probe == nullptr)
        {
            return;
        }

        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Float3 position = detail::WorldPosition(world);
        render::debug::DebugDraw& dd = *ctx.debug;
        const Color color{0.4f, 0.8f, 1.0f, 1.0f};

        dd.DrawTransformedBox(Float3{} - probe->halfExtents, probe->halfExtents, world, color);
        detail::DrawCenterCross(dd, position, 0.2f, color);
    }

    const TypeInfo* LodOverlayGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::render::MeshComponent>();
    }

    void LodOverlayGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner,
                                       GizmoContext& ctx)
    {
        if (!ctx.lodOverlay || ctx.viewCamera == nullptr)
        {
            return;
        }
        const auto* mc = component.TryGet<engine::render::MeshComponent>();
        if (mc == nullptr)
        {
            return;
        }
        const geometry::StaticMesh* mesh = mc->mesh.Get();
        if (mesh == nullptr || mesh->lodCount <= 1)
        {
            return;
        }
        // World bounds as extraction sees them: the local AABB center through the entity's world
        // matrix, and a radius of half the transformed box diagonal (conservative, and close enough
        // for the same pick the renderer makes).
        const Float4x4 world = ctx.scene->GetWorldMatrix(owner);
        const Float3 center = TransformPoint(mesh->bounds.Center(), world);
        Float3 minCorner = center;
        Float3 maxCorner = center;
        const Float3 lo = mesh->bounds.min;
        const Float3 hi = mesh->bounds.max;
        for (u32 corner = 0; corner < 8; ++corner)
        {
            const Float3 local{(corner & 1) ? hi.x : lo.x, (corner & 2) ? hi.y : lo.y,
                               (corner & 4) ? hi.z : lo.z};
            const Float3 p = TransformPoint(local, world);
            minCorner = Float3{Min(minCorner.x, p.x), Min(minCorner.y, p.y), Min(minCorner.z, p.z)};
            maxCorner = Float3{Max(maxCorner.x, p.x), Max(maxCorner.y, p.y), Max(maxCorner.z, p.z)};
        }
        const f32 radius = 0.5f * Length(maxCorner - minCorner);
        const f32 coverage =
            render::LodCoverageFor(*ctx.viewCamera, center, radius, mc->lodBias);
        const u32 maxLod = mesh->lodCount - 1;
        const u32 level =
            (mc->forceLod >= 0)
                ? ((static_cast<u32>(mc->forceLod) < maxLod) ? static_cast<u32>(mc->forceLod)
                                                             : maxLod)
                : render::PickLodLevel(*mesh, coverage);
        static const Color kLevelColors[] = {
            Color{0.3f, 0.9f, 0.3f, 1.0f}, // 0 = green (finest)
            Color{0.95f, 0.9f, 0.2f, 1.0f}, // 1 = yellow
            Color{1.0f, 0.6f, 0.15f, 1.0f}, // 2 = orange
            Color{1.0f, 0.25f, 0.2f, 1.0f}, // 3+ = red
        };
        const Color color = kLevelColors[(level < 3u) ? level : 3u];
        ctx.debug->DrawTransformedBox(mesh->bounds.min, mesh->bounds.max, world, color);
    }
}

namespace editor
{
    namespace
    {
        const Color kIkChain{0.3f, 0.7f, 1.0f, 1.0f};
        const Color kIkTarget{0.2f, 0.9f, 0.3f, 1.0f};
        const Color kIkPole{0.8f, 0.4f, 1.0f, 1.0f};
        const Color kIkMissing{1.0f, 0.55f, 0.1f, 1.0f};

        // A chain of named bones where the bind pose stands, joint spheres and links; a name the
        // skeleton lacks breaks the line there and is marked orange at the entity.
        void DrawBindChain(GizmoContext& ctx, scene::EntityHandle owner,
                           const engine::animation::IkAuthoringAnimator& animator, Span<const StringView> bones,
                           Float3* outLast = nullptr)
        {
            bool havePrevious = false;
            Float3 previous{};
            for (const StringView bone : bones)
            {
                Float3 at;
                if (!engine::animation::IkBindBoneWorld(*ctx.scene, animator, bone, at))
                {
                    ctx.debug->DrawWireSphere(ctx.scene->GetWorldPosition(owner), 0.08f, kIkMissing, 10, true);
                    havePrevious = false;
                    continue;
                }
                if (havePrevious)
                {
                    ctx.debug->DrawLine(previous, at, kIkChain, true);
                }
                ctx.debug->DrawWireSphere(at, 0.02f, kIkChain, 8, true);
                previous = at;
                havePrevious = true;
                if (outLast != nullptr)
                {
                    *outLast = at;
                }
            }
        }

        bool EntityAt(GizmoContext& ctx, const foundation::scene::EntityRef& ref, Float3& out)
        {
            if (ref.IsNil())
            {
                return false;
            }
            const scene::EntityHandle e = ctx.scene->FindEntity(ref.id);
            if (!ctx.scene->IsValid(e))
            {
                return false;
            }
            out = ctx.scene->GetWorldPosition(e);
            return true;
        }

        // While the scene runs the component draws its own solve; true when it did.
        bool DrawSolving(GizmoContext& ctx, const engine::animation::IkRuntime& runtime)
        {
            if (runtime.status != engine::animation::IkStatus::Solving || runtime.modifier.Get() == nullptr ||
                !runtime.modifier->solved)
            {
                return false;
            }
            engine::animation::DrawIk(*ctx.debug, runtime);
            return true;
        }
    }

    const TypeInfo* TwoBoneIkGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::animation::TwoBoneIkComponent>();
    }
    void TwoBoneIkGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx)
    {
        const auto* c = component.TryGet<engine::animation::TwoBoneIkComponent>();
        if (c == nullptr || DrawSolving(ctx, c->runtime))
        {
            return;
        }
        engine::animation::IkAuthoringAnimator animator;
        if (!engine::animation::FindIkAuthoringAnimator(*ctx.scene, owner, animator))
        {
            ctx.debug->DrawWireSphere(ctx.scene->GetWorldPosition(owner), 0.08f, kIkMissing, 10, true);
            return;
        }
        const StringView bones[] = {c->startBone.AsView(), c->midBone.AsView(), c->endBone.AsView()};
        DrawBindChain(ctx, owner, animator, bones);
        Float3 target;
        if (!EntityAt(ctx, c->target, target))
        {
            target = ctx.scene->GetWorldPosition(owner);
        }
        ctx.debug->DrawWireSphere(target, 0.05f, kIkTarget, 12, true);
        Float3 pole;
        Float3 mid;
        if (EntityAt(ctx, c->pole, pole) &&
            engine::animation::IkBindBoneWorld(*ctx.scene, animator, c->midBone.AsView(), mid))
        {
            ctx.debug->DrawLine(mid, pole, kIkPole, true);
        }
    }

    const TypeInfo* AimIkGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::animation::AimIkComponent>();
    }
    void AimIkGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx)
    {
        const auto* c = component.TryGet<engine::animation::AimIkComponent>();
        if (c == nullptr || DrawSolving(ctx, c->runtime))
        {
            return;
        }
        engine::animation::IkAuthoringAnimator animator;
        if (!engine::animation::FindIkAuthoringAnimator(*ctx.scene, owner, animator))
        {
            ctx.debug->DrawWireSphere(ctx.scene->GetWorldPosition(owner), 0.08f, kIkMissing, 10, true);
            return;
        }
        StringView bones[foundation::animation::kMaxAimBones];
        usize count = 0;
        for (const engine::animation::AimIkBone& b : c->bones)
        {
            if (count < foundation::animation::kMaxAimBones)
            {
                bones[count++] = b.bone.AsView();
            }
        }
        Float3 last{};
        DrawBindChain(ctx, owner, animator, Span<const StringView>{bones, count}, &last);
        Float3 target;
        if (!EntityAt(ctx, c->target, target))
        {
            target = ctx.scene->GetWorldPosition(owner);
        }
        ctx.debug->DrawWireSphere(target, 0.05f, kIkTarget, 12, true);
        if (count > 0)
        {
            ctx.debug->DrawLine(last, target, kIkTarget, true);
        }
        Float3 up;
        if (count > 0 && EntityAt(ctx, c->up, up))
        {
            ctx.debug->DrawLine(last, up, kIkPole, true);
        }
    }

    const TypeInfo* FootIkGizmoRenderer::ComponentType() const
    {
        return &TypeOf<engine::animation::FootIkComponent>();
    }
    void FootIkGizmoRenderer::Draw(const Instance& component, scene::EntityHandle owner, GizmoContext& ctx)
    {
        const auto* c = component.TryGet<engine::animation::FootIkComponent>();
        if (c == nullptr || DrawSolving(ctx, c->runtime))
        {
            return;
        }
        engine::animation::IkAuthoringAnimator animator;
        if (!engine::animation::FindIkAuthoringAnimator(*ctx.scene, owner, animator))
        {
            ctx.debug->DrawWireSphere(ctx.scene->GetWorldPosition(owner), 0.08f, kIkMissing, 10, true);
            return;
        }
        // Each leg, and the reach of its ground probe (above and below the foot, along the
        // model's up).
        const Float3 up = Normalized(TransformDirection(Float3{0, 1, 0},
                                                        ctx.scene->GetWorldMatrix(animator.modelEntity)));
        for (const engine::animation::FootIkLegBones& leg : c->legs)
        {
            const StringView bones[] = {leg.startBone.AsView(), leg.midBone.AsView(), leg.endBone.AsView()};
            Float3 foot{};
            DrawBindChain(ctx, owner, animator, bones, &foot);
            if (engine::animation::IkBindBoneWorld(*ctx.scene, animator, leg.endBone.AsView(), foot))
            {
                ctx.debug->DrawLine(foot + up * c->rayUp, foot - up * c->rayDown, kIkTarget, true);
            }
        }
    }
}
