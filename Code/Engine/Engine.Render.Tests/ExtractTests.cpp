// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The scene-to-render extraction bridge: spawn a camera and mesh entities in a scene and
// verify ExtractSceneInto snapshots the per-mesh world matrices, mesh and material into an
// ExtractedScene (the data the scene-agnostic renderer consumes), and ExtractPrimaryCamera
// reads the camera view/projection.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs; // the data mount the subsystem reads engine data through
import foundation.scene;
import foundation.geometry;
import foundation.materials;
import foundation.render;           // ExtractedScene, MeshRenderData, ViewCamera (scene-agnostic)
import engine.render; // components, ExtractSceneInto, ExtractPrimaryCamera
import foundation.scene.resource;   // SerializeScene (post-process settings round-trip)
import foundation.resource;
import foundation.rhi;
import foundation.rhi.null; // NullDevice (headless RenderSubsystem for the DebugView keying test)
import foundation.texture.resource; // texture::Texture (the sky-texture product)
import foundation.xml;               // XmlDocument (a member's record)
import foundation.xml.serialization; // XmlSerializer

using namespace foundation::core;
using namespace engine::render;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace scene = foundation::scene;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;

namespace
{
    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-3f; }
}

TEST_CASE("ExtractSceneInto builds the draw list; ExtractPrimaryCamera reads the camera")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    auto* cameras = scene.AddSystem<CameraComponentManager>();

    scene::EntityHandle camEntity = scene.CreateEntity(u8"camera");
    scene.SetLocalPosition(camEntity, Float3{0, 0, 5});
    CameraComponent& cam = cameras->Add(camEntity);
    cam.aspect = 1.0f;

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> material =
        materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();

    scene::EntityHandle a = scene.CreateEntity(u8"a");
    scene.SetLocalPosition(a, Float3{-2, 0, 0});
    {
        MeshComponent& m = meshes->Add(a);
        m.mesh = cube;
        m.SetMaterial(material);
        m.color = Color{0.2f, 0.4f, 0.8f, 1.0f};
    }

    scene::EntityHandle b = scene.CreateEntity(u8"b");
    scene.SetLocalPosition(b, Float3{3, 0, 0});
    {
        MeshComponent& m = meshes->Add(b);
        m.mesh = cube;
        m.SetMaterial(material);
    }

    scene.UpdateTransforms();

    ViewCamera vc;
    REQUIRE(ExtractPrimaryCamera(scene, vc));
    CHECK(Near(vc.view.m[3][2], -5.0f));            // view = inverse(camera world)
    CHECK_FALSE(Near(vc.projection.m[2][3], 0.0f)); // a real perspective projection
    // The projection takes the shape the view draws into when given one, the authored aspect
    // otherwise: x scale = y scale / aspect.
    const f32 authored = vc.projection.m[1][1] / vc.projection.m[0][0];
    ViewCamera wide;
    REQUIRE(ExtractPrimaryCamera(scene, wide, nullptr, 3.0f));
    CHECK(Near(wide.projection.m[1][1] / wide.projection.m[0][0], 3.0f)); // the view's aspect
    CHECK_FALSE(Near(authored, 3.0f));                                    // not the authored one
    // The pick names its camera, so the render can tell a view drawn from another camera (a cut).
    scene::EntityHandle picked = scene::EntityHandle::Invalid();
    REQUIRE(ExtractPrimaryCamera(scene, wide, nullptr, 0.0f, &picked));
    CHECK(picked == camEntity);

    ExtractedScene snapshot{DefaultAllocator()};
    ExtractSceneInto(scene, snapshot);
    REQUIRE(snapshot.Size() == 2);

    f32 sumX = 0.0f;
    bool sawBlue = false;
    for (RenderData* rd : snapshot.Items())
    {
        const auto* m = static_cast<const MeshRenderData*>(rd);
        CHECK(m->category == RenderCategories::Opaque); // opaque material, opaque category
        CHECK(m->mesh == cube.Get());
        CHECK(m->material == material.Get());
        CHECK(m->entityId != 0); // tagged with a packed entity handle
        sumX += m->world.m[3][0];
        if (Near(m->color.b, SrgbToLinear(0.8f)))
        {
            sawBlue = true;
        } // per-instance color carried through, decoded to linear
    }
    CHECK(Near(sumX, 1.0f)); // -2 + 3
    CHECK(sawBlue);
}

TEST_CASE("ExtractSceneInto skips invisible + mesh-less components; no primary camera reported")
{
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    auto* cameras = scene.AddSystem<CameraComponentManager>();

    RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Quad(DefaultAllocator());

    scene::EntityHandle visible = scene.CreateEntity();
    {
        MeshComponent& m = meshes->Add(visible);
        m.mesh = mesh;
    }

    scene::EntityHandle hidden = scene.CreateEntity();
    {
        MeshComponent& m = meshes->Add(hidden);
        m.mesh = mesh;
        m.visible = false;
    }

    meshes->Add(scene.CreateEntity()); // no mesh assigned

    scene::EntityHandle cam2 = scene.CreateEntity();
    {
        CameraComponent& c = cameras->Add(cam2);
        c.primary = false;
    }

    scene.UpdateTransforms();

    ViewCamera vc;
    CHECK_FALSE(ExtractPrimaryCamera(scene, vc)); // no primary camera

    ExtractedScene snapshot{DefaultAllocator()};
    ExtractSceneInto(scene, snapshot);
    REQUIRE(snapshot.Size() == 1); // only the visible, meshed one
}

TEST_CASE("ExtractSceneInto on a scene without render managers yields an empty snapshot")
{
    scene::Scene scene{DefaultAllocator()};
    scene.CreateEntity();
    scene.UpdateTransforms();

    ViewCamera vc;
    CHECK_FALSE(ExtractPrimaryCamera(scene, vc));

    ExtractedScene snapshot{DefaultAllocator()};
    ExtractSceneInto(scene, snapshot);
    CHECK(snapshot.Size() == 0);
}

namespace
{
    // Builds a scene of `n` quad meshes at world x = 0..n-1; returns the mesh and material alive.
    void BuildBigScene(scene::Scene& scene, int n, RefPtr<geometry::StaticMesh>& mesh,
                       RefPtr<materials::Material>& material)
    {
        auto* meshes = scene.AddSystem<MeshComponentManager>();
        mesh = geometry::Primitives::Quad(DefaultAllocator());
        material = materials::MaterialBuilder(u8"lit").Shader(u8"forward").Build();
        for (int i = 0; i < n; ++i)
        {
            scene::EntityHandle e = scene.CreateEntity();
            scene.SetLocalPosition(e, Float3{static_cast<f32>(i), 0, 0});
            MeshComponent& m = meshes->Add(e);
            m.mesh = mesh;
            m.SetMaterial(material);
        }
        scene.UpdateTransforms();
    }
    // The world-x sum catches drops and duplicates: each entity contributes its index exactly once.
    f64 SumWorldX(const ExtractedScene& s)
    {
        f64 sum = 0;
        for (RenderData* rd : s.Items())
        {
            sum += static_cast<MeshRenderData*>(rd)->world.m[3][0];
        }
        return sum;
    }
}

TEST_CASE("ExtractSceneInto (parallel) extracts every renderable exactly once")
{
    InitGlobalJobSystem(4);
    {
        constexpr int N = 2000; // > kParallelExtractThreshold
        scene::Scene scene{DefaultAllocator()};
        RefPtr<geometry::StaticMesh> mesh;
        RefPtr<materials::Material> material;
        BuildBigScene(scene, N, mesh, material);

        RenderContext ctx{DefaultAllocator()};
        ctx.BeginFrame(GlobalJobs().SlotCount());
        ExtractedScene out{DefaultAllocator()};
        ExtractSceneInto(scene, out, ctx); // takes the parallel path

        REQUIRE(out.Size() == static_cast<usize>(N)); // no drops, no duplicates
        CHECK(SumWorldX(out) == static_cast<f64>(N) * (N - 1) / 2.0);
    }
    ShutdownGlobalJobSystem();
}

TEST_CASE("ExtractSceneInto (ctx) falls back to serial with no job system")
{
    REQUIRE_FALSE(HasGlobalJobSystem()); // none started in this test binary
    scene::Scene scene{DefaultAllocator()};
    RefPtr<geometry::StaticMesh> mesh;
    RefPtr<materials::Material> material;
    BuildBigScene(scene, 50, mesh, material);

    RenderContext ctx{DefaultAllocator()};
    ctx.BeginFrame(1);
    ExtractedScene out{DefaultAllocator()};
    ExtractSceneInto(scene, out, ctx);

    REQUIRE(out.Size() == 50u);
    CHECK(SumWorldX(out) == static_cast<f64>(50) * 49 / 2.0);
}

TEST_CASE("ExtractSceneInto maps a transparent material to the Transparent category")
{
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();

    RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Quad(DefaultAllocator());
    RefPtr<materials::Material> glass =
        materials::MaterialBuilder(u8"glass").Shader(u8"forward").Transparent().Build();

    scene::EntityHandle e = scene.CreateEntity();
    {
        MeshComponent& m = meshes->Add(e);
        m.mesh = mesh;
        m.SetMaterial(glass);
    }
    scene.UpdateTransforms();

    ExtractedScene snapshot{DefaultAllocator()};
    ExtractSceneInto(scene, snapshot);
    REQUIRE(snapshot.Size() == 1);
    const auto* md = static_cast<const MeshRenderData*>(snapshot.Items()[0]);
    CHECK(md->category == RenderCategories::Transparent);
}

TEST_CASE("ExtractSceneInto splits a mesh whose slots draw in different categories, one item per category")
{
    // A storefront pane: its frame opaque in slot 0, its glass blended in slot 1. One item would draw
    // the glass in the opaque pass (and its depth in the prepass), hiding the store behind it.
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Quad(DefaultAllocator());
    RefPtr<materials::Material> frame = materials::MaterialBuilder(u8"frame").Shader(u8"forward").Build();
    RefPtr<materials::Material> trim = materials::MaterialBuilder(u8"trim").Shader(u8"forward").Build();
    RefPtr<materials::Material> glass =
        materials::MaterialBuilder(u8"glass").Shader(u8"forward").Transparent().Build();
    Array<RefPtr<materials::Material>> pane;
    pane.PushBack(frame);
    pane.PushBack(glass);
    pane.PushBack(trim);
    Array<RefPtr<materials::Material>> solid;
    solid.PushBack(frame);
    solid.PushBack(trim);
    meshes->Add(scene.CreateEntity(u8"pane")).mesh = mesh;
    meshes->Edit(scene.FindEntityByName(u8"pane"))->SetMaterials(pane);
    meshes->Add(scene.CreateEntity(u8"wall")).mesh = mesh;
    meshes->Edit(scene.FindEntityByName(u8"wall"))->SetMaterials(solid);
    scene.UpdateTransforms();

    for (int pass = 0; pass < 2; ++pass)
    {
        ExtractedScene snapshot{DefaultAllocator()};
        RenderContext ctx{DefaultAllocator()};
        if (pass == 0)
            ExtractSceneInto(scene, snapshot);
        else
        {
            ctx.BeginFrame(1);
            ExtractSceneInto(scene, snapshot, ctx); // the context's path splits alike
        }
        REQUIRE(snapshot.Size() == 3u); // the pane twice (opaque, transparent), the wall once
        u32 paneOpaque = 0, paneGlass = 0, wall = 0;
        for (RenderData* rd : snapshot.Items())
        {
            const auto* m = static_cast<const MeshRenderData*>(rd);
            if (m->submeshMaterialCount == 3)
            {
                CHECK(m->categorySlots);
                CHECK(m->material == frame.Get());
                paneOpaque += m->category == RenderCategories::Opaque ? 1u : 0u;
                paneGlass += m->category == RenderCategories::Transparent ? 1u : 0u;
            }
            else
            {
                CHECK_FALSE(m->categorySlots); // every slot opaque: one item, as before
                CHECK(m->category == RenderCategories::Opaque);
                ++wall;
            }
        }
        CHECK(paneOpaque == 1u);
        CHECK(paneGlass == 1u);
        CHECK(wall == 1u);
    }
}

TEST_CASE("ExtractSceneInto carries a mesh's fade, clamped, and draws a faded opaque mesh Masked")
{
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();

    RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Quad(DefaultAllocator());
    RefPtr<materials::Material> plaster =
        materials::MaterialBuilder(u8"plaster").Shader(u8"forward").Build();
    RefPtr<materials::Material> glass =
        materials::MaterialBuilder(u8"glass").Shader(u8"forward").Transparent().Build();

    // Solid, half faded, over-faded (clamps to 1), and a faded transparent one (stays Transparent).
    const f32 fades[] = {0.0f, 0.5f, 3.0f, 0.5f};
    for (u32 i = 0; i < 4; ++i)
    {
        MeshComponent& m = meshes->Add(scene.CreateEntity());
        m.mesh = mesh;
        m.SetMaterial(i == 3 ? glass : plaster);
        m.fade = fades[i];
    }
    scene.UpdateTransforms();

    ExtractedScene snapshot{DefaultAllocator()};
    ExtractSceneInto(scene, snapshot);
    REQUIRE(snapshot.Size() == 4);
    u32 solid = 0, half = 0, gone = 0, glassy = 0;
    for (usize i = 0; i < snapshot.Size(); ++i)
    {
        const auto* md = static_cast<const MeshRenderData*>(snapshot.Items()[i]);
        if (md->category == RenderCategories::Transparent)
        {
            glassy += Near(md->fade, 0.5f) ? 1u : 0u;
        }
        else if (md->fade == 0.0f)
        {
            // Solid: the depth prepass draws it.
            solid += md->category == RenderCategories::Opaque ? 1u : 0u;
        }
        else if (Near(md->fade, 0.5f))
        {
            // Faded: out of the prepass, whose depth would hide what shows through it.
            half += md->category == RenderCategories::Masked ? 1u : 0u;
        }
        else if (Near(md->fade, 1.0f))
        {
            gone += md->category == RenderCategories::Masked ? 1u : 0u;
        }
    }
    CHECK(solid == 1u);
    CHECK(half == 1u);
    CHECK(gone == 1u);
    CHECK(glassy == 1u);
}

namespace
{
    // Poses one mesh with fixed palettes, as an animator would.
    class FixedPose final : public scene::SceneSystem, public scene::ISkinningPaletteSource
    {
    public:
        scene::EntityHandle mesh = scene::EntityHandle::Invalid();
        const Float4x4* current = nullptr;
        const Float4x4* previous = nullptr;
        [[nodiscard]] scene::ISkinningPaletteSource* AsSkinningPaletteSource() noexcept override { return this; }
        [[nodiscard]] u64 PosedVersion() const noexcept override
        {
            return (static_cast<u64>(mesh.index) << 33) ^ (static_cast<u64>(mesh.generation) << 1) ^
                   (current != nullptr ? 1u : 0u);
        }
        [[nodiscard]] bool SkinningPaletteOf(scene::EntityHandle entity, scene::SkinningPalette& out) override
        {
            if (entity != mesh)
                return false;
            out.current = current;
            out.previous = previous;
            out.boneCount = 1;
            return true;
        }
    };
}

TEST_CASE("extract: a skinned mesh culls by its pose, not its bind pose")
{
    // A character walked fifty metres from its bind pose by its root joint: culled by the bind-pose
    // box, it vanished whenever that box left the view, and drew when it was out of it.
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    RefPtr<geometry::StaticMesh> quad = geometry::Primitives::Quad(DefaultAllocator());
    RefPtr<geometry::SkinnedMesh> mesh = MakeRef<geometry::SkinnedMesh>(DefaultAllocator());
    mesh->vertices = quad->vertices;
    mesh->skinning.Resize(mesh->vertices.Size()); // every vertex on joint 0
    mesh->CalculateBounds();
    mesh->CalculateJointBounds();
    const Float4x4 pose[1] = {Float4x4::Translation(Float3{50.0f, 0.0f, 0.0f})};
    const scene::EntityHandle e = scene.CreateEntity();
    MeshComponent& m = meshes->Add(e);
    m.mesh = mesh;
    m.SetMaterial(materials::MaterialBuilder(u8"skin").Shader(u8"forward").Build());
    FixedPose* posing = scene.AddSystem<FixedPose>();
    posing->mesh = e;
    posing->current = pose;
    posing->previous = pose;
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractSceneInto(scene, out);
    REQUIRE(out.Size() == 1);
    const auto* md = static_cast<const MeshRenderData*>(out.Items()[0]);
    CHECK(md->worldCenter.x == doctest::Approx(50.0f));
    CHECK(md->worldRadius == doctest::Approx(Length(mesh->bounds.Extents())));

    // Without an animator it draws, and culls, as bound.
    posing->mesh = scene::EntityHandle::Invalid();
    ExtractedScene still{DefaultAllocator()};
    ExtractSceneInto(scene, still);
    REQUIRE(still.Size() == 1);
    CHECK(static_cast<const MeshRenderData*>(still.Items()[0])->worldCenter.x == doctest::Approx(mesh->bounds.Center().x));
}

