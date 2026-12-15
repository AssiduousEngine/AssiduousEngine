// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Editor::Scene tests: a scene document's thumbnail. The cook keeps no recipe for a scene, so its
// generator names the content itself: the document and the view its page saved, so a new view
// makes a new thumbnail, and the same view keeps the cached one.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.content;
import foundation.settings;
import foundation.scene;
import foundation.scene.resource; // SceneDocument
import foundation.resource;
import editor.core;
import editor.scene;

using namespace foundation::core;
using namespace editor;

TEST_CASE("scene thumbnail: queued with no cook record, and named by the document and the view its page saved")
{
    const StringView dir = u8"scratch_scene_thumbnail";
    (void)RemoveDirectoryRecursive(dir);
    REQUIRE(EditorProject::Create(DefaultAllocator(), dir, u8"P").IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), dir);
    REQUIRE(static_cast<bool>(project));
    foundation::content::Instance* level =
        project->SourceDb().RootGroup()->CreateInstance(u8"Level", foundation::scene::SceneDocument::StaticType());
    REQUIRE(level != nullptr);
    EditorContext context{DefaultAllocator()};
    context.SetProject(project.Get());
    RegisterSceneViewSettingsType();
    foundation::settings::Settings store{DefaultAllocator()};
    context.SetProjectEditorSettings(&store);

    ThumbnailService service;
    RegisterSceneThumbnailGenerators(service, context);
    const Guid id = level->Id();
    foundation::content::Instance* instance = level;
    service.Configure(Format(u8"{}/thumbs", dir).AsView(),
                      Function<foundation::content::Instance*(const Guid&)>{[instance](const Guid& asked) { return asked == instance->Id() ? instance : nullptr; }},
                      &context.Tasks(), context.LightLane(), Function<u64(const Guid&)>{[](const Guid&) { return u64{0}; }}, project->SourcesRoot().AsView());

    CHECK(service.Get(id).Get() == nullptr);
    CHECK(service.QueuedSceneJobs() == 1u); // no cook record, still queued
    const SceneThumbnailJob job = service.TakeSceneJob();
    REQUIRE(job.id == id);
    REQUIRE(job.generator != nullptr);

    const u64 unviewed = job.generator->ContentHash(*level);
    CHECK(unviewed != 0u);
    CHECK(job.generator->ContentHash(*level) == unviewed); // the same content, the same name

    // Its page closes having looked from somewhere: a new view, a new thumbnail.
    SceneViewPref pref{id};
    pref.hasCamera = true;
    pref.cameraPosition = Float3{40.0f, 12.0f, -8.0f};
    pref.cameraYaw = 1.2f;
    pref.cameraPitch = -0.3f;
    REQUIRE(SaveSceneViewPref(&store, pref));
    const u64 viewed = job.generator->ContentHash(*level);
    CHECK(viewed != unviewed);
    pref.cameraYaw = 0.4f;
    REQUIRE(SaveSceneViewPref(&store, pref));
    CHECK(job.generator->ContentHash(*level) != viewed);

    service.Reset();
    context.SetProjectEditorSettings(nullptr);
    context.SetProject(nullptr);
    project.Reset();
    (void)RemoveDirectoryRecursive(dir);
}