TEST_CASE("extract: a skinned mesh in a scene that is not simulating reports no motion")
{
    // The animator's last two poses stay a step apart while nothing advances them; drawn as
    // motion, they would make TAA drop its history on a paused character.
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Quad(DefaultAllocator());
    const Float4x4 pose[1] = {Float4x4::Translation(Float3{0.1f, 0.0f, 0.0f})};
    const Float4x4 lastPose[1] = {Float4x4::Identity()};
    const scene::EntityHandle e = scene.CreateEntity();
    MeshComponent& m = meshes->Add(e);
    m.mesh = mesh;
    m.SetMaterial(materials::MaterialBuilder(u8"skin").Shader(u8"forward").Build());
    FixedPose* posing = scene.AddSystem<FixedPose>();
    posing->mesh = e;
    posing->current = pose;
    posing->previous = lastPose;
    scene.UpdateTransforms();

    ExtractedScene running{DefaultAllocator()};
    ExtractSceneInto(scene, running);
    REQUIRE(running.Size() == 1);
    CHECK(static_cast<const MeshRenderData*>(running.Items()[0])->prevBoneMatrices == lastPose);

    scene.SetSimulationEnabled(false);
    ExtractedScene paused{DefaultAllocator()};
    ExtractSceneInto(scene, paused);
    REQUIRE(paused.Size() == 1);
    const auto* md = static_cast<const MeshRenderData*>(paused.Items()[0]);
    CHECK(md->boneMatrices == pose);         // still drawn in its pose
    CHECK(md->prevBoneMatrices == nullptr);  // and that pose as last frame's: no motion
}

TEST_CASE("instanced-mesh: seeded identity instance + entity-relative composition")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* mgr = scene.AddSystem<InstancedMeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);

    // A fresh component is seeded with one identity instance (editor workflow: assign a mesh,
    // see it render at the entity), and instances compose with the entity's world transform.
    scene::EntityHandle e = scene.CreateEntity(u8"scatter");
    scene.SetLocalPosition(e, Float3{5, 0, 0});
    InstancedMeshComponent& c = mgr->Add(e);
    REQUIRE(c.Count() == 1u);
    c.mesh = cube;
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, out);
    REQUIRE(out.Items().Size() == 1u);
    const auto* rd = static_cast<const MultiMeshRenderData*>(out.Items()[0]);
    REQUIRE(rd->instanceCount == 1u);
    CHECK(Near(rd->transforms[0].m[3][0], 5.0f)); // identity instance * entity world
    CHECK(Near(rd->worldCenter.x, 5.0f));
    const u32 firstVersion = rd->version;

    // Moving the entity moves the set: the composed transforms change and the renderer's upload
    // key (version) bumps even though the authored set didn't change.
    scene.SetLocalPosition(e, Float3{5, 7, 0});
    scene.UpdateTransforms();
    ExtractedScene out2{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, out2);
    const auto* rd2 = static_cast<const MultiMeshRenderData*>(out2.Items()[0]);
    CHECK(Near(rd2->transforms[0].m[3][1], 7.0f));
    CHECK(rd2->version != firstVersion);

    // Unmoved and unchanged: no recompose, same version (static sets stay zero-cost).
    ExtractedScene out3{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, out3);
    const auto* rd3 = static_cast<const MultiMeshRenderData*>(out3.Items()[0]);
    CHECK(rd3->version == rd2->version);

    // Authored instances are entity-relative: replace the seed with two local offsets.
    const Float4x4 xf[2] = {Float4x4::Translation(Float3{1, 0, 0}),
                            Float4x4::Translation(Float3{-1, 0, 0})};
    c.SetInstances(Span<const Float4x4>{xf, 2});
    ExtractedScene out4{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, out4);
    const auto* rd4 = static_cast<const MultiMeshRenderData*>(out4.Items()[0]);
    REQUIRE(rd4->instanceCount == 2u);
    CHECK(Near(rd4->transforms[0].m[3][0], 6.0f)); // 1 + entity x=5
    CHECK(Near(rd4->transforms[1].m[3][0], 4.0f)); // -1 + entity x=5
}

TEST_CASE("instanced-mesh: a set read in place (an undo, a reload) draws what it was read as")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* mgr = scene.AddSystem<InstancedMeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const scene::EntityHandle e = scene.CreateEntity(u8"scatter");
    InstancedMeshComponent& c = mgr->Add(e);
    c.mesh = cube;
    scene.UpdateTransforms();
    const auto drawn = [&]()
    {
        ExtractedScene out{DefaultAllocator()};
        ExtractInstancedMeshesInto(scene, out);
        REQUIRE(out.Items().Size() == 1u);
        const auto* rd = static_cast<const MultiMeshRenderData*>(out.Items()[0]);
        Array<f32> xs;
        for (u32 i = 0; i < rd->instanceCount; ++i)
            xs.PushBack(rd->transforms[i].m[3][0]);
        return xs;
    };
    REQUIRE(drawn().Size() == 1u); // composed once, at one instance
    const auto readInto = [&](Span<const Float4x4> instances)
    {
        InstancedMeshComponent saved;
        saved.SetInstances(instances);
        MemoryStream stream;
        {
            BinarySerializer write(stream, SerializeMode::Write);
            Serialize(write, saved);
        }
        (void)stream.Seek(0, SeekOrigin::Begin);
        BinarySerializer read(stream, SerializeMode::Read);
        Serialize(read, c); // over the live set, as an undo restores it
    };
    const Float4x4 three[3] = {Float4x4::Translation(Float3{1, 0, 0}), Float4x4::Translation(Float3{2, 0, 0}),
                               Float4x4::Translation(Float3{3, 0, 0})};
    readInto(Span<const Float4x4>{three, 3});
    Array<f32> xs = drawn();
    REQUIRE(xs.Size() == 3u);
    CHECK(Near(xs[2], 3.0f)); // composed again: nothing read past the old one-instance cache
    const Float4x4 moved[3] = {Float4x4::Translation(Float3{7, 0, 0}), Float4x4::Translation(Float3{8, 0, 0}),
                               Float4x4::Translation(Float3{9, 0, 0})};
    readInto(Span<const Float4x4>{moved, 3}); // same size, new places
    xs = drawn();
    REQUIRE(xs.Size() == 3u);
    CHECK(Near(xs[0], 7.0f));
}

TEST_CASE("instanced-mesh: members draw after the authored instances, where they are, on their clips")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* mgr = scene.AddSystem<InstancedMeshComponentManager>();
    auto* members = scene.AddSystem<InstanceMemberComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);

    // A crowd: the set's own entity at x = 5 with one authored instance on clip 1, and two guests
    // moved as entities, on clips 2 and 3.
    const scene::EntityHandle crowd = scene.CreateEntity(u8"Guests");
    scene.SetLocalPosition(crowd, Float3{5, 0, 0});
    InstancedMeshComponent& set = mgr->Add(crowd);
    set.mesh = cube;
    set.instanceClips.PushBack(1);
    auto guest = [&](StringView name, Float3 at, u32 clip)
    {
        const scene::EntityHandle e = scene.CreateEntity(name);
        scene.SetLocalPosition(e, at);
        InstanceMemberComponent& m = members->Add(e);
        m.instancedMesh = scene.GetEntityId(crowd);
        m.clip = clip;
        return e;
    };
    const scene::EntityHandle a = guest(u8"A", Float3{10, 0, 0}, 2);
    const scene::EntityHandle b = guest(u8"B", Float3{0, 0, 20}, 3);
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, out);
    REQUIRE(out.Items().Size() == 1u);
    const auto* rd = static_cast<const MultiMeshRenderData*>(out.Items()[0]);
    REQUIRE(rd->instanceCount == 3u);
    CHECK(Near(rd->transforms[0].m[3][0], 5.0f));  // the authored instance, entity-relative
    CHECK(Near(rd->transforms[1].m[3][0], 10.0f)); // A at its own world position
    CHECK(Near(rd->transforms[2].m[3][2], 20.0f)); // B
    REQUIRE(rd->instanceClips != nullptr);
    CHECK(rd->instanceClips[0] == 1u);
    CHECK(rd->instanceClips[1] == 2u);
    CHECK(rd->instanceClips[2] == 3u);
    const u32 firstVersion = rd->version;

    // A member moves: its instance follows on the next extract (a new upload).
    scene.SetLocalPosition(a, Float3{12, 0, 0});
    scene.UpdateTransforms();
    ExtractedScene moved{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, moved);
    const auto* rd2 = static_cast<const MultiMeshRenderData*>(moved.Items()[0]);
    CHECK(Near(rd2->transforms[1].m[3][0], 12.0f));
    CHECK(rd2->version != firstVersion);

    // An inactive member, or one naming no instanced mesh, is not drawn.
    scene.SetActive(b, false);
    const scene::EntityHandle stray = scene.CreateEntity(u8"Stray");
    members->Add(stray).instancedMesh = Guid{9, 9};
    ExtractedScene fewer{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, fewer);
    CHECK(static_cast<const MultiMeshRenderData*>(fewer.Items()[0])->instanceCount == 2u);

    // With no authored instances the set draws its members alone.
    set.SetInstances(Span<const Float4x4>{});
    set.instanceClips.Clear();
    ExtractedScene only{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, only);
    REQUIRE(only.Items().Size() == 1u);
    const auto* rd3 = static_cast<const MultiMeshRenderData*>(only.Items()[0]);
    REQUIRE(rd3->instanceCount == 1u);
    CHECK(Near(rd3->transforms[0].m[3][0], 12.0f));
    CHECK(rd3->instanceClips[0] == 2u);
    // Members are drawn, never authored: the set's own list stays empty for a save.
    CHECK(set.instances.IsEmpty());
}

// A member's tint: its instance's colour (decoded to linear), times the set's colour when the set
// authors no tints; untinted members leave the set drawing with its one shared colour.
TEST_CASE("instanced-mesh: a member draws with its own tint, times the set's colour")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* mgr = scene.AddSystem<InstancedMeshComponentManager>();
    auto* members = scene.AddSystem<InstanceMemberComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const scene::EntityHandle crowd = scene.CreateEntity(u8"Guests");
    InstancedMeshComponent& set = mgr->Add(crowd);
    set.mesh = cube;
    set.color = Color{0.5f, 1.0f, 1.0f, 1.0f};
    const Float4x4 authored[1] = {Float4x4::Identity()};
    set.SetInstances(Span<const Float4x4>{authored, 1});
    const scene::EntityHandle a = scene.CreateEntity(u8"A");
    members->Add(a).instancedMesh = scene.GetEntityId(crowd);
    const scene::EntityHandle b = scene.CreateEntity(u8"B");
    members->Add(b).instancedMesh = scene.GetEntityId(crowd);
    scene.UpdateTransforms();
    const auto extract = [&](ExtractedScene& out)
    {
        ExtractInstancedMeshesInto(scene, out);
        REQUIRE(out.Items().Size() == 1u);
        return static_cast<const MultiMeshRenderData*>(out.Items()[0]);
    };

    // Untinted: one shared colour, no per-instance list.
    ExtractedScene plain{DefaultAllocator()};
    CHECK(extract(plain)->tints == nullptr);

    // B glows red: every instance gets a tint, the authored one and A the set's colour, B its red
    // times it.
    members->Edit(b)->tint = Color{1.0f, 0.0f, 0.0f, 1.0f};
    ExtractedScene glowing{DefaultAllocator()};
    const MultiMeshRenderData* rd = extract(glowing);
    REQUIRE(rd->instanceCount == 3u);
    REQUIRE(rd->tints != nullptr);
    const Color shared = ToLinear(set.color);
    CHECK(NearlyEqual(rd->tints[0], shared, 1.0e-4f));
    CHECK(NearlyEqual(rd->tints[1], shared, 1.0e-4f));
    CHECK(NearlyEqual(rd->tints[2], Color{shared.r, 0.0f, 0.0f, 1.0f}, 1.0e-4f));

    // With authored tints the set's colour steps aside: B is its own red, decoded.
    set.tints.PushBack(Color{0.0f, 0.0f, 1.0f, 1.0f});
    ++set.version;
    members->Edit(b)->tint = Color{0.5f, 0.0f, 0.0f, 1.0f};
    ExtractedScene authoredTints{DefaultAllocator()};
    rd = extract(authoredTints);
    REQUIRE(rd->tints != nullptr);
    CHECK(NearlyEqual(rd->tints[0], Color{0.0f, 0.0f, 1.0f, 1.0f}, 1.0e-4f));
    CHECK(NearlyEqual(rd->tints[1], Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0e-4f));
    CHECK(NearlyEqual(rd->tints[2], ToLinear(Color{0.5f, 0.0f, 0.0f, 1.0f}), 1.0e-4f));
}

TEST_CASE("instanced-mesh: a member's tint is saved and read back")
{
    RegisterRenderComponentReflection();
    CHECK(TypeOf<InstanceMemberComponent>().dataVersion == 1u); // v1: tint
    String text;
    {
        foundation::xml::XmlSerializer writer(DefaultAllocator());
        InstanceMemberComponent member;
        member.clip = 2;
        member.tint = Color{1.0f, 0.5f, 0.25f, 0.4f};
        Serialize(writer, member);
        writer.GetOutput(text);
    }
    foundation::xml::XmlDocument doc(DefaultAllocator());
    REQUIRE(doc.Parse(text.AsView()) == foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(doc);
    InstanceMemberComponent back;
    Serialize(reader, back);
    CHECK(reader.IsOk());
    CHECK(back.clip == 2u);
    CHECK(NearlyEqual(back.tint, Color{1.0f, 0.5f, 0.25f, 0.4f}, 1.0e-6f));
}

TEST_CASE("extract: authored (sRGB) colours reach render data decoded to linear")
{
    // What is entered is what is seen: every authored colour is sRGB, like an sRGB image, and
    // the renderer works in linear. Extraction is where the one decode happens.
    const Color authored{0.5f, 0.25f, 0.75f, 0.5f};
    const Color linear = ToLinear(authored);
    const auto same = [](Color a, Color b) { return NearlyEqual(a, b, 1.0e-4f); };
    const auto same3 = [](Float3 a, Color b)
    { return Near(a.x, b.r) && Near(a.y, b.g) && Near(a.z, b.b); };

    scene::Scene scene(DefaultAllocator(), u8"colours");
    auto* sets = scene.AddSystem<InstancedMeshComponentManager>();
    auto* sprites = scene.AddSystem<SpriteComponentManager>();
    auto* decals = scene.AddSystem<DecalComponentManager>();
    auto* lights = scene.AddSystem<LightComponentManager>();
    auto* cameras = scene.AddSystem<CameraComponentManager>();
    auto* env = scene.AddSystem<EnvironmentSystem>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const rhi::TextureViewHandle fakeView{1, 1}; // extract only stores it

    InstancedMeshComponent& set = sets->Add(scene.CreateEntity(u8"set"));
    set.mesh = cube;
    set.color = authored;
    set.tints.PushBack(Color{0.5f, 0.5f, 0.5f, 1.0f});
    set.SetInstances(Span<const Float4x4>{&set.instances[0], 1});
    SpriteComponent& sprite = sprites->Add(scene.CreateEntity(u8"sprite"));
    sprite.texture = fakeView;
    sprite.tint = authored;
    DecalComponent& decal = decals->Add(scene.CreateEntity(u8"decal"));
    decal.texture = fakeView;
    decal.color = authored;
    LightComponent& light = lights->Add(scene.CreateEntity(u8"light"));
    light.color = authored;
    CameraComponent& cam = cameras->Add(scene.CreateEntity(u8"camera"));
    cam.clearColor = authored;
    EnvironmentSettings& e = env->Environment();
    e.ambientColor = authored;
    e.ambientIntensity = 1.0f;
    e.skyHorizon = authored;
    e.skyZenith = authored;
    e.skyGround = authored;
    scene.UpdateTransforms();

    // A separate scene for the plain mesh: ExtractSceneInto gathers several kinds of item.
    scene::Scene meshScene(DefaultAllocator(), u8"mesh");
    MeshComponent& mesh = meshScene.AddSystem<MeshComponentManager>()->Add(
        meshScene.CreateEntity(u8"mesh"));
    mesh.mesh = cube;
    mesh.color = authored;
    meshScene.UpdateTransforms();
    ExtractedScene meshOut{DefaultAllocator()};
    ExtractSceneInto(meshScene, meshOut);
    REQUIRE(meshOut.Items().Size() == 1u);
    CHECK(same(static_cast<const MeshRenderData*>(meshOut.Items()[0])->color, linear));

    ExtractedScene setOut{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, setOut);
    REQUIRE(setOut.Items().Size() == 1u);
    const auto* setData = static_cast<const MultiMeshRenderData*>(setOut.Items()[0]);
    CHECK(same(setData->color, linear));
    REQUIRE(setData->tints != nullptr);
    CHECK(Near(setData->tints[0].r, SrgbToLinear(0.5f))); // per-instance tints too
    CHECK(Near(set.tints[0].r, 0.5f));                    // the authored array is untouched

    ExtractedScene spriteOut{DefaultAllocator()};
    ExtractSpritesInto(scene, spriteOut, /*rendererId*/ 1);
    REQUIRE(spriteOut.Items().Size() == 1u);
    CHECK(same(static_cast<const SpriteRenderData*>(spriteOut.Items()[0])->tint, linear));

    ExtractedScene rest{DefaultAllocator()};
    ExtractDecalsInto(scene, rest);
    ExtractLightsInto(scene, rest);
    ExtractEnvironmentInto(scene, rest);
    REQUIRE(rest.Decals().Size() == 1u);
    CHECK(same(rest.Decals()[0].color, linear));
    REQUIRE(rest.Lights().Size() == 1u);
    CHECK(same3(rest.Lights()[0].color, linear));
    CHECK(same3(rest.Ambient(), linear));
    CHECK(same3(rest.Sky().horizon, linear));
    CHECK(same3(rest.Sky().zenith, linear));
    CHECK(same3(rest.Sky().ground, linear));

    ViewCamera vc;
    Color clear;
    REQUIRE(ExtractPrimaryCamera(scene, vc, &clear));
    CHECK(same(clear, linear));
}

TEST_CASE("ExtractEnvironmentInto carries the sky texture product (uid identity, cube flag)")
{
    foundation::scene::Scene scene(DefaultAllocator(), u8"s");
    auto* env = scene.AddSystem<engine::render::EnvironmentSystem>();
    env->Environment().skyMode = foundation::render::SkyMode::Cubemap;

    // A cube-shaped product (no GPU objects needed: identity and shape are what extraction reads).
    RefPtr<foundation::texture::Texture> sky =
        MakeRef<foundation::texture::Texture>(DefaultAllocator());
    sky->Adopt({}, {}, {}, {}, 64, 64, rhi::TextureFormat::RGBA8Unorm,
               /*isCube*/ true);
    env->Environment().skyTexture =
        sky.Get(); // direct override (the picker and serialized path bind by guid)

    // The IBL lighting dimmers ride the snapshot (default 1: full physical strength).
    env->Environment().iblDiffuseIntensity = 0.4f;
    env->Environment().iblSpecularIntensity = 0.7f;

    foundation::render::ExtractedScene out{DefaultAllocator()};
    engine::render::ExtractEnvironmentInto(scene, out);
    CHECK(out.Sky().mode == foundation::render::SkyMode::Cubemap);
    CHECK(out.Sky().textureUid == sky->Uid());
    CHECK(out.Sky().textureUid != 0u);
    CHECK(out.Sky().textureIsCube);
    CHECK(out.Sky().iblDiffuseIntensity == doctest::Approx(0.4f));
    CHECK(out.Sky().iblSpecularIntensity == doctest::Approx(0.7f));

    // No texture, no identity (the IBL keeps its programmatic or procedural source).
    env->Environment().skyTexture = foundation::resource::Ref<foundation::texture::Texture>{};
    foundation::render::ExtractedScene out2{DefaultAllocator()};
    engine::render::ExtractEnvironmentInto(scene, out2);
    CHECK(out2.Sky().textureUid == 0u);
}

TEST_CASE("extraction refreshes the material cache from the refs EVERY frame (late binds heal)")
{
    // Multi-materials that resolve after the first frame (a cook finishing in the background)
    // must not stay null: the cache is not a one-shot resolve-time snapshot. Extraction
    // re-reads the refs per frame.
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* meshes = scene.AddSystem<MeshComponentManager>();

    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> matA =
        materials::MaterialBuilder(u8"a").Shader(u8"forward").Build();
    RefPtr<materials::Material> matB =
        materials::MaterialBuilder(u8"b").Shader(u8"forward").Build();

    scene::EntityHandle e = scene.CreateEntity(u8"multi");
    MeshComponent& mc = meshes->Add(e);
    mc.mesh = cube;
    // Two slots: slot 0 resolved, slot 1 unresolved (a bare guid: the pre-cook state).
    mc.materials.PushBack(foundation::resource::Ref<materials::Material>(matA));
    foundation::resource::Ref<materials::Material> late;
    late.SetId(Guid{0x1, 0x2});
    mc.materials.PushBack(late);

    ExtractedScene first{DefaultAllocator()};
    ExtractSceneInto(scene, first);
    REQUIRE(first.Items().Size() == 1u);
    {
        const auto* rd = static_cast<const MeshRenderData*>(first.Items()[0]);
        CHECK(rd->material == matA.Get()); // slot 0 is the whole-mesh primary
        REQUIRE(rd->submeshMaterialCount == 2u);
        CHECK(rd->submeshMaterials[1].Get() == nullptr); // not cooked yet
    }

    // "The cook lands": the slot resolves (direct adopt stands in for the proxy binding).
    mc.materials[1].SetDirect(RefPtr<materials::Material>(matB.Get()));

    ExtractedScene second{DefaultAllocator()};
    ExtractSceneInto(scene, second);
    REQUIRE(second.Items().Size() == 1u);
    {
        const auto* rd = static_cast<const MeshRenderData*>(second.Items()[0]);
        CHECK(rd->submeshMaterials[1].Get() == matB.Get()); // healed: no reopen needed
    }

    // A single-entry list takes the whole-mesh path (no submesh routing), serving a
    // single-material setup through the same array.
    mc.materials.Resize(1);
    ExtractedScene third{DefaultAllocator()};
    ExtractSceneInto(scene, third);
    {
        const auto* rd = static_cast<const MeshRenderData*>(third.Items()[0]);
        CHECK(rd->material == matA.Get());
        CHECK(rd->submeshMaterialCount == 0u);
    }
}

TEST_CASE("instanced-mesh: a material list draws a part per slot, and late binds heal")
{
    // An instanced mesh of several parts (a guest's body, gown and mask) carries a material per
    // submesh slot, as a mesh does: slot 0 is the primary, several slots route per submesh, and
    // the view is refreshed from the refs every frame.
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* mgr = scene.AddSystem<InstancedMeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    RefPtr<materials::Material> matA = materials::MaterialBuilder(u8"a").Shader(u8"forward").Build();
    RefPtr<materials::Material> matB = materials::MaterialBuilder(u8"b").Shader(u8"forward").Build();

    InstancedMeshComponent& c = mgr->Add(scene.CreateEntity(u8"crowd"));
    c.mesh = cube;
    c.materials.PushBack(foundation::resource::Ref<materials::Material>(matA));
    foundation::resource::Ref<materials::Material> late;
    late.SetId(Guid{0x1, 0x2});
    c.materials.PushBack(late);
    scene.UpdateTransforms();

    ExtractedScene first{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, first);
    REQUIRE(first.Items().Size() == 1u);
    {
        const auto* rd = static_cast<const MultiMeshRenderData*>(first.Items()[0]);
        CHECK(rd->material == matA.Get());
        REQUIRE(rd->submeshMaterialCount == 2u);
        CHECK(rd->submeshMaterials[1].Get() == nullptr); // not cooked yet
    }

    c.materials[1].SetDirect(RefPtr<materials::Material>(matB.Get()));
    ExtractedScene second{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, second);
    CHECK(static_cast<const MultiMeshRenderData*>(second.Items()[0])->submeshMaterials[1].Get() == matB.Get());

    // One material covers the whole mesh: no submesh routing.
    c.SetMaterial(matB);
    ExtractedScene third{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, third);
    {
        const auto* rd = static_cast<const MultiMeshRenderData*>(third.Items()[0]);
        CHECK(rd->material == matB.Get());
        CHECK(rd->submeshMaterialCount == 0u);
    }
}

TEST_CASE("extract: postTonemap sprites land in the WorldUI category (authored colors)")
{
    scene::Scene scene{DefaultAllocator(), u8"world"};
    scene.AddSystem<SpriteComponentManager>();
    const scene::EntityHandle e = scene.CreateEntity(u8"panel");
    SpriteComponent& sprite = scene.GetSystem<SpriteComponentManager>()->Add(e);
    const rhi::TextureViewHandle fakeView{1, 1}; // extract only stores it
    sprite.texture = fakeView;
    sprite.postTonemap = true;
    sprite.orientation = SpriteOrientation::EntityOriented;
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractSpritesInto(scene, out, /*rendererId*/ 1);
    REQUIRE(out.Items().Size() == 1u);
    const auto* rd = static_cast<const SpriteRenderData*>(out.Items()[0]);
    CHECK(rd->category == RenderCategories::WorldUI);
    CHECK(rd->postTonemap);
    CHECK(Categories().Affinity(rd->category) == PassAffinity::PostTonemap);
    CHECK(Categories().Sort(rd->category) == SortMode::BackToFront);

    // The default path stays in Transparent.
    sprite.postTonemap = false;
    ExtractedScene plain{DefaultAllocator()};
    ExtractSpritesInto(scene, plain, 1);
    REQUIRE(plain.Items().Size() == 1u);
    CHECK(plain.Items()[0]->category == RenderCategories::Transparent);
}

TEST_CASE("PostProcessSettings: defaults match today's look, and round-trip through the scene")
{
    RegisterRenderComponentReflection();

    // The defaults match the RenderSubsystem's own values, so a default block changes nothing
    // visually.
    {
        PostProcessSystem sys;
        const PostProcessSettings& d = sys.Post();
        CHECK(d.exposureEV == 0.0f); // 2^0: a 1.0 multiplier
        CHECK(d.tonemapOperator == TonemapOperator::AgX);
        CHECK(d.bloomEnabled);
        CHECK(Near(d.bloomIntensity, 0.05f));
        CHECK(Near(d.bloomThreshold, 1.0f));
        CHECK(Near(d.bloomKnee, 0.6f));
        CHECK(d.aoMode == AoMode::Off);
        CHECK(Near(d.aoStrength, 0.6f));
        CHECK(d.ssrEnabled == false);
        CHECK(Near(d.taaBlendFactor, 0.97f));
        CHECK(Near(d.taaVarianceGamma, 1.25f));
    }

    // Reflected for the auto-generated inspector section: the type resolves with every property.
    const TypeInfo& ti = TypeOf<PostProcessSettings>();
    CHECK(PropertyCount(ti) >= 15u); // exposure, tonemap, bloom(4), ao(4), ssr(2), aa(4)

    // Edit a field of each kind (float, bool, all three enums), serialize the whole scene, reload:
    // the authored look survives (the "serialize with the scene, ship to the runtime" contract).
    scene::Scene a(DefaultAllocator(), u8"look");
    PostProcessSystem* postA = a.AddSystem<PostProcessSystem>();
    postA->Post().exposureEV = 1.5f;
    postA->Post().tonemapOperator = TonemapOperator::Clamp;
    postA->Post().bloomIntensity = 0.2f;
    postA->Post().aoMode = AoMode::GTAO;
    postA->Post().ssrEnabled = true;
    postA->Post().ssgiEnabled = true;
    postA->Post().ssgiIntensity = 1.5f;
    postA->Post().taaBlendFactor = 0.9f;
    (void)a.CreateEntity(u8"e");

    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        SerializeScene(writer, a);
        REQUIRE(writer.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    scene::Scene b{DefaultAllocator()};
    PostProcessSystem* postB = b.AddSystem<PostProcessSystem>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        SerializeScene(reader, b);
        REQUIRE(reader.IsOk());
    }
    const PostProcessSettings& r = postB->Post();
    CHECK(Near(r.exposureEV, 1.5f));
    CHECK(r.tonemapOperator == TonemapOperator::Clamp);
    CHECK(Near(r.bloomIntensity, 0.2f));
    CHECK(r.aoMode == AoMode::GTAO);
    CHECK(r.ssrEnabled);
    CHECK(r.ssgiEnabled);           // v3 fields ride the versioned payload
    CHECK(Near(r.ssgiIntensity, 1.5f));
    CHECK(Near(r.taaBlendFactor, 0.9f));
}

TEST_CASE("ResolveScenePost maps authored settings to the per-view ViewPostConfig (EV -> linear)")
{
    // A default block resolves to the renderer's global defaults (no visual change).
    {
        PostProcessSettings d;
        const ViewPostConfig vp = ResolveScenePost(d);
        CHECK(Near(vp.exposure, 1.0f)); // 2^0
        CHECK(vp.bloomEnabled);
        CHECK(Near(vp.bloomIntensity, 0.05f));
        CHECK(vp.aoMode == 0u); // AoMode::Off
        CHECK(Near(vp.aoStrength, 0.6f));
    }
    // Exposure is authored in stops: +2 EV is 4x, -1 EV 0.5x. The AO enum becomes a u32.
    {
        PostProcessSettings s;
        s.exposureEV = 2.0f;
        const ViewPostConfig vp = ResolveScenePost(s);
        CHECK(Near(vp.exposure, 4.0f));
    }
    {
        PostProcessSettings s;
        s.exposureEV = -1.0f;
        s.aoMode = AoMode::SSAO;
        s.bloomEnabled = false;
        const ViewPostConfig vp = ResolveScenePost(s);
        CHECK(Near(vp.exposure, 0.5f));
        CHECK(vp.aoMode == 2u); // AoMode::SSAO
        CHECK_FALSE(vp.bloomEnabled);
    }
    // Which antialiasing runs is the quality level's, not the scene's: the scene's own resolves to
    // none, with its TAA look kept for a level that runs TAA. The tonemap operator becomes the agx
    // bool; SSR.
    {
        PostProcessSettings taa;
        taa.taaBlendFactor = 0.9f;
        const ViewPostConfig vp = ResolveScenePost(taa);
        CHECK_FALSE(vp.taaEnabled);
        CHECK_FALSE(vp.fxaaEnabled);
        CHECK(Near(vp.taaBlend, 0.9f));
        CHECK_FALSE(vp.needsMotion);
    }
    {
        PostProcessSettings tm;
        tm.tonemapOperator = TonemapOperator::Clamp;
        CHECK_FALSE(ResolveScenePost(tm).agxTonemap);
        PostProcessSettings agx;
        agx.tonemapOperator = TonemapOperator::AgX;
        CHECK(ResolveScenePost(agx).agxTonemap);
    }
    {
        PostProcessSettings ssr;
        ssr.ssrEnabled = true;
        ssr.ssrIntensity = 0.7f;
        const ViewPostConfig vp = ResolveScenePost(ssr);
        CHECK(vp.ssrEnabled);
        CHECK(Near(vp.ssrIntensity, 0.7f));
    }
    // SSGI: enable and intensity map straight through.
    {
        PostProcessSettings gi;
        gi.ssgiEnabled = true;
        gi.ssgiIntensity = 2.0f;
        const ViewPostConfig vp = ResolveScenePost(gi);
        CHECK(vp.ssgiEnabled);
        CHECK(Near(vp.ssgiIntensity, 2.0f));
    }
}

TEST_CASE("ApplyViewPostOverride strips effects per view without touching the authored config")
{
    // Start from a fully-enabled config (exposure and tonemap preserved by every override).
    const auto base = []()
    {
        ViewPostConfig vp;
        vp.bloomEnabled = true;
        vp.aoMode = 1u;
        vp.ssrEnabled = true;
        vp.ssgiEnabled = true;
        vp.taaEnabled = true;
        vp.fxaaEnabled = false;
        vp.exposure = 2.0f;
        vp.autoExposure = true;
        return vp;
    };

    // A single flag strips just its effect.
    {
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{.disableBloom = true});
        CHECK_FALSE(vp.bloomEnabled);
        CHECK(vp.aoMode == 1u);
        CHECK(vp.autoExposure); // per-effect flags leave adaptation alone
    }
    {
        // The master toggle also freezes auto exposure (editing clarity: the viewport must not
        // shift brightness with the camera); the fixed authored EV survives.
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{.disablePost = true});
        CHECK_FALSE(vp.autoExposure);
        CHECK_FALSE(vp.ssgiEnabled); // the master toggle drops the GI bounce too
        CHECK(vp.exposure == doctest::Approx(2.0f));
    }
    {
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{.disableAo = true});
        CHECK(vp.aoMode == 0u);
        CHECK(vp.bloomEnabled);
    }
    {
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{.disableSsr = true});
        CHECK_FALSE(vp.ssrEnabled);
    }
    {
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{.disableAa = true});
        CHECK_FALSE(vp.taaEnabled);
        CHECK_FALSE(vp.fxaaEnabled);
    }

    // The master "No Post" strips bloom, AO, SSR and AA but keeps exposure and tonemap (so it still displays).
    {
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{.disablePost = true});
        CHECK_FALSE(vp.bloomEnabled);
        CHECK(vp.aoMode == 0u);
        CHECK_FALSE(vp.ssrEnabled);
        CHECK_FALSE(vp.taaEnabled);
        CHECK(Near(vp.exposure, 2.0f)); // exposure preserved
    }
    // A default (empty) override changes nothing.
    {
        ViewPostConfig vp = base();
        ApplyViewPostOverride(vp, ViewPostOverride{});
        CHECK(vp.bloomEnabled);
        CHECK(vp.ssrEnabled);
        CHECK(vp.taaEnabled);
    }
}