// An uncooked project's first open (a downloaded sample): a scene's thumbnail drawn now would miss
// the meshes the cook has not made, and stay so. It asks the cook for them and waits instead; once
// they are cooked it draws. The thumbnail's file name follows them too (see the service's tests).
TEST_CASE("scene thumbnail: what it shows that the cook has not made is asked for, and the thumbnail waits for it")
{
    const StringView dir = u8"scratch_scene_thumbnail_wait";
    (void)RemoveDirectoryRecursive(dir);
    REQUIRE(EditorProject::Create(DefaultAllocator(), dir, u8"P").IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), dir);
    REQUIRE(static_cast<bool>(project));
    foundation::content::Instance* level =
        project->SourceDb().RootGroup()->CreateInstance(u8"Level", foundation::scene::SceneDocument::StaticType());
    REQUIRE(level != nullptr);
    EditorContext context{DefaultAllocator()};
    context.SetProject(project.Get());
    RegisterSceneViewSettingsType();
    foundation::settings::Settings store{DefaultAllocator()};
    context.SetProjectEditorSettings(&store);

    // What the scene shows (as the export's scan would find it) and the cook's state of it.
    const Guid mesh{0xABCD, 0x1234};
    usize scans = 0;
    context.SceneRefScanner = [mesh, &scans](foundation::content::Instance&, foundation::content::ContentDatabase&, Array<Guid>& resources, Array<Guid>&)
    {
        ++scans;
        resources.PushBack(mesh);
        return true;
    };
    bool cooked = false;
    context.AwaitsCook = [mesh, &cooked](const Guid& id) { return id == mesh && !cooked; };
    Array<Guid> asked;
    context.OnCookRequestedFor = [&asked](Array<Guid> roots)
    {
        for (const Guid& id : roots)
            asked.PushBack(id);
    };

    ThumbnailService service;
    RegisterSceneThumbnailGenerators(service, context);
    foundation::content::Instance* instance = level;
    service.Configure(Format(u8"{}/thumbs", dir).AsView(),
                      Function<foundation::content::Instance*(const Guid&)>{[instance](const Guid& asked) { return asked == instance->Id() ? instance : nullptr; }},
                      &context.Tasks(), context.LightLane(), Function<u64(const Guid&)>{[](const Guid&) { return u64{0}; }}, project->SourcesRoot().AsView());
    CHECK(service.Get(level->Id()).Get() == nullptr);
    const SceneThumbnailJob job = service.TakeSceneJob();
    REQUIRE(job.id == level->Id());
    REQUIRE(job.generator != nullptr);

    Array<Guid> shown;
    job.generator->Dependencies(*level, shown);
    REQUIRE(shown.Size() == 1u);
    CHECK(shown[0] == mesh);

    foundation::scene::Scene stage(DefaultAllocator(), u8"thumbnail");
    foundation::resource::ResourceManager resources(DefaultAllocator(), project->SourceDb());
    ThumbnailFraming framing;
    CHECK(job.generator->Stage(job.id, stage, resources, framing) == ThumbnailStageStep::WaitingForCook);
    REQUIRE(asked.Size() == 1u); // the cook was asked for the mesh
    CHECK(asked[0] == mesh);
    job.generator->Unstage(stage);

    cooked = true; // the cook made it
    asked.Clear();
    // It stages now (whether this empty document loads is not the point): no wait, no new ask.
    CHECK(job.generator->Stage(job.id, stage, resources, framing) != ThumbnailStageStep::WaitingForCook);
    CHECK(asked.IsEmpty());
    job.generator->Unstage(stage);
    CHECK(scans == 1u); // the document is scanned once per version

    service.Reset();
    context.SetProjectEditorSettings(nullptr);
    context.SetProject(nullptr);
    project.Reset();
    (void)RemoveDirectoryRecursive(dir);
}

namespace
{
    // A shown asset whose product names another (a terrain naming its splat weights): building it
    // binds the child, which the cook has not made.
    class ParentFactory final : public foundation::resource::IResourceFactory
    {
    public:
        explicit ParentFactory(const Guid& child) noexcept : m_child(child) {}
        [[nodiscard]] const TypeInfo* ProductType() const override { return &foundation::scene::SceneDocument::StaticType(); }
        [[nodiscard]] const TypeInfo* CookedType() const override { return &foundation::scene::SceneDocument::StaticType(); }
        [[nodiscard]] RefPtr<Object> Create(foundation::resource::ResourceManager& manager, foundation::content::Instance&) override
        {
            (void)manager.Bind(foundation::scene::SceneDocument::StaticType(), m_child);
            return RefPtr<Object>{};
        }

    private:
        Guid m_child;
    };
}