TEST_CASE("components: reflected types carry authored displayName + category attributes")
{
    // The inspector's add-component menu and section headers resolve these; an annotated
    // type must expose both (authored intent, not name heuristics).
    RegisterRenderComponentReflection();

    const struct
    {
        const TypeInfo* type;
        StringView displayName;
    } expectations[] = {
        {&TypeOf<MeshComponent>(), u8"Mesh"},
        {&TypeOf<InstancedMeshComponent>(), u8"Instanced Mesh"},
        {&TypeOf<CameraComponent>(), u8"Camera"},
        {&TypeOf<LightComponent>(), u8"Light"},
        {&TypeOf<SpriteComponent>(), u8"Sprite"},
        {&TypeOf<DecalComponent>(), u8"Decal"},
        {&TypeOf<ReflectionProbeComponent>(), u8"Reflection Probe"},
        {&TypeOf<PostProcessSettings>(), u8"Post Processing"},
    };
    for (const auto& expectation : expectations)
    {
        const Variant* display = FindAttribute(*expectation.type, "displayName");
        REQUIRE(display != nullptr);
        const String* name = display->TryGet<String>();
        REQUIRE(name != nullptr);
        CHECK(name->AsView() == expectation.displayName);

        const Variant* category = FindAttribute(*expectation.type, "category");
        REQUIRE(category != nullptr);
        const String* categoryName = category->TryGet<String>();
        REQUIRE(categoryName != nullptr);
        CHECK(categoryName->AsView() == u8"Rendering");
    }
}

TEST_CASE("render: DebugView isolates per-view gizmos (camera-preview fix, task #118)")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};
    // View-frustum culling is on by default for every host of the subsystem (editor, player,
    // samples); a per-view ViewPostOverride::disableCulling is the A/B.
    CHECK(sub.ViewCulling());

    // Two distinct viewport keys (e.g. the main editor viewport and the camera-preview inset).
    int mainKey = 0;
    int previewKey = 0;

    // Distinct keys give distinct, stable buffers; the same key always returns the same buffer.
    debug::DebugDraw& mainDbg = sub.DebugView(&mainKey);
    debug::DebugDraw& previewDbg = sub.DebugView(&previewKey);
    CHECK(&mainDbg != &previewDbg);
    CHECK(&sub.DebugView(&mainKey) == &mainDbg);
    CHECK(&sub.DebugView(&previewKey) == &previewDbg);

    // A per-view buffer is also distinct from the shared per-scene buffer path.
    CHECK(&sub.DebugView(&mainKey) != &sub.DebugGlobal());

    // Draw into the main view's buffer; the preview view's buffer stays empty, so an editor
    // viewport's grid and gizmos can never bleed into a second view of the same scene.
    mainDbg.DrawLine(Float3{0, 0, 0}, Float3{1, 0, 0}, Color{1, 1, 1, 1});
    CHECK(mainDbg.HasAnyDraws());
    CHECK_FALSE(previewDbg.HasAnyDraws());

    // And the per-scene list is a third, independent buffer: a keyed view (the edit viewport)
    // draws both its own list and the scene's, so physics and navmesh debug show in the editor as
    // in play-in-editor. Isolation still holds: the scene list is no view's list.
    scene::Scene worldScene(DefaultAllocator(), u8"debug-scene");
    debug::DebugDraw& sceneDbg = sub.DebugScene(worldScene);
    CHECK(&sceneDbg != &mainDbg);
    CHECK(&sceneDbg != &previewDbg);
    sceneDbg.DrawLine(Float3{0, 0, 0}, Float3{0, 1, 0}, Color{1, 1, 1, 1});
    CHECK(sceneDbg.HasAnyDraws());
    CHECK_FALSE(previewDbg.HasAnyDraws()); // scene draws never mutate a view list
}

TEST_CASE("render: a view carries the scene AND view debug lists independently (keyed-view fix)")
{
    // The RenderView plumbing: AddView hands the frame both lists; the debug pass merges the
    // global, scene and view lists per view. Pin the storage contract headlessly.
    RenderView view;
    int sceneList = 0;
    int viewList = 0;
    view.SetDebugScene(&sceneList);
    view.SetDebugView(&viewList);
    CHECK(view.DebugScene() == &sceneList);
    CHECK(view.DebugViewList() == &viewList);
    view.SetDebugView(nullptr); // unkeyed views carry no view list
    CHECK(view.DebugScene() == &sceneList);
    CHECK(view.DebugViewList() == nullptr);
}

TEST_CASE("extract: effectively-inactive entities render NOTHING; toggling restores exactly")
{
    // One gate per extraction loop, driven by the effective-active cache, so an inactive
    // parent hides a child's renderables without touching their own flags.
    scene::Scene scene(DefaultAllocator(), u8"active-gate");
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    auto* instanced = scene.AddSystem<InstancedMeshComponentManager>();
    auto* sprites = scene.AddSystem<SpriteComponentManager>();
    auto* lights = scene.AddSystem<LightComponentManager>();
    auto* probes = scene.AddSystem<ReflectionProbeComponentManager>();

    RefPtr<geometry::StaticMesh> mesh = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);

    scene::EntityHandle parent = scene.CreateEntity(u8"parent");
    meshes->Add(parent).mesh = mesh;

    scene::EntityHandle child = scene.CreateEntity(u8"child");
    scene.SetParent(child, parent);
    {
        InstancedMeshComponent& c = instanced->Add(child);
        c.mesh = mesh;
        c.instances.PushBack(Float4x4::Identity());
        ++c.version;
    }
    lights->Add(child);
    probes->Add(child);

    scene::EntityHandle bystander = scene.CreateEntity(u8"bystander");
    meshes->Add(bystander).mesh = mesh;

    scene.UpdateTransforms();

    const auto extractAll = [&](ExtractedScene& out)
    {
        ExtractSceneInto(scene, out);
        ExtractInstancedMeshesInto(scene, out);
        ExtractSpritesInto(scene, out, /*spriteRendererId=*/1);
        ExtractLightsInto(scene, out);
        ExtractReflectionProbesInto(scene, out);
    };

    {
        ExtractedScene all{DefaultAllocator()};
        extractAll(all);
        CHECK(all.Size() == 3);                        // parent mesh, child instanced, bystander
        CHECK(all.Lights().Size() == 1);
        CHECK(all.ReflectionProbes().Size() == 1);
    }

    // Deactivate the parent: the whole subtree goes dark; the flags below are untouched.
    scene.SetActive(parent, false);
    {
        ExtractedScene dark{DefaultAllocator()};
        extractAll(dark);
        CHECK(dark.Size() == 1); // only the bystander survives
        CHECK(dark.Lights().Size() == 0);
        CHECK(dark.ReflectionProbes().Size() == 0);
        CHECK(scene.IsActive(child));
    }

    // Reactivate: everything returns.
    scene.SetActive(parent, true);
    {
        ExtractedScene restored{DefaultAllocator()};
        extractAll(restored);
        CHECK(restored.Size() == 3);
        CHECK(restored.Lights().Size() == 1);
        CHECK(restored.ReflectionProbes().Size() == 1);
    }
    (void)sprites;
}

TEST_CASE("extract: a mesh's own material properties reach its draw, with their version")
{
    scene::Scene scene(DefaultAllocator(), u8"overrides");
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const scene::EntityHandle plain = scene.CreateEntity(u8"plain");
    meshes->Add(plain).mesh = cube;
    const scene::EntityHandle glowing = scene.CreateEntity(u8"glowing");
    MeshComponent& mc = meshes->Add(glowing);
    mc.mesh = cube;
    mc.SetMaterialProperty(0, u8"EmissiveColor", Float4{0.3f, 0.4f, 0.5f, 2.0f}, sizeof(Float4));
    mc.SetMaterialProperty(0, u8"Roughness", Float4{0.2f, 0, 0, 0}, sizeof(f32));
    scene.UpdateTransforms();

    const auto drawOf = [&](ExtractedScene& out, scene::EntityHandle e) -> const MeshRenderData*
    {
        for (RenderData* d : out.Items())
        {
            if (d != nullptr && d->entityId == PackEntity(e))
            {
                return static_cast<const MeshRenderData*>(d);
            }
        }
        return nullptr;
    };
    ExtractedScene out{DefaultAllocator()};
    ExtractSceneInto(scene, out);
    const MeshRenderData* a = drawOf(out, plain);
    const MeshRenderData* b = drawOf(out, glowing);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->overrideCount == 0u);
    CHECK(a->overrides == nullptr);
    REQUIRE(b->overrideCount == 2u);
    CHECK(b->overrides[0].name == StringView(u8"EmissiveColor"));
    CHECK(b->overrides[0].value.w == doctest::Approx(2.0f));
    CHECK(b->overrides[1].size == sizeof(f32));
    const u32 version = b->overrideVersion;

    // A change (here a clear) bumps the version the renderer compares.
    CHECK(mc.ClearMaterialProperty(0, u8"Roughness"));
    CHECK_FALSE(mc.ClearMaterialProperty(0, u8"Roughness"));
    ExtractedScene later{DefaultAllocator()};
    ExtractSceneInto(scene, later);
    const MeshRenderData* c = drawOf(later, glowing);
    REQUIRE(c != nullptr);
    CHECK(c->overrideCount == 1u);
    CHECK(c->overrideVersion != version);
}

TEST_CASE("extract: a light's shadow controls reach the shadow it casts")
{
    scene::Scene scene(DefaultAllocator(), u8"shadows");
    auto* lights = scene.AddSystem<LightComponentManager>();
    LightComponent& sun = lights->Add(scene.CreateEntity(u8"sun"));
    sun.castsShadows = true;
    sun.shadowNormalBias = 1.5f;
    sun.shadowDepthBiasScale = 2.0f;
    sun.shadowStrength = 0.4f;
    LightComponent& spot = lights->Add(scene.CreateEntity(u8"spot"));
    spot.type = LightType::Spot;
    spot.castsShadows = true;
    spot.shadowNormalBias = 0.5f;
    spot.shadowDepthBiasScale = 3.0f;
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractLightsInto(scene, out);
    const DirectionalShadow& ds = out.DirectionalShadowData();
    REQUIRE(ds.valid);
    CHECK(Near(ds.normalBias, 1.5f));
    CHECK(Near(ds.depthBias, kShadowBiasDefaultsDepthBias * 2.0f)); // a scale of the default
    CHECK(Near(ds.strength, 0.4f));
    REQUIRE(out.Lights().Size() == 2u);
    CHECK(Near(out.Lights()[0].shadowStrength, 0.4f)); // the forward shader's per-light lerp
    CHECK(Near(out.Lights()[1].shadowStrength, 1.0f)); // the default: a full shadow
    REQUIRE(out.LocalShadowCasters().Size() == 1u);
    CHECK(Near(out.LocalShadowCasters()[0].normalBias, 0.5f));
    CHECK(Near(out.LocalShadowCasters()[0].depthBias, kShadowBiasDefaultsLocalDepthBias * 3.0f));

    // A built atlas entry carries them: the depth bias as is, the normal offset as world units per
    // unit of distance (its texels times the tile's texel size at distance 1).
    const GpuLocalShadow entry = BuildSpotShadow(out.LocalShadowCasters()[0], 0, 2048, 512);
    CHECK(Near(entry.depthBias, kShadowBiasDefaultsLocalDepthBias * 3.0f));
    const f32 fov = Min(spot.outerAngle * 2.0f + 0.05f, 3.0f);
    CHECK(Abs(entry.normalBiasPerDistance - 0.5f * 2.0f * Tan(fov * 0.5f) / 512.0f) < 1e-6f);
}

TEST_CASE("extract: the local shadow tiles go to the lights nearest the view")
{
    // Five shadowed point lights in a row, 10 m apart; a point takes six of a layer's sixteen tiles,
    // so two fit in the realtime layer.
    scene::Scene scene(DefaultAllocator(), u8"tiles");
    auto* lights = scene.AddSystem<LightComponentManager>();
    for (u32 i = 0; i < 5; ++i)
    {
        scene::EntityHandle e = scene.CreateEntity(u8"torch");
        scene.SetLocalPosition(e, Float3{10.0f * static_cast<f32>(i), 0.0f, 0.0f});
        LightComponent& lc = lights->Add(e);
        lc.type = LightType::Point;
        lc.range = 4.0f;
        lc.castsShadows = true;
    }
    scene.UpdateTransforms();
    const auto shadowed = [](const ExtractedScene& out)
    {
        Array<u32> which(DefaultAllocator());
        for (u32 i = 0; i < out.Lights().Size(); ++i)
        {
            if (out.Lights()[i].shadowIndex >= 0.0f)
            {
                which.PushBack(i);
            }
        }
        return which;
    };

    SUBCASE("without a view, the first that fit")
    {
        ExtractedScene out{DefaultAllocator()};
        ExtractLightsInto(scene, out);
        const Array<u32> which = shadowed(out);
        REQUIRE(which.Size() == 2u);
        CHECK(which[0] == 0u);
        CHECK(which[1] == 1u);
    }
    SUBCASE("with a view, the nearest; their tiles in the order the lights came")
    {
        ExtractedScene out{DefaultAllocator()};
        out.SetViewOrigin(Float3{39.0f, 3.0f, 0.0f}); // inside the last one's reach, near the fourth
        ExtractLightsInto(scene, out);
        const Array<u32> which = shadowed(out);
        REQUIRE(which.Size() == 2u);
        CHECK(which[0] == 3u);
        CHECK(which[1] == 4u);
        CHECK(out.Lights()[3].shadowIndex == 0.0f); // the earlier light takes the first entries
        CHECK(out.Lights()[4].shadowIndex == 6.0f);
        REQUIRE(out.LocalShadowCasters().Size() == 2u);
        CHECK(Near(out.LocalShadowCasters()[0].positionWS.x, 30.0f));
        CHECK(Near(out.LocalShadowCasters()[1].positionWS.x, 40.0f));

        // Walking past them to the far side changes which is nearer, not where their tiles are.
        ExtractedScene later{DefaultAllocator()};
        later.SetViewOrigin(Float3{50.0f, 3.0f, 0.0f});
        ExtractLightsInto(scene, later);
        CHECK(later.Lights()[3].shadowIndex == 0.0f);
        CHECK(later.Lights()[4].shadowIndex == 6.0f);
    }
    SUBCASE("a spot still fits where a point no longer does")
    {
        scene::EntityHandle e = scene.CreateEntity(u8"lantern");
        scene.SetLocalPosition(e, Float3{100.0f, 0.0f, 0.0f});
        LightComponent& spot = lights->Add(e);
        spot.type = LightType::Spot;
        spot.castsShadows = true;
        scene.UpdateTransforms();
        ExtractedScene out{DefaultAllocator()};
        out.SetViewOrigin(Float3{0.0f, 3.0f, 0.0f});
        ExtractLightsInto(scene, out);
        const Array<u32> which = shadowed(out);
        REQUIRE(which.Size() == 3u);
        CHECK(which[2] == 5u);
        CHECK(out.Lights()[5].shadowIndex == 12.0f);
    }
    SUBCASE("the static layer has a budget of its own")
    {
        u32 n = 0;
        lights->ForEachEdit(
            [&](LightComponent& lc, scene::EntityHandle)
            {
                if (n++ >= 2)
                {
                    lc.shadowUpdate = ShadowUpdateMode::Static;
                }
            });
        ExtractedScene out{DefaultAllocator()};
        ExtractLightsInto(scene, out);
        const Array<u32> which = shadowed(out);
        REQUIRE(which.Size() == 4u); // two realtime, two of the three static
        CHECK(which[2] == 2u);
        CHECK(which[3] == 3u);
        CHECK(out.LocalShadowCasters()[2].isStatic);
    }
}

TEST_CASE("shadows: a cached tile redraws while a moving caster is in it and once after it leaves")
{
    const Float3 torch{0.0f, 1.5f, 0.0f};
    const Float4 inside[] = {Float4{2.0f, 0.9f, 0.0f, 1.0f}};
    const Float4 away[] = {Float4{20.0f, 0.9f, 0.0f, 1.0f}};
    const Float4 grazing[] = {Float4{6.5f, 0.9f, 0.0f, 1.0f}}; // its sphere reaches the 6 m volume
    CHECK(MovingCasterTouchesTile(torch, 6.0f, Span<const Float4>{inside}, {}));
    CHECK(MovingCasterTouchesTile(torch, 6.0f, Span<const Float4>{grazing}, {}));
    CHECK_FALSE(MovingCasterTouchesTile(torch, 6.0f, Span<const Float4>{away}, {}));
    // Walked out this frame: last frame's sphere still redraws the tile, so his shadow leaves too.
    CHECK(MovingCasterTouchesTile(torch, 6.0f, Span<const Float4>{away}, Span<const Float4>{inside}));
    CHECK_FALSE(MovingCasterTouchesTile(torch, 6.0f, Span<const Float4>{away}, Span<const Float4>{away}));
}

TEST_CASE("light: the shadow controls round-trip with the scene (v1)")
{
    scene::Scene a{DefaultAllocator()};
    LightComponent& written = a.AddSystem<LightComponentManager>()->Add(a.CreateEntity(u8"sun"));
    written.shadowNormalBias = 0.75f;
    written.shadowDepthBiasScale = 1.5f;
    written.shadowStrength = 0.25f;

    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        SerializeScene(writer, a);
        REQUIRE(writer.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    scene::Scene b{DefaultAllocator()};
    LightComponentManager* lightsB = b.AddSystem<LightComponentManager>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        SerializeScene(reader, b);
        REQUIRE(reader.IsOk());
    }
    const LightComponent* read = nullptr;
    lightsB->ForEach([&](const LightComponent& c, scene::EntityHandle) { read = &c; });
    REQUIRE(read != nullptr);
    CHECK(Near(read->shadowNormalBias, 0.75f));
    CHECK(Near(read->shadowDepthBiasScale, 1.5f));
    CHECK(Near(read->shadowStrength, 0.25f));
    CHECK(TypeOf<LightComponent>().dataVersion == 1u);
}

TEST_CASE("camera and light: authored values that cannot be drawn are clamped at extraction")
{
    // nearZ 0, farZ below nearZ, a field of view of 0 or a zero aspect each made the projection
    // divide by zero, and every pixel of the view NaN.
    const auto finite = [](const Float4x4& m)
    {
        for (usize r = 0; r < 4; ++r)
        {
            for (usize c = 0; c < 4; ++c)
            {
                if (!IsFinite(m(r, c)))
                {
                    return false;
                }
            }
        }
        return true;
    };
    CameraComponent cam;
    cam.nearZ = 0.0f;
    CHECK(finite(MakeCameraProjection(cam, 1.5f)));
    cam.nearZ = 5.0f;
    cam.farZ = 1.0f;
    CHECK(finite(MakeCameraProjection(cam, 1.5f)));
    CHECK(ClipPlanesOf(cam).farZ > ClipPlanesOf(cam).nearZ);
    cam.fovYRadians = 0.0f;
    CHECK(finite(MakeCameraProjection(cam, 0.0f)));
    cam.projection = CameraProjection::Orthographic;
    cam.nearZ = 2.0f;
    cam.farZ = 2.0f;
    CHECK(finite(MakeCameraProjection(cam, 1.5f)));

    // A spot whose inner cone is wider than its outer one, with a negative range and intensity.
    LightComponent spot;
    spot.type = LightType::Spot;
    spot.innerAngle = 0.9f;
    spot.outerAngle = 0.3f;
    spot.range = -4.0f;
    spot.intensity = -2.0f;
    const GpuLight g = MakeGpuLight(spot, Float4x4::Identity());
    CHECK(g.innerCos >= g.outerCos);
    CHECK(g.range >= 0.0f);
    CHECK(g.intensity >= 0.0f);
}

TEST_CASE("camera: MakeCameraProjection builds a perspective or an orthographic matrix")
{
    CameraComponent cam;
    cam.fovYRadians = 1.2f;
    cam.nearZ = 0.5f;
    cam.farZ = 300.0f;
    cam.orthoHeight = 40.0f;

    const Float4x4 perspective = MakeCameraProjection(cam, 2.0f);
    const Float4x4 expectedPerspective = Float4x4::PerspectiveFovRH(1.2f, 2.0f, 0.5f, 300.0f);
    cam.projection = CameraProjection::Orthographic;
    const Float4x4 orthographic = MakeCameraProjection(cam, 2.0f);
    // The height is authored; the width follows the aspect.
    const Float4x4 expectedOrthographic = Float4x4::OrthographicRH(80.0f, 40.0f, 0.5f, 300.0f);
    for (usize r = 0; r < 4; ++r)
    {
        for (usize c = 0; c < 4; ++c)
        {
            CHECK(Near(perspective(r, c), expectedPerspective(r, c)));
            CHECK(Near(orthographic(r, c), expectedOrthographic(r, c)));
        }
    }
    CHECK_FALSE(projection::IsOrthographic(perspective));
    CHECK(projection::IsOrthographic(orthographic));
}

TEST_CASE("extract: an orthographic primary camera renders orthographic at the view's aspect")
{
    scene::Scene scene(DefaultAllocator(), u8"cam-ortho");
    auto* cameras = scene.AddSystem<CameraComponentManager>();
    const scene::EntityHandle e = scene.CreateEntity(u8"top");
    CameraComponent& cam = cameras->Add(e);
    cam.projection = CameraProjection::Orthographic;
    cam.orthoHeight = 20.0f;
    scene.UpdateTransforms();

    ViewCamera vc;
    REQUIRE(ExtractPrimaryCamera(scene, vc, nullptr, 1.5f));
    CHECK(projection::IsOrthographic(vc.projection));
    CHECK(Near(vc.projection(0, 0), 2.0f / 30.0f)); // width = 20 x 1.5
    CHECK(Near(vc.projection(1, 1), 2.0f / 20.0f));
}

TEST_CASE("camera: the projection mode and the orthographic height round-trip with the scene")
{
    scene::Scene a{DefaultAllocator()};
    CameraComponentManager* camerasA = a.AddSystem<CameraComponentManager>();
    CameraComponent& written = camerasA->Add(a.CreateEntity(u8"map"));
    written.projection = CameraProjection::Orthographic;
    written.orthoHeight = 64.0f;

    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        SerializeScene(writer, a);
        REQUIRE(writer.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    scene::Scene b{DefaultAllocator()};
    CameraComponentManager* camerasB = b.AddSystem<CameraComponentManager>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        SerializeScene(reader, b);
        REQUIRE(reader.IsOk());
    }
    const CameraComponent* read = nullptr;
    camerasB->ForEach([&](const CameraComponent& c, scene::EntityHandle) { read = &c; });
    REQUIRE(read != nullptr);
    CHECK(read->projection == CameraProjection::Orthographic);
    CHECK(Near(read->orthoHeight, 64.0f));
}

namespace
{
    // A live render-texture product on the null device, the way the factory makes one.
    RefPtr<foundation::texture::Texture> MakeTargetTexture(rhi::Device& device, u32 width,
                                                           u32 height)
    {
        rhi::TextureHandle gpu{};
        REQUIRE(device
                    .CreateTexture(rhi::TextureDesc::RenderTarget(
                                       rhi::TextureFormat::RGBA8UnormSrgb, width, height),
                                   gpu)
                    .IsOk());
        rhi::TextureViewHandle view{};
        REQUIRE(device.CreateTextureView(gpu, rhi::TextureViewDesc{}, view).IsOk());
        RefPtr<foundation::texture::Texture> texture =
            MakeRef<foundation::texture::Texture>(DefaultAllocator());
        texture->Adopt(&device, gpu, view, {}, width, height,
                       rhi::TextureFormat::RGBA8UnormSrgb);
        return texture;
    }
}

TEST_CASE("extract: a camera with a target is never the screen camera, primary or not")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    scene::Scene scene(DefaultAllocator(), u8"cam-target-pick");
    auto* cameras = scene.AddSystem<CameraComponentManager>();
    const scene::EntityHandle minimap = scene.CreateEntity(u8"minimap");
    scene.SetLocalPosition(minimap, Float3{0, 50, 0});
    cameras->Add(minimap).target = MakeTargetTexture(device, 64, 64); // primary by default
    const scene::EntityHandle player = scene.CreateEntity(u8"player");
    scene.SetLocalPosition(player, Float3{0, 2, 0});
    cameras->Add(player);
    scene.UpdateTransforms();

    ViewCamera vc;
    REQUIRE(ExtractPrimaryCamera(scene, vc));
    CHECK(Near(vc.position.y, 2.0f)); // the player's camera, though the minimap comes first

    // An asset target that has not loaded still marks the camera as a target camera.
    CameraComponent unloaded;
    unloaded.target.SetId(Guid{0x1234, 0x5678});
    CHECK(unloaded.HasTarget());
    CHECK_FALSE(CameraComponent{}.HasTarget());
}

TEST_CASE("extract: target cameras render at their texture's aspect, active and on their interval")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    scene::Scene scene(DefaultAllocator(), u8"cam-targets");
    auto* cameras = scene.AddSystem<CameraComponentManager>();

    const scene::EntityHandle map = scene.CreateEntity(u8"map");
    scene.SetLocalPosition(map, Float3{0, 40, 0});
    CameraComponent& mapCam = cameras->Add(map);
    mapCam.projection = CameraProjection::Orthographic;
    mapCam.orthoHeight = 30.0f;
    mapCam.clearColor = Color{0.0f, 0.5f, 0.0f, 1.0f};
    mapCam.target = MakeTargetTexture(device, 200, 100);

    const scene::EntityHandle monitor = scene.CreateEntity(u8"monitor");
    CameraComponent& monitorCam = cameras->Add(monitor);
    monitorCam.target = MakeTargetTexture(device, 64, 64);
    monitorCam.targetInterval = 3;

    const scene::EntityHandle screen = scene.CreateEntity(u8"screen");
    cameras->Add(screen); // no target: the screen's camera, never collected
    scene.UpdateTransforms();

    Array<TargetCameraView> views;
    CollectTargetCameras(scene, 3, views); // frame 3: both are due
    REQUIRE(views.Size() == 2u);
    CHECK(views[0].target == mapCam.target.Get()); // manager order, stable frame to frame
    CHECK(views[1].target == monitorCam.target.Get());
    // The map renders orthographic at its texture's 2:1 aspect, from where its entity is.
    const Float4x4 expected = Float4x4::OrthographicRH(60.0f, 30.0f, mapCam.nearZ, mapCam.farZ);
    for (usize r = 0; r < 4; ++r)
    {
        for (usize c = 0; c < 4; ++c)
        {
            CHECK(Near(views[0].camera.camera.projection(r, c), expected(r, c)));
        }
    }
    CHECK(Near(views[0].camera.camera.position.y, 40.0f));
    CHECK(Near(views[0].camera.clearColor.g, SrgbToLinear(0.5f))); // authored sRGB, decoded

    CollectTargetCameras(scene, 4, views); // the monitor draws every third frame only
    REQUIRE(views.Size() == 1u);
    CHECK(views[0].target == mapCam.target.Get());

    scene.SetActive(map, false);
    CollectTargetCameras(scene, 6, views);
    REQUIRE(views.Size() == 1u);
    CHECK(views[0].target == monitorCam.target.Get());

    // A target whose texture is gone (a failed load) is skipped, not drawn into.
    monitorCam.target = RefPtr<foundation::texture::Texture>{};
    CollectTargetCameras(scene, 6, views);
    CHECK(views.IsEmpty());

    // An imported image (sampled, not a render target) and a depth texture are refused.
    rhi::TextureHandle image{};
    rhi::TextureDesc imageDesc{};
    imageDesc.format = rhi::TextureFormat::RGBA8UnormSrgb;
    imageDesc.width = 64;
    imageDesc.height = 64;
    imageDesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    REQUIRE(device.CreateTexture(imageDesc, image).IsOk());
    rhi::TextureViewHandle imageView{};
    REQUIRE(device.CreateTextureView(image, rhi::TextureViewDesc{}, imageView).IsOk());
    RefPtr<foundation::texture::Texture> imported = MakeRef<foundation::texture::Texture>(DefaultAllocator());
    imported->Adopt(&device, image, imageView, {}, 64, 64, rhi::TextureFormat::RGBA8UnormSrgb);
    monitorCam.target = imported;
    CollectTargetCameras(scene, 6, views);
    CHECK(views.IsEmpty());

    rhi::TextureHandle depth{};
    rhi::TextureDesc depthDesc = rhi::TextureDesc::RenderTarget(rhi::TextureFormat::Depth32Float, 64, 64);
    REQUIRE(device.CreateTexture(depthDesc, depth).IsOk());
    rhi::TextureViewHandle depthView{};
    REQUIRE(device.CreateTextureView(depth, rhi::TextureViewDesc{}, depthView).IsOk());
    RefPtr<foundation::texture::Texture> depthTarget = MakeRef<foundation::texture::Texture>(DefaultAllocator());
    depthTarget->Adopt(&device, depth, depthView, {}, 64, 64, rhi::TextureFormat::Depth32Float);
    monitorCam.target = depthTarget;
    CollectTargetCameras(scene, 6, views);
    CHECK(views.IsEmpty());
}

TEST_CASE("camera: the target and its interval round-trip with the scene")
{
    const Guid texture{0xABCD, 0x1234};
    scene::Scene a{DefaultAllocator()};
    CameraComponentManager* camerasA = a.AddSystem<CameraComponentManager>();
    CameraComponent& written = camerasA->Add(a.CreateEntity(u8"monitor"));
    written.target.SetId(texture);
    written.targetInterval = 2;

    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        SerializeScene(writer, a);
        REQUIRE(writer.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    scene::Scene b{DefaultAllocator()};
    CameraComponentManager* camerasB = b.AddSystem<CameraComponentManager>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        SerializeScene(reader, b);
        REQUIRE(reader.IsOk());
    }
    const CameraComponent* read = nullptr;
    camerasB->ForEach([&](const CameraComponent& c, scene::EntityHandle) { read = &c; });
    REQUIRE(read != nullptr);
    CHECK(read->target.id == texture);
    CHECK(read->targetInterval == 2u);
}

TEST_CASE("camera: the post tonemap blending round-trips, and a v2 record blends linear")
{
    RegisterRenderComponentReflection(); // the record's data version comes from the reflection
    scene::Scene a{DefaultAllocator()};
    CameraComponentManager* camerasA = a.AddSystem<CameraComponentManager>();
    camerasA->Add(a.CreateEntity(u8"eye")).postTonemapBlending = PostTonemapBlending::Encoded;
    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        SerializeScene(writer, a);
        REQUIRE(writer.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    scene::Scene b{DefaultAllocator()};
    CameraComponentManager* camerasB = b.AddSystem<CameraComponentManager>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        SerializeScene(reader, b);
        REQUIRE(reader.IsOk());
    }
    const CameraComponent* read = nullptr;
    camerasB->ForEach([&](const CameraComponent& c, scene::EntityHandle) { read = &c; });
    REQUIRE(read != nullptr);
    CHECK(read->postTonemapBlending == PostTonemapBlending::Encoded);

    // A v2 record ends at the target interval: it reads as linear and leaves what follows it.
    const TypeInfo& type = TypeOf<CameraComponent>();
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        CameraComponent old;
        old.targetInterval = 5;
        u8 projection = 0;
        u32 trailing = 77;
        foundation::core::Serialize(writer, "fovYRadians", old.fovYRadians);
        foundation::core::Serialize(writer, "aspect", old.aspect);
        foundation::core::Serialize(writer, "nearZ", old.nearZ);
        foundation::core::Serialize(writer, "farZ", old.farZ);
        foundation::core::Serialize(writer, "clearColor", old.clearColor);
        foundation::core::Serialize(writer, "primary", old.primary);
        foundation::core::Serialize(writer, "projection", projection);
        foundation::core::Serialize(writer, "orthoHeight", old.orthoHeight);
        foundation::core::Serialize(writer, "target", old.target);
        foundation::core::Serialize(writer, "targetInterval", old.targetInterval);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(blob, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, 2}};
    reader.PushVersionScope(chain, 1);
    CameraComponent camera;
    Serialize(reader, camera);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(camera.targetInterval == 5u);
    CHECK(camera.postTonemapBlending == PostTonemapBlending::Linear);
    u32 after = 0;
    foundation::core::Serialize(reader, "trailing", after);
    CHECK(after == 77u);
}

// A view's camera blends encoded when it says so; a host's own camera (an editor page's) follows
// the scene's primary camera, and a scene with no camera blends linear.
TEST_CASE("camera: a view blends encoded when its camera or the scene's primary camera says")
{
    scene::Scene scene(DefaultAllocator(), u8"blending");
    auto* cameras = scene.AddSystem<CameraComponentManager>();
    CHECK_FALSE(CameraBlendsEncoded(scene, scene::EntityHandle::Invalid(), true));

    const scene::EntityHandle eye = scene.CreateEntity(u8"eye");
    cameras->Add(eye).postTonemapBlending = PostTonemapBlending::Encoded;
    CHECK(CameraBlendsEncoded(scene, eye, false));
    CHECK(CameraBlendsEncoded(scene, scene::EntityHandle::Invalid(), true));
    CHECK_FALSE(CameraBlendsEncoded(scene, scene::EntityHandle::Invalid(), false));

    cameras->Edit(eye)->postTonemapBlending = PostTonemapBlending::Linear;
    CHECK_FALSE(CameraBlendsEncoded(scene, eye, false));
}