// A reference only a product names is found by no scan of the document: it appears once the stage
// has bound the shown asset. The thumbnail asks the cook for it and waits, as for what it shows.
TEST_CASE("scene thumbnail: what a shown asset's product names that the cook has not made is asked for, and it waits")
{
    const StringView dir = u8"scratch_scene_thumbnail_revealed";
    (void)RemoveDirectoryRecursive(dir);
    REQUIRE(EditorProject::Create(DefaultAllocator(), dir, u8"P").IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), dir);
    REQUIRE(static_cast<bool>(project));
    foundation::content::Group* root = project->SourceDb().RootGroup();
    foundation::content::Instance* level = root->CreateInstance(u8"Level", foundation::scene::SceneDocument::StaticType());
    REQUIRE(level != nullptr);
    {
        foundation::scene::Scene authored(DefaultAllocator(), u8"authored");
        (void)authored.CreateEntity(u8"Crate");
        REQUIRE(foundation::scene::SaveScene(authored, *level).IsOk());
    }
    const Guid terrain{0xAB01, 0x0001};
    const Guid splat{0xAB01, 0x0002};
    REQUIRE(root->CreateInstanceWithId(terrain, u8"Terrain", foundation::scene::SceneDocument::StaticType()) != nullptr);
    EditorContext context{DefaultAllocator()};
    context.SetProject(project.Get());
    RegisterSceneViewSettingsType();
    foundation::settings::Settings store{DefaultAllocator()};
    context.SetProjectEditorSettings(&store);

    context.SceneRefScanner = [terrain](foundation::content::Instance&, foundation::content::ContentDatabase&, Array<Guid>& resources, Array<Guid>&)
    {
        resources.PushBack(terrain);
        return true;
    };
    bool cooked = false;
    context.AwaitsCook = [splat, &cooked](const Guid& id) { return id == splat && !cooked; };
    Array<Guid> asked;
    context.OnCookRequestedFor = [&asked](Array<Guid> roots)
    {
        for (const Guid& id : roots)
            asked.PushBack(id);
    };

    ThumbnailService service;
    RegisterSceneThumbnailGenerators(service, context);
    foundation::content::Instance* instance = level;
    service.Configure(Format(u8"{}/thumbs", dir).AsView(),
                      Function<foundation::content::Instance*(const Guid&)>{[instance](const Guid& asked) { return asked == instance->Id() ? instance : nullptr; }},
                      &context.Tasks(), context.LightLane(), Function<u64(const Guid&)>{[](const Guid&) { return u64{0}; }}, project->SourcesRoot().AsView());
    CHECK(service.Get(level->Id()).Get() == nullptr);
    const SceneThumbnailJob job = service.TakeSceneJob();
    REQUIRE(job.id == level->Id());

    foundation::scene::Scene stage(DefaultAllocator(), u8"thumbnail");
    foundation::resource::ResourceManager resources(DefaultAllocator(), project->SourceDb());
    ParentFactory factory(splat);
    resources.AddFactory(&factory);
    // The terrain bound, as a scene holding it binds it when the stage resolves its resources.
    const RefPtr<foundation::resource::ResourceHandle> bound = resources.Bind(foundation::scene::SceneDocument::StaticType(), terrain);
    REQUIRE(bound.Get() != nullptr);

    ThumbnailFraming framing;
    CHECK(job.generator->Stage(job.id, stage, resources, framing) == ThumbnailStageStep::WaitingForCook);
    REQUIRE(asked.Size() == 1u); // the cook was asked for the splat, which no scan finds
    CHECK(asked[0] == splat);
    job.generator->Unstage(stage);

    cooked = true; // the cook made it
    asked.Clear();
    CHECK(job.generator->Stage(job.id, stage, resources, framing) != ThumbnailStageStep::WaitingForCook);
    CHECK(asked.IsEmpty());
    job.generator->Unstage(stage);

    service.Reset();
    context.SetProjectEditorSettings(nullptr);
    context.SetProject(nullptr);
    project.Reset();
    (void)RemoveDirectoryRecursive(dir);
}