TEST_CASE("extract: an inactive primary camera falls through to the next primary")
{
    scene::Scene scene(DefaultAllocator(), u8"cam-fallthrough");
    auto* cameras = scene.AddSystem<CameraComponentManager>();

    scene::EntityHandle first = scene.CreateEntity(u8"first");
    scene.SetLocalPosition(first, Float3{0, 0, 5});
    cameras->Add(first).aspect = 1.0f; // primary by default

    scene::EntityHandle second = scene.CreateEntity(u8"second");
    scene.SetLocalPosition(second, Float3{0, 0, 9});
    cameras->Add(second).aspect = 1.0f;

    scene.UpdateTransforms();

    ViewCamera vc;
    REQUIRE(ExtractPrimaryCamera(scene, vc));
    CHECK(Near(vc.position.z, 5.0f)); // manager order: first wins while active

    scene.SetActive(first, false);
    REQUIRE(ExtractPrimaryCamera(scene, vc)); // falls through to the second
    CHECK(Near(vc.position.z, 9.0f));

    scene.SetActive(second, false);
    CHECK_FALSE(ExtractPrimaryCamera(scene, vc)); // no active primary at all
}

TEST_CASE("ResolveScenePost: auto-exposure window resolves EV stops to linear clamps")
{
    // Defaults: off, and no grading (a default block changes nothing).
    {
        PostProcessSettings d;
        const ViewPostConfig vp = ResolveScenePost(d);
        CHECK_FALSE(vp.autoExposure);
        CHECK(!vp.gradingLut.IsValid());
        CHECK(Near(vp.gradingLutSize, 0.0f));
    }
    // The clamp window is authored in relative EV; the config carries linear multipliers.
    {
        PostProcessSettings s;
        s.autoExposure = true;
        s.autoExposureKey = 0.25f;
        s.autoExposureSpeed = 3.0f;
        s.autoExposureMinEV = -2.0f;
        s.autoExposureMaxEV = 3.0f;
        const ViewPostConfig vp = ResolveScenePost(s);
        CHECK(vp.autoExposure);
        CHECK(Near(vp.autoExposureKey, 0.25f));
        CHECK(Near(vp.autoExposureSpeed, 3.0f));
        CHECK(Near(vp.autoExposureMin, 0.25f)); // 2^-2
        CHECK(Near(vp.autoExposureMax, 8.0f));  // 2^3
    }
    // A grading Ref with no resolved product (or no GPU view) resolves to no grading; the
    // strip-shape guard (width == height^2) is only consulted on a live product.
    {
        PostProcessSettings s;
        s.gradingLut.SetId(Guid{0x1, 0x2}); // unbound: Get() == nullptr headlessly
        s.gradingIntensity = 0.5f;
        const ViewPostConfig vp = ResolveScenePost(s);
        CHECK(!vp.gradingLut.IsValid());
        CHECK(Near(vp.gradingLutSize, 0.0f));
    }
}

TEST_CASE("EnvironmentSettings: the IBL lighting dimmers serialize with the scene (v4)")
{
    // Like the PostProcessSettings round-trip: author the version 4 fields, serialize the
    // whole scene and reload; the dimmers survive (and default to 1, full strength).
    {
        engine::render::EnvironmentSettings d;
        CHECK(d.iblDiffuseIntensity == doctest::Approx(1.0f));
        CHECK(d.iblSpecularIntensity == doctest::Approx(1.0f));
    }
    foundation::scene::Scene a(DefaultAllocator(), u8"env");
    auto* envA = a.AddSystem<engine::render::EnvironmentSystem>();
    envA->Environment().iblDiffuseIntensity = 0.35f;
    envA->Environment().iblSpecularIntensity = 0.8f;
    (void)a.CreateEntity(u8"e");

    MemoryStream stream;
    {
        BinarySerializer writer(stream, SerializeMode::Write);
        SerializeScene(writer, a);
        REQUIRE(writer.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    foundation::scene::Scene b{DefaultAllocator()};
    auto* envB = b.AddSystem<engine::render::EnvironmentSystem>();
    {
        BinarySerializer reader(stream, SerializeMode::Read);
        SerializeScene(reader, b);
        REQUIRE(reader.IsOk());
    }
    CHECK(envB->Environment().iblDiffuseIntensity == doctest::Approx(0.35f));
    CHECK(envB->Environment().iblSpecularIntensity == doctest::Approx(0.8f));
}

TEST_CASE("EnvironmentSettings: the shadow reach serializes, and a v4 scene reads its defaults")
{
    engine::render::RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<engine::render::EnvironmentSettings>();
    CHECK(type.dataVersion >= 5u); // v5 added the reach

    // Round trip at v5.
    engine::render::EnvironmentSystem written;
    written.Environment().shadowDistance = 70.0f;
    written.Environment().shadowCascadeSplit = 0.8f;
    written.Environment().shadowFadeDistance = 12.0f;
    written.Environment().iblSpecularIntensity = 0.6f;
    MemoryStream stream;
    {
        BinarySerializer ar(stream, SerializeMode::Write);
        BeginVersionedPayload(ar, type);
        written.SerializeSettings(ar);
        EndVersionedPayload(ar);
        REQUIRE(ar.IsOk());
    }
    (void)stream.Seek(0, SeekOrigin::Begin);
    engine::render::EnvironmentSystem read;
    {
        BinarySerializer ar(stream, SerializeMode::Read);
        BeginVersionedPayload(ar, type);
        read.SerializeSettings(ar);
        EndVersionedPayload(ar);
        REQUIRE(ar.IsOk());
    }
    CHECK(read.Environment().shadowDistance == doctest::Approx(70.0f));
    CHECK(read.Environment().shadowCascadeSplit == doctest::Approx(0.8f));
    CHECK(read.Environment().shadowFadeDistance == doctest::Approx(12.0f));

    // A v4 payload, as the stored scenes held it: the chain stamped 4 and the value fields
    // without the reach.
    MemoryStream v4;
    {
        BinarySerializer ar(v4, SerializeMode::Write);
        const SerializedDataVersion chain[] = {{type.id, 4u}};
        u32 n = 1;
        ar.Key("dataVersions");
        ar.BeginArray(n);
        SerializedDataVersion entry = chain[0];
        ar.Key("type");
        ar.Scalar(&entry.typeId, ScalarKind::UInt64);
        ar.Key("version");
        ar.Scalar(&entry.version, ScalarKind::UInt32);
        ar.EndArray();
        ar.PushVersionScope(chain, 1);
        engine::render::SerializeEnvironmentValues(ar, written.Environment(), /*shadowReach*/ false);
        ar.PopVersionScope();
        REQUIRE(ar.IsOk());
    }
    (void)v4.Seek(0, SeekOrigin::Begin);
    engine::render::EnvironmentSystem legacy;
    legacy.Environment().shadowDistance = 1.0f; // overwritten only if the reader reads the field
    {
        BinarySerializer ar(v4, SerializeMode::Read);
        BeginVersionedPayload(ar, type);
        legacy.SerializeSettings(ar);
        EndVersionedPayload(ar);
        REQUIRE(ar.IsOk());
    }
    CHECK(legacy.Environment().shadowDistance == doctest::Approx(1.0f)); // not read: v4 has none
    CHECK(legacy.Environment().iblSpecularIntensity == doctest::Approx(0.6f)); // the v4 fields read
}

TEST_CASE("extract: the scene's shadow reach rides the snapshot")
{
    foundation::scene::Scene scene(DefaultAllocator(), u8"reach");
    auto* env = scene.AddSystem<engine::render::EnvironmentSystem>();
    env->Environment().shadowDistance = 60.0f;
    env->Environment().shadowCascadeSplit = 0.7f;
    env->Environment().shadowFadeDistance = 8.0f;
    ExtractedScene out{DefaultAllocator()};
    ExtractEnvironmentInto(scene, out);
    CHECK(out.ShadowSettings().distance == doctest::Approx(60.0f));
    CHECK(out.ShadowSettings().cascadeSplit == doctest::Approx(0.7f));
    CHECK(out.ShadowSettings().fadeDistance == doctest::Approx(8.0f));

    // A shorter reach gives the near cascade smaller texels: what sharpens a roof's shadow.
    ViewCamera cam;
    cam.view = Float4x4::LookAtRH(Float3{0, 2, 0}, Float3{0, 2, -10}, Float3{0, 1, 0});
    cam.projection = Float4x4::PerspectiveFovRH(1.0472f, 16.0f / 9.0f, 0.1f, 400.0f);
    cam.farZ = 400.0f;
    const Float3 sun = Normalized(Float3{-0.17f, -0.87f, -0.47f});
    const ShadowCascades wide = ComputeCascades(cam, sun, 300.0f, 1024);
    const ShadowCascades near = ComputeCascades(cam, sun, 60.0f, 1024);
    CHECK(near.texelWorldSize[0] < wide.texelWorldSize[0] * 0.5f);
    // ...and a split nearer 1 gives the camera's surroundings more of the map.
    const ShadowCascades logarithmic = ComputeCascades(cam, sun, 60.0f, 1024, 1.0f);
    CHECK(logarithmic.texelWorldSize[0] < near.texelWorldSize[0]);
}

TEST_CASE("render: a view's camera reads its kind, planes and height from its projection")
{
    ViewCamera cam;
    cam.projection = Float4x4::PerspectiveFovRH(1.0472f, 16.0f / 9.0f, 0.5f, 300.0f);
    CHECK_FALSE(cam.IsOrthographic());
    CHECK(cam.NearZ() == doctest::Approx(0.5f).epsilon(1.0e-4));
    CHECK(cam.FarZ() == doctest::Approx(300.0f).epsilon(1.0e-4));
    CHECK(cam.OrthoHeight() == 0.0f);

    cam.projection = Float4x4::OrthographicRH(32.0f, 18.0f, 0.1f, 2000.0f);
    CHECK(cam.IsOrthographic());
    CHECK(cam.NearZ() == doctest::Approx(0.1f).epsilon(1.0e-3));
    CHECK(cam.FarZ() == doctest::Approx(2000.0f).epsilon(1.0e-4));
    CHECK(cam.OrthoHeight() == doctest::Approx(18.0f));
}

TEST_CASE("render: the shadow cascades start at the camera's own near plane")
{
    // A camera whose near plane is 2 m: with uniform splits (lambda 0) over a 60 m reach the first
    // cascade ends a quarter of the way from 2 m to 60 m, not from 0.1 m.
    ViewCamera cam;
    cam.view = Float4x4::LookAtRH(Float3{0, 2, 0}, Float3{0, 2, -10}, Float3{0, 1, 0});
    cam.projection = Float4x4::PerspectiveFovRH(1.0472f, 16.0f / 9.0f, 2.0f, 400.0f);
    cam.farZ = 400.0f;
    const Float3 sun = Normalized(Float3{-0.17f, -0.87f, -0.47f});
    const ShadowCascades cascades = ComputeCascades(cam, sun, 60.0f, 1024, 0.0f);
    CHECK(cascades.splitFar[0] == doctest::Approx(2.0f + 58.0f / 4.0f).epsilon(1.0e-3));
}

TEST_CASE("render: an orthographic view's cascades cover its box from the near plane to the reach")
{
    // An orthographic camera 30 m back, 20 m tall: a point anywhere across the view, at any depth up
    // to the reach, lands inside the cascade that covers its depth.
    ViewCamera cam;
    const Float3 eye{0, 5, 30};
    cam.view = Float4x4::LookAtRH(eye, Float3{0, 0, 0}, Float3{0, 1, 0});
    cam.projection = Float4x4::OrthographicRH(20.0f * 16.0f / 9.0f, 20.0f, 0.1f, 200.0f);
    cam.farZ = 200.0f;
    const Float3 sun = Normalized(Float3{-0.17f, -0.87f, -0.47f});
    const ShadowCascades cascades = ComputeCascades(cam, sun, 60.0f, 1024);
    REQUIRE(cascades.valid);
    const Float4x4 toWorld = Inverse(cam.view);
    const f32 halfW = 10.0f * 16.0f / 9.0f * 0.95f, halfH = 10.0f * 0.95f;
    const f32 depths[] = {0.5f, 12.0f, 35.0f, 59.0f};
    const f32 corners[][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}, {0, 0}};
    for (const f32 depth : depths)
    {
        u32 c = 0;
        while (c + 1 < kShadowCascadesCount && cascades.splitFar[c] < depth)
        {
            ++c;
        }
        for (const auto& k : corners)
        {
            const Float3 world = TransformPoint(Float3{k[0] * halfW, k[1] * halfH, -depth}, toWorld);
            const Float3 lightClip = TransformPoint(world, cascades.viewProj[c]);
            CAPTURE(depth);
            CAPTURE(c);
            CHECK(Abs(lightClip.x) <= 1.0f);
            CHECK(Abs(lightClip.y) <= 1.0f);
            CHECK(lightClip.z >= 0.0f);
            CHECK(lightClip.z <= 1.0f);
        }
    }
}

TEST_CASE("render: an orthographic view's sky draws through a perspective stand-in")
{
    ViewCamera cam;
    const Float3 eye{0, 2, 10};
    cam.position = eye;
    cam.view = Float4x4::LookAtRH(eye, Float3{0, 2, 0}, Float3{0, 1, 0});
    cam.projection = Float4x4::PerspectiveFovRH(1.0f, 16.0f / 9.0f, 0.1f, 500.0f);
    // A perspective view's sky is the view's own.
    const Float4x4 perspectiveSky = SkyViewProjection(cam);
    const Float4x4 perspectiveView = cam.ViewProjection();
    for (u32 r = 0; r < 4; ++r)
    {
        for (u32 c = 0; c < 4; ++c)
        {
            CHECK(perspectiveSky.m[r][c] == perspectiveView.m[r][c]);
        }
    }

    // An orthographic view's: a 60 degree perspective looking where the view looks.
    cam.projection = Float4x4::OrthographicRH(16.0f, 9.0f, 0.1f, 500.0f);
    const Float4x4 sky = SkyViewProjection(cam);
    // w carries depth again: the view-projection's w column is not zero (view.hlsli's test).
    CHECK(Abs(sky.m[0][3]) + Abs(sky.m[1][3]) + Abs(sky.m[2][3]) > 0.5f);
    const Float4x4 invSky = Inverse(sky);
    const auto ray = [&](f32 x, f32 y)
    {
        const Float4 h = Float4{x, y, projection::kNdcDepthFar, 1.0f} * invSky;
        return Normalized(Float3{h.x / h.w, h.y / h.w, h.z / h.w} - eye);
    };
    const Float3 centre = ray(0.0f, 0.0f);
    CHECK(centre.z == doctest::Approx(-1.0f).epsilon(1.0e-4));
    const Float3 top = ray(0.0f, 1.0f); // half of 60 degrees above the view
    CHECK(Atan2(top.y, -top.z) == doctest::Approx(0.5235988f).epsilon(1.0e-3));

    // A direction lands where it did for a still camera, and moves when the camera turns: the
    // sky's motion (a direction through an orthographic matrix has w = 0, no motion at all).
    const auto ndcOf = [](const Float4x4& vp, Float3 dir)
    {
        const Float4 clip = Float4{dir.x, dir.y, dir.z, 0.0f} * vp;
        return Float2{clip.x / clip.w, clip.y / clip.w};
    };
    const Float3 dir = Normalized(Float3{0.2f, 0.1f, -1.0f});
    const Float2 still = ndcOf(sky, dir);
    CHECK(still.x == doctest::Approx(ndcOf(SkyViewProjection(cam), dir).x));
    ViewCamera turned = cam;
    turned.view = Float4x4::LookAtRH(eye, Float3{0.3f, 2, 0}, Float3{0, 1, 0});
    const Float2 moved = ndcOf(SkyViewProjection(turned), dir);
    CHECK(Abs(moved.x - still.x) > 0.01f);
    CHECK(moved.x == moved.x); // finite
}

TEST_CASE("render: RequestPick keys on the viewport, answers nothing without a key, cancels")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};

    int viewportKey = 0;
    // No key means no view could ever answer: refused up front (0), never pending.
    CHECK(sub.RequestPick(nullptr, 5, 5) == kInvalidPickRequest);
    CHECK_FALSE(sub.IsPickPending(kInvalidPickRequest));

    const PickRequestId id = sub.RequestPick(&viewportKey, 5, 5);
    REQUIRE(id != kInvalidPickRequest);
    CHECK(sub.IsPickPending(id));
    PickResult result;
    CHECK_FALSE(sub.TryTakePickResult(id, result)); // nothing rendered yet

    // Distinct requests get distinct ids; a rect request is accepted as-is (clamped at render).
    const PickRequestId rect = sub.RequestPick(&viewportKey, -3, -3, 40, 40);
    CHECK(rect != id);
    CHECK(sub.IsPickPending(rect));

    // The viewport goes away: its requests vanish (never answered, never pending).
    sub.CancelPicks(&viewportKey);
    CHECK_FALSE(sub.IsPickPending(id));
    CHECK_FALSE(sub.IsPickPending(rect));
    CHECK_FALSE(sub.TryTakePickResult(id, result));
}

TEST_CASE("EnvironmentSystem keeps the scene's render clock from the scene's own dt and stamps it on the snapshot")
{
    scene::Scene scene{DefaultAllocator()};
    engine::render::AddRenderSceneManagers(scene);
    auto* env = scene.GetSystem<engine::render::EnvironmentSystem>();
    REQUIRE(env != nullptr);
    scene.Start();
    CHECK(env->TimeSeconds() == 0.0f);

    // The scene's dt is what the scene manager composed (context, group and scene scales): the
    // clock adds exactly that, once per frame, keeping last frame's value for motion vectors.
    scene.Update(0.5f);
    CHECK(env->TimeSeconds() == 0.5f);
    CHECK(env->PrevTimeSeconds() == 0.0f);
    scene.Update(0.25f);
    CHECK(env->TimeSeconds() == 0.75f);
    CHECK(env->PrevTimeSeconds() == 0.5f);
    // A paused scene (scale 0, so dt 0) holds still.
    scene.Update(0.0f);
    CHECK(env->TimeSeconds() == 0.75f);
    CHECK(env->PrevTimeSeconds() == 0.75f);
    // The editor's editing scene ticks with simulation disabled (Simulate enables it): the
    // clock does not advance there, so a frozen world's grass stands still.
    scene.SetSimulationEnabled(false);
    scene.Update(0.5f);
    CHECK(env->TimeSeconds() == 0.75f);
    CHECK(env->PrevTimeSeconds() == 0.75f);
    scene.SetSimulationEnabled(true);
    scene.Update(0.5f);
    CHECK(env->TimeSeconds() == 1.25f);
    scene.SetSimulationEnabled(false); // the extraction below expects 1.25 / 0.75
    scene.Update(0.5f);

    // Extraction stamps the clock on the snapshot; a snapshot of a scene without the
    // environment system carries none (the frame clock stands in).
    ExtractedScene snapshot{DefaultAllocator()};
    engine::render::ExtractEnvironmentInto(scene, snapshot);
    CHECK(snapshot.HasTime());
    CHECK(snapshot.TimeSeconds() == 1.25f);
    CHECK(snapshot.PrevTimeSeconds() == 0.75f);
    scene::Scene bare{DefaultAllocator()};
    ExtractedScene none{DefaultAllocator()};
    engine::render::ExtractEnvironmentInto(bare, none);
    CHECK(!none.HasTime());
}

TEST_CASE("EnvironmentSettings: the default colours are sRGB and render as they always have")
{
    // The defaults are written in sRGB and decode to the linear values checked below.
    const EnvironmentSettings e;
    const auto decodesTo = [](Color c, f32 r, f32 g, f32 b)
    {
        const Color l = ToLinear(c);
        return Abs(l.r - r) < 2e-3f && Abs(l.g - g) < 2e-3f && Abs(l.b - b) < 2e-3f;
    };
    CHECK(decodesTo(e.ambientColor, 0.10f, 0.12f, 0.16f));
    CHECK(decodesTo(e.skyHorizon, 0.52f, 0.60f, 0.70f));
    CHECK(decodesTo(e.skyZenith, 0.20f, 0.36f, 0.58f));
    CHECK(decodesTo(e.skyGround, 0.26f, 0.26f, 0.26f));
}

TEST_CASE("entity bounds: a mesh measures through its world matrix, an instanced set by its sphere")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* meshes = scene.AddSystem<MeshComponentManager>();
    auto* sets = scene.AddSystem<InstancedMeshComponentManager>();
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const AABB local = cube->bounds;
    REQUIRE(local.IsValid());

    // A mesh scaled 2 and moved: its bounds through that matrix.
    const scene::EntityHandle crate = scene.CreateEntity(u8"crate");
    Transform t;
    t.position = Float3{3.0f, 0.0f, 0.0f};
    t.scale = Float3{2.0f, 2.0f, 2.0f};
    scene.SetLocalTransform(crate, t);
    MeshComponent& m = meshes->Add(crate);
    scene.UpdateTransforms();
    AABB out;
    CHECK_FALSE(scene::EntityWorldBounds(scene, crate, out)); // no mesh assigned yet
    m.mesh = cube;
    REQUIRE(scene::EntityWorldBounds(scene, crate, out));
    CHECK(Near(out.min.x, 3.0f + 2.0f * local.min.x));
    CHECK(Near(out.max.x, 3.0f + 2.0f * local.max.x));
    CHECK(Near(out.max.y, 2.0f * local.max.y));

    // An instanced set: nothing until extraction has measured it, then its merged sphere.
    const scene::EntityHandle scatter = scene.CreateEntity(u8"scatter");
    scene.SetLocalPosition(scatter, Float3{-5.0f, 0.0f, 0.0f});
    InstancedMeshComponent& c = sets->Add(scatter);
    c.mesh = cube;
    scene.UpdateTransforms();
    CHECK_FALSE(scene::EntityWorldBounds(scene, scatter, out));
    ExtractedScene extracted{DefaultAllocator()};
    ExtractInstancedMeshesInto(scene, extracted);
    REQUIRE(scene::EntityWorldBounds(scene, scatter, out));
    CHECK(Near(out.Center().x, -5.0f));
    CHECK(out.Extents().x > 0.0f);

    // An entity with neither.
    CHECK_FALSE(scene::EntityWorldBounds(scene, scene.CreateEntity(u8"empty"), out));
}

TEST_CASE("render: the debug lists empty at every iteration's end, a frame rendered or not")
{
    // A minimized window renders no frame (the host skips BeginRendering/EndRendering) while the
    // app keeps drawing: the lists must not grow across those iterations.
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};
    scene::Scene world(DefaultAllocator(), u8"world");
    int viewKey = 0;
    for (int iteration = 0; iteration < 100; ++iteration)
    {
        sub.DebugGlobal().DrawLine(Float3{0, 0, 0}, Float3{1, 0, 0}, Color{1, 1, 1, 1});
        sub.DebugScene(world).DrawLine(Float3{0, 0, 0}, Float3{0, 1, 0}, Color{1, 1, 1, 1});
        sub.DebugView(&viewKey).DrawLine(Float3{0, 0, 0}, Float3{0, 0, 1}, Color{1, 1, 1, 1});
        sub.DebugScreen().DrawScreenRect(0, 0, 10, 10, Color{1, 1, 1, 1});
        CHECK(sub.DebugGlobal().LineVertices().Size() == 2u); // this iteration's line alone
        sub.EndFrame(); // no frame rendered: the end of the iteration still drains them
    }
    CHECK_FALSE(sub.DebugGlobal().HasAnyDraws());
    CHECK_FALSE(sub.DebugScene(world).HasAnyDraws());
    CHECK_FALSE(sub.DebugView(&viewKey).HasAnyDraws());
    CHECK_FALSE(sub.DebugScreen().HasAnyDraws());
}

TEST_CASE("render: a provider removed as its plugin unloads leaves every scene it was in")
{
    struct Provider final : IRenderDataProvider
    {
        void ExtractRenderData(ExtractedScene&) override {}
    };
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};
    scene::Scene first(DefaultAllocator(), u8"first");
    scene::Scene second(DefaultAllocator(), u8"second");
    Provider plugin;
    Provider other;
    sub.RegisterProvider(first, plugin);
    sub.RegisterProvider(second, plugin);
    sub.RegisterProvider(first, other);
    sub.UnregisterProvider(plugin);
    CHECK_FALSE(sub.HasProvider(first, plugin));
    CHECK_FALSE(sub.HasProvider(second, plugin));
    CHECK(sub.HasProvider(first, other)); // the others stay
}

// The inspector offers an enum's registered values only, so every sprite orientation must be
// registered, EntityOriented (the one that turns with its entity) included.
TEST_CASE("components: every sprite orientation is offered to the editor")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<SpriteOrientation>();
    CHECK(EnumeratorCount(type) == 4u);
    const char* name = EnumValueName(type, static_cast<i64>(SpriteOrientation::EntityOriented));
    REQUIRE(name != nullptr);
    CHECK(StringView(reinterpret_cast<const utf8char*>(name)) == StringView(u8"EntityOriented"));
}

// A script asks a probe to capture with ReflectionProbeComponent.of(entity).capture(); the request
// count rides the extracted probe to the probe system, which recaptures on a count it has not seen.
TEST_CASE("extract: a reflection probe's capture requests reach the extracted probe")
{
    scene::Scene scene(DefaultAllocator(), u8"probe-capture");
    auto* probes = scene.AddSystem<ReflectionProbeComponentManager>();
    scene::EntityHandle e = scene.CreateEntity(u8"probe");
    ReflectionProbeComponent& probe = probes->Add(e);
    probe.update = ProbeUpdateMode::Manual;
    scene.UpdateTransforms();

    ExtractedScene before{DefaultAllocator()};
    ExtractReflectionProbesInto(scene, before);
    REQUIRE(before.ReflectionProbes().Size() == 1u);
    probe.capture();
    ExtractedScene after{DefaultAllocator()};
    ExtractReflectionProbesInto(scene, after);
    REQUIRE(after.ReflectionProbes().Size() == 1u);
    CHECK(after.ReflectionProbes()[0].captureRequest != before.ReflectionProbes()[0].captureRequest);
}

// The renderer keeps an instanced set's buffer and a reflection probe's cube per key. Two scenes
// drawn in one frame reuse entity handles, so the key carries the scene too; it stays the same from
// one extraction to the next.
TEST_CASE("extract: persistent keys tell scenes apart and hold across frames")
{
    scene::Scene first(DefaultAllocator(), u8"first");
    scene::Scene second(DefaultAllocator(), u8"second");
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    scene::Scene* const both[] = {&first, &second};
    for (scene::Scene* scene : both)
    {
        scene::EntityHandle e = scene->CreateEntity(u8"thing");
        scene->AddSystem<ReflectionProbeComponentManager>()->Add(e);
        scene->AddSystem<InstancedMeshComponentManager>()->Add(e).mesh = cube;
        scene->UpdateTransforms();
    }
    REQUIRE(first.FindEntityByName(u8"thing") == second.FindEntityByName(u8"thing")); // one handle

    const auto probeKey = [](scene::Scene& scene) -> u64
    {
        ExtractedScene out{DefaultAllocator()};
        ExtractReflectionProbesInto(scene, out);
        REQUIRE(out.ReflectionProbes().Size() == 1u);
        return out.ReflectionProbes()[0].key;
    };
    const auto setKey = [](scene::Scene& scene) -> u64
    {
        ExtractedScene out{DefaultAllocator()};
        ExtractInstancedMeshesInto(scene, out);
        REQUIRE(out.Items().Size() == 1u);
        return static_cast<const MultiMeshRenderData*>(out.Items()[0])->key;
    };
    CHECK(probeKey(first) != probeKey(second));
    CHECK(probeKey(first) == probeKey(first));
    CHECK(setKey(first) != setKey(second));
    CHECK(setKey(first) == setKey(first));
}

// A v0 probe stored a per-probe resolution between intensity and priority; v1 has none. The
// legacy reader reads past it, so the fields after it land where they belong.
TEST_CASE("ReflectionProbeComponent: a v0 probe reads, its resolution dropped")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<ReflectionProbeComponent>();
    CHECK(type.dataVersion == 1u);

    MemoryStream v0;
    {
        BinarySerializer ar(v0, SerializeMode::Write);
        const SerializedDataVersion chain[] = {{type.id, 0u}};
        u32 n = 1;
        ar.Key("dataVersions");
        ar.BeginArray(n);
        SerializedDataVersion entry = chain[0];
        ar.Key("type");
        ar.Scalar(&entry.typeId, ScalarKind::UInt64);
        ar.Key("version");
        ar.Scalar(&entry.version, ScalarKind::UInt32);
        ar.EndArray();
        ar.PushVersionScope(chain, 1);
        Float3 halfExtents{3.0f, 2.0f, 4.0f};
        f32 blendDistance = 0.5f;
        f32 intensity = 1.5f;
        u32 resolution = 256;
        u32 priority = 7;
        u8 update = static_cast<u8>(ProbeUpdateMode::Manual);
        bool parallax = false;
        bool enabled = true;
        Serialize(ar, "halfExtents", halfExtents);
        Serialize(ar, "blendDistance", blendDistance);
        Serialize(ar, "intensity", intensity);
        Serialize(ar, "resolution", resolution);
        Serialize(ar, "priority", priority);
        Serialize(ar, "update", update);
        Serialize(ar, "parallax", parallax);
        Serialize(ar, "enabled", enabled);
        ar.PopVersionScope();
        REQUIRE(ar.IsOk());
    }
    (void)v0.Seek(0, SeekOrigin::Begin);
    ReflectionProbeComponent read;
    {
        BinarySerializer ar(v0, SerializeMode::Read);
        BeginVersionedPayload(ar, type);
        engine::render::Serialize(ar, read);
        EndVersionedPayload(ar);
        REQUIRE(ar.IsOk());
    }
    CHECK(read.halfExtents.z == doctest::Approx(4.0f));
    CHECK(read.intensity == doctest::Approx(1.5f));
    CHECK(read.priority == 7u);
    CHECK(read.update == ProbeUpdateMode::Manual);
    CHECK_FALSE(read.parallax);

    // And v1 round-trips without it.
    MemoryStream v1;
    {
        BinarySerializer ar(v1, SerializeMode::Write);
        BeginVersionedPayload(ar, type);
        engine::render::Serialize(ar, read);
        EndVersionedPayload(ar);
        REQUIRE(ar.IsOk());
    }
    (void)v1.Seek(0, SeekOrigin::Begin);
    ReflectionProbeComponent again;
    {
        BinarySerializer ar(v1, SerializeMode::Read);
        BeginVersionedPayload(ar, type);
        engine::render::Serialize(ar, again);
        EndVersionedPayload(ar);
        REQUIRE(ar.IsOk());
    }
    CHECK(again.priority == 7u);
    CHECK(again.update == ProbeUpdateMode::Manual);
}

// The camera depth prepass holds only what its forward draw will place on exactly the same depth:
// an opaque material whose shader moves its vertices with a depth program of its own (a surface
// shader's Vertex()) is drawn without it, as a fading mesh is; masked and blended keep theirs.
TEST_CASE("extract: a material with its own depth program stays out of the depth prepass")
{
    RefPtr<materials::Material> plain = materials::CreatePBR(u8"plain");
    CHECK(CategoryForMaterial(plain.Get()) == RenderCategories::Opaque);
    RefPtr<materials::Material> waves = materials::CreatePBR(u8"waves");
    waves->depthShaderName = String(u8"waves.depth");
    CHECK(CategoryForMaterial(waves.Get()) == RenderCategories::Masked);
    waves->pipeline.blendMode = materials::BlendMode::AlphaBlend;
    CHECK(CategoryForMaterial(waves.Get()) == RenderCategories::Transparent);
    CHECK(CategoryForMaterial(nullptr) == RenderCategories::Opaque);
}

namespace
{
    // An overlay that records the view each pass hands it, and the one its prepare step had.
    struct RecordingOverlay final : foundation::render::IScreenOverlay
    {
        void PrepareOverlay(rhi::CommandEncoder&, const foundation::render::ScreenOverlayView& view) override
        {
            prepared = view;
            ++prepares;
            preparedBeforeRender = prepares == calls + 1;
        }
        void Render(rhi::RenderPassEncoder&, const foundation::render::ScreenOverlayView& view) override
        {
            last = view;
            ++calls;
        }
        foundation::render::ScreenOverlayView last;
        foundation::render::ScreenOverlayView prepared;
        int calls = 0;
        int prepares = 0;
        bool preparedBeforeRender = false;
    };
}

// A host with a UNORM view of its sRGB target hands it to the overlay pass: the overlays are told
// the target is encoded, and its format is the view's (VG then blends encoded values). Without
// one, the target as it is.
TEST_CASE("render: the screen overlay pass draws through the target's UNORM view when given one")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};
    RecordingOverlay overlay;
    sub.RegisterOverlay(&overlay);

    rhi::TextureDesc td = rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8UnormSrgb, 8, 8);
    td.alternateViewFormat = rhi::TextureFormat::RGBA8Unorm;
    rhi::TextureHandle target{};
    REQUIRE(device.CreateTexture(td, target).IsOk());
    rhi::TextureViewHandle view{};
    REQUIRE(device.CreateTextureView(target, rhi::TextureViewDesc{}, view).IsOk());
    rhi::TextureViewDesc unormDesc{};
    unormDesc.format = rhi::TextureFormat::RGBA8Unorm;
    rhi::TextureViewHandle unorm{};
    REQUIRE(device.CreateTextureView(target, unormDesc, unorm).IsOk());
    rhi::CommandPool* pool = nullptr;
    REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk());
    rhi::CommandEncoder* encoder = nullptr;
    REQUIRE(pool->CreateEncoder(encoder).IsOk());

    sub.RenderOverlays(*encoder, view, rhi::TextureFormat::RGBA8UnormSrgb, 8, 8, 0);
    REQUIRE(overlay.calls == 1);
    CHECK_FALSE(overlay.last.encodedTarget);
    CHECK(overlay.last.targetFormat == rhi::TextureFormat::RGBA8UnormSrgb);

    sub.RenderOverlays(*encoder, view, rhi::TextureFormat::RGBA8UnormSrgb, 8, 8, 0, unorm);
    REQUIRE(overlay.calls == 2);
    CHECK(overlay.last.encodedTarget);
    CHECK(overlay.last.targetFormat == rhi::TextureFormat::RGBA8Unorm);
    // Each pass is prepared first, outside it, with the view the pass then hands the overlay.
    CHECK(overlay.prepares == 2);
    CHECK(overlay.preparedBeforeRender);
    CHECK(overlay.prepared.encodedTarget);
    CHECK(overlay.prepared.targetFormat == overlay.last.targetFormat);
    CHECK(overlay.prepared.depthStencilFormat == overlay.last.depthStencilFormat);

    sub.UnregisterOverlay(&overlay);
    pool->DestroyEncoder(encoder);
    device.DestroyCommandPool(pool);
    device.DestroyTextureView(unorm);
    device.DestroyTextureView(view);
    device.DestroyTexture(target);
}


// The overlay pass makes its stencil target on first use, on a subsystem initialized or not, so the
// subsystem lets it go when it is destroyed as well as when it shuts down.
TEST_CASE("render: a subsystem never initialized lets its overlay depth target go")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    {
        RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};
        RecordingOverlay overlay;
        sub.RegisterOverlay(&overlay);
        rhi::TextureHandle target{};
        REQUIRE(device.CreateTexture(rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8Unorm, 8, 8), target).IsOk());
        rhi::TextureViewHandle view{};
        REQUIRE(device.CreateTextureView(target, rhi::TextureViewDesc{}, view).IsOk());
        rhi::CommandPool* pool = nullptr;
        REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk());
        rhi::CommandEncoder* encoder = nullptr;
        REQUIRE(pool->CreateEncoder(encoder).IsOk());

        sub.RenderOverlays(*encoder, view, rhi::TextureFormat::RGBA8Unorm, 8, 8, 0);
        REQUIRE(overlay.calls == 1);

        sub.UnregisterOverlay(&overlay);
        pool->DestroyEncoder(encoder);
        device.DestroyCommandPool(pool);
        device.DestroyTextureView(view);
        device.DestroyTexture(target);
        CHECK(device.Counters().textures == 1); // the overlay pass's depth target
    }
    CHECK(device.Counters().textures == 0);
}

TEST_CASE("render: a quality level turns effects off and sets the MSAA and AA, never turning one on")
{
    // A scene that asks for everything.
    PostProcessSettings scene;
    scene.aoMode = foundation::render::AoMode::GTAO;
    scene.ssrEnabled = true;
    scene.ssgiEnabled = true;
    scene.bloomEnabled = true;
    scene.taaBlendFactor = 0.9f;

    // The engine's own highest: every effect the scene asks for runs, at 4x MSAA, with no AA.
    {
        ViewPostConfig vp = ResolveScenePost(scene);
        ApplyQuality(vp, RenderQualitySettings{}, true);
        CHECK(vp.aoMode == static_cast<u32>(foundation::render::AoMode::GTAO));
        CHECK(vp.ssrEnabled);
        CHECK(vp.ssgiEnabled);
        CHECK(vp.bloomEnabled);
        CHECK(vp.msaaSamples == 4u);
        CHECK_FALSE(vp.taaEnabled);
        CHECK_FALSE(vp.fxaaEnabled);
    }
    // A phone's level: each Off turns its effect off; MSAA off; TAA runs, with the scene's TAA look.
    RenderQualitySettings phone;
    phone.msaaSamples = 1;
    phone.antialiasing = AaMode::TAA;
    phone.ambientOcclusion = QualityTier::Off;
    phone.reflections = QualityTier::Off;
    phone.globalIllumination = QualityTier::Off;
    phone.bloom = QualityTier::Off;
    {
        ViewPostConfig vp = ResolveScenePost(scene);
        ApplyQuality(vp, phone, true);
        CHECK(vp.aoMode == 0u);
        CHECK_FALSE(vp.ssrEnabled);
        CHECK_FALSE(vp.ssgiEnabled);
        CHECK_FALSE(vp.bloomEnabled);
        CHECK(vp.msaaSamples == 1u);
        CHECK(vp.taaEnabled);
        CHECK(Near(vp.taaBlend, 0.9f));
        CHECK(vp.needsMotion); // TAA reads motion vectors
    }
    // FXAA: no motion. A level whose tiers are High turns nothing on that the scene left off.
    {
        PostProcessSettings plain;
        plain.bloomEnabled = false;
        RenderQualitySettings fxaa;
        fxaa.antialiasing = AaMode::FXAA;
        ViewPostConfig vp = ResolveScenePost(plain);
        ApplyQuality(vp, fxaa, true);
        CHECK(vp.fxaaEnabled);
        CHECK_FALSE(vp.taaEnabled);
        CHECK_FALSE(vp.needsMotion);
        CHECK(vp.aoMode == 0u);
        CHECK_FALSE(vp.ssrEnabled);
        CHECK_FALSE(vp.ssgiEnabled);
        CHECK_FALSE(vp.bloomEnabled);
    }
    // The tiers set what each effect may cost: High each pass's full budget, Medium and Low less.
    {
        ViewPostConfig high = ResolveScenePost(scene);
        ApplyQuality(high, RenderQualitySettings{}, true);
        CHECK(high.ssaoSamples == 16u);
        CHECK(high.gtaoSlices == 3u);
        CHECK(high.gtaoSteps == 6u);
        CHECK(high.ssrMaxSteps == 96u);
        CHECK(high.ssgiRayCount == 4u);
        CHECK(high.ssgiMaxSteps == 12u);
        CHECK(high.bloomMaxLevels == 7u);
        RenderQualitySettings medium;
        medium.ambientOcclusion = QualityTier::Medium;
        medium.reflections = QualityTier::Medium;
        medium.globalIllumination = QualityTier::Medium;
        medium.bloom = QualityTier::Medium;
        ViewPostConfig mid = ResolveScenePost(scene);
        ApplyQuality(mid, medium, true);
        CHECK(mid.ssaoSamples == 12u);
        CHECK(mid.gtaoSlices == 2u);
        CHECK(mid.ssrMaxSteps == 64u);
        CHECK(mid.ssgiRayCount == 2u);
        CHECK(mid.bloomMaxLevels == 5u);
        RenderQualitySettings low = medium;
        low.ambientOcclusion = QualityTier::Low;
        low.reflections = QualityTier::Low;
        low.globalIllumination = QualityTier::Low;
        low.bloom = QualityTier::Low;
        ViewPostConfig lo = ResolveScenePost(scene);
        ApplyQuality(lo, low, true);
        CHECK(lo.ssaoSamples == 8u);
        CHECK(lo.gtaoSlices == 2u);
        CHECK(lo.gtaoSteps == 4u);
        CHECK(lo.ssrMaxSteps == 32u);
        CHECK(lo.ssgiRayCount == 1u);
        CHECK(lo.bloomMaxLevels == 4u);
        CHECK(lo.aoMode == static_cast<u32>(foundation::render::AoMode::GTAO)); // Low still runs it
        CHECK(lo.ssrEnabled);
    }
    // The shadows tier sizes the shared shadow textures: High the sizes before the levels, Off Low's.
    CHECK(ShadowResolutionFor(QualityTier::High).cascade == 1024u);
    CHECK(ShadowResolutionFor(QualityTier::High).atlasTile == 512u);
    CHECK(ShadowResolutionFor(QualityTier::Medium).cascade == 768u);
    CHECK(ShadowResolutionFor(QualityTier::Low).cascade == 512u);
    CHECK(ShadowResolutionFor(QualityTier::Low).atlasTile == 256u);
    CHECK(ShadowResolutionFor(QualityTier::Off).cascade == 512u);
    // The environment tier sizes every scene's prefiltered sky lighting: High the size before the levels.
    CHECK(EnvironmentResolutionFor(ResolutionTier::High) == 256u);
    CHECK(EnvironmentResolutionFor(ResolutionTier::Medium) == 256u);
    CHECK(EnvironmentResolutionFor(ResolutionTier::Low) == 128u);
    CHECK(ProbeResolutionFor(ResolutionTier::High) == 128u); // and every reflection probe
    CHECK(ProbeResolutionFor(ResolutionTier::Low) == 64u);
    // Without `antialiasing` (a debug panel set its own), the view's AA stays as it was.
    {
        ViewPostConfig vp = ResolveScenePost(scene);
        vp.fxaaEnabled = true;
        ApplyQuality(vp, phone, false);
        CHECK(vp.fxaaEnabled);
        CHECK_FALSE(vp.taaEnabled);
        CHECK(vp.msaaSamples == 1u); // the count is the level's either way
    }
}

TEST_CASE("render: a quality level's shadows: Off draws none, the cap shortens the reach")
{
    foundation::render::ExtractedScene extracted{DefaultAllocator()};
    foundation::render::GpuLight sun{};
    sun.shadowIndex = 0.0f; // the cascades
    extracted.AddLight(sun);
    foundation::render::GpuLight lamp{};
    lamp.shadowIndex = 2.0f; // an atlas tile
    extracted.AddLight(lamp);
    extracted.AddLocalShadowCaster(foundation::render::LocalShadowCaster{});
    foundation::render::DirectionalShadow shadow;
    shadow.valid = true;
    extracted.SetDirectionalShadow(shadow);
    extracted.SetShadowSettings(foundation::render::SceneShadowSettings{300.0f, 0.5f, 40.0f});

    // High, with no cap: the scene's shadows as extracted.
    ApplyQuality(extracted, RenderQualitySettings{});
    CHECK(extracted.DirectionalShadowData().valid);
    CHECK(extracted.LocalShadowCasters().Size() == 1u);
    CHECK(extracted.ShadowSettings().distance == doctest::Approx(300.0f));

    // A cap shorter than the scene's reach takes its place; one longer leaves it.
    RenderQualitySettings capped;
    capped.shadowDistanceMax = 60.0f;
    ApplyQuality(extracted, capped);
    CHECK(extracted.ShadowSettings().distance == doctest::Approx(60.0f));
    CHECK(extracted.ShadowSettings().cascadeSplit == doctest::Approx(0.5f));
    capped.shadowDistanceMax = 500.0f;
    ApplyQuality(extracted, capped);
    CHECK(extracted.ShadowSettings().distance == doctest::Approx(60.0f));

    // Off: no sun cascades, no local tiles, and no light reads a shadow.
    RenderQualitySettings off;
    off.shadows = QualityTier::Off;
    ApplyQuality(extracted, off);
    CHECK_FALSE(extracted.DirectionalShadowData().valid);
    CHECK(extracted.LocalShadowCasters().IsEmpty());
    for (const foundation::render::GpuLight& light : extracted.Lights())
    {
        CHECK(light.shadowIndex == doctest::Approx(-1.0f));
    }
}

TEST_CASE("render: a view draws at its viewport's level, else the global one, over the scene's post")
{
    // A game's level keeps the scene's own post settings (its profile's auto exposure, AO, SSR) in
    // effect; the level sets the MSAA count and the AA. A Game tab plays at its game's level while
    // the editor's own views keep the global one.
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};

    scene::Scene scene{DefaultAllocator()};
    auto* post = scene.AddSystem<PostProcessSystem>();
    REQUIRE(post != nullptr);
    post->Post().autoExposure = true;
    post->Post().aoMode = foundation::render::AoMode::SSAO;
    post->Post().ssrEnabled = true;

    // Until a host sets one, the engine's own highest.
    CHECK(sub.Quality().msaaSamples == 4u);
    RenderQualitySettings game;
    game.msaaSamples = 2;
    game.antialiasing = AaMode::TAA;
    sub.SetQuality(game);
    const ViewPostConfig level = sub.ViewPost(scene);
    CHECK(level.msaaSamples == 2u);
    CHECK(level.taaEnabled);
    CHECK(level.autoExposure);
    CHECK(level.aoMode == static_cast<u32>(foundation::render::AoMode::SSAO));
    CHECK(level.ssrEnabled);

    // A viewport's own level, for its views alone, until cleared.
    int gameTab = 0;
    RenderQualitySettings phone;
    phone.msaaSamples = 1;
    phone.antialiasing = AaMode::FXAA;
    phone.ambientOcclusion = QualityTier::Off;
    sub.SetViewportQuality(&gameTab, phone);
    const ViewPostConfig tab = sub.ViewPost(scene, &gameTab);
    CHECK(tab.msaaSamples == 1u);
    CHECK(tab.fxaaEnabled);
    CHECK(tab.aoMode == 0u);
    CHECK(sub.ViewPost(scene).msaaSamples == 2u); // other views keep the global level
    sub.ClearViewportQuality(&gameTab);
    CHECK(sub.ViewPost(scene, &gameTab).msaaSamples == 2u);

    // A sample's debug panel still overrides the scene's look and its AA, under the level's MSAA.
    sub.SetExposure(2.0f);
    const ViewPostConfig overridden = sub.ViewPost(scene);
    CHECK(overridden.exposure == doctest::Approx(2.0f));
    CHECK_FALSE(overridden.autoExposure);
    CHECK(overridden.msaaSamples == 2u);
    CHECK_FALSE(overridden.taaEnabled); // the panel's own TAA setting (off)
}

TEST_CASE("extract: a light with a field that is not a number is left out, the others kept")
{
    // A NaN intensity, colour or position (from a NaN transform) went into the light buffer as
    // it was, and from there into every pixel the light reached.
    scene::Scene scene(DefaultAllocator(), u8"nan-lights");
    auto* lights = scene.AddSystem<LightComponentManager>();
    const f32 nan = Sqrt(-1.0f);
    scene::EntityHandle good = scene.CreateEntity(u8"good");
    lights->Add(good).type = LightType::Point;
    scene::EntityHandle badIntensity = scene.CreateEntity(u8"intensity");
    LightComponent& a = lights->Add(badIntensity);
    a.type = LightType::Point;
    a.intensity = nan;
    scene::EntityHandle badPlace = scene.CreateEntity(u8"place");
    lights->Add(badPlace).type = LightType::Point;
    scene.SetLocalPosition(badPlace, Float3{nan, 0.0f, 0.0f});
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractLightsInto(scene, out);
    CHECK(out.Lights().Size() == 1u);
}

TEST_CASE("render: a scene's retained meshes are kept while mesh scenes are on, and go with the scene")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::vfs::NativeFileSystem dataFs(foundation::vfs::FindDataRoot(), DefaultAllocator());
    scene::Scene world(DefaultAllocator(), u8"retained");
    engine::render::AddRenderSceneManagers(world);
    auto* meshes = world.GetSystem<MeshComponentManager>();
    REQUIRE(meshes != nullptr);
    RefPtr<geometry::StaticMesh> cube = geometry::Primitives::Cube(DefaultAllocator(), 1.0f);
    const scene::EntityHandle e = world.CreateEntity();
    meshes->Add(e).mesh = cube;
    world.UpdateTransforms();

    RenderSubsystem sub{DefaultAllocator(), device, 2, dataFs};
    CHECK(sub.MeshScenes()); // on by default: views draw from mesh scenes
    const MeshScene* kept = sub.SyncMeshScene(world);
    REQUIRE(kept != nullptr);
    CHECK(kept->ObjectCount() == 1u);
    CHECK(sub.MeshSceneOf(world) == kept);
    // A second mesh reaches it at the next sync, through the manager's marks.
    const scene::EntityHandle f = world.CreateEntity();
    meshes->Add(f).mesh = cube;
    world.UpdateTransforms();
    CHECK(sub.SyncMeshScene(world) == kept);
    CHECK(kept->ObjectCount() == 2u);

    // The scene going lets go of its meshes (and the feeder of the scene's lists).
    sub.OnDestroying(world);
    CHECK(sub.MeshSceneOf(world) == nullptr);
    // Turned off, nothing is kept.
    CHECK(sub.SyncMeshScene(world) != nullptr);
    sub.SetMeshScenes(false);
    CHECK(sub.MeshSceneOf(world) == nullptr);
}
