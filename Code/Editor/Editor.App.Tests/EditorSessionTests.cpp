// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Closing the editor session: the views' state is written once, while the views are still up, and
// kept as they close. Opening a project loads the plugins it enables into the embedded runtime's
// plugin host, and closing it unloads them. A page that saves its own state as it closes must not cause the open pages to
// be written again, or the last page to close would leave none to reopen, and a project closed with
// a scene open would reopen with none. After each cook, the references its reload revealed cook in
// rounds until one adds nothing new. Reloading the plugins restores the live scenes, and a page
// holding an entity of its own scene finds it again by its id once told.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.settings;
import foundation.runtime;
import foundation.runtime.client;
import foundation.shell;
import foundation.graphics;
import foundation.scene;
import pipeline.core;
import pipeline.importer;
import engine.project;
import engine.defaultapp;
import engine.scene;
import editor.core;
import editor.app;

using namespace foundation::core;
using namespace editor;

TEST_CASE("editor session: a project closed with a page open writes that page; a page's own save as it closes keeps it")
{
    app::RegisterEditorProjectSettingsTypes(); // the store's sections, as the editor registers them
    const String dir(u8"scratch_editor_session");
    (void)RemoveDirectoryRecursive(dir.AsView());
    REQUIRE(EditorProject::Create(DefaultAllocator(), dir.AsView(), u8"Session").IsOk());

    EditorContext context{DefaultAllocator()};
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    EditorCookService cook;
    ThumbnailService thumbnails;
    Random rng(7);
    const Guid page = Guid::Generate(rng);
    bool open = true; // the page is up until the views close

    app::EditorSession::Services services;
    services.context = &context;
    services.cook = &cook;
    services.builders = &builders;
    services.thumbnails = &thumbnails;
    // The views' state: the page while it is up, and nothing once it has closed.
    services.captureState = [&](foundation::settings::Settings& store)
    {
        app::OpenPages pages;
        if (open)
            pages.pages.PushBack(page);
        pages.active = open ? page : Guid{};
        app::CaptureOpenPages(store, pages);
    };
    // The views close: the page goes, saving its own state as a scene page does.
    services.closing = [&]()
    {
        open = false;
        context.RequestProjectEditorSettingsSave();
    };
    {
        app::EditorSession session(DefaultAllocator(), Move(services));
        REQUIRE(session.Open(dir.AsView(), app::EditorSession::OpenOptions{}));
        session.Close();
    }
    context.Tasks().Finish();

    // Opened again: the page is there to reopen.
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), dir.AsView());
    REQUIRE(project);
    foundation::settings::Settings store{DefaultAllocator()};
    REQUIRE(app::LoadProjectEditorSettings(store, project->EditorStateRoot().AsView()).IsOk());
    app::OpenPages pages;
    REQUIRE(app::ApplyOpenPages(store, pages).IsOk());
    REQUIRE(pages.pages.Size() == 1u);
    CHECK(pages.pages[0] == page);
    CHECK(pages.active == page);
    project.Reset();
    (void)RemoveDirectoryRecursive(dir.AsView());
}

namespace
{
    // A headless application host: no shell, no graphics, no windows.
    class StubHost final : public foundation::runtime::IApplicationHost
    {
    public:
        foundation::runtime::SubsystemManager& Subsystems() noexcept override { return m_subsystems; }
        foundation::shell::IShell* Shell() noexcept override { return nullptr; }
        foundation::graphics::GraphicsDevice* Graphics() noexcept override { return nullptr; }
        TaskPool& Tasks() noexcept override
        {
            static TaskPool tasks(DefaultAllocator(), 0u);
            return tasks;
        }
        foundation::graphics::RenderWindow* MainRenderWindow() noexcept override { return nullptr; }
        foundation::graphics::RenderWindow* OpenWindow(const foundation::shell::WindowSettings&, const foundation::graphics::RenderWindowDesc&) override { return nullptr; }
        void CloseWindow(foundation::graphics::RenderWindow*) override {}
        void RequestExit(int) override {}

    private:
        foundation::runtime::SubsystemManager m_subsystems{DefaultAllocator()};
    };

    // A plugin with all four parts: each records its kind as it loads and unloads, and the Editor
    // part whether the editor's context was offered.
    constexpr char8_t kFourParts[] = u8"four_parts";
    Array<String> g_partLog;
    EditorContext* g_contextSeen = nullptr;
    app::AssetPageServicesSource* g_pageServicesSeen = nullptr;
    pipeline::PipelinePluginServices* g_pipelineSeen = nullptr;
    template <foundation::runtime::PluginPartKind Kind>
    void PartLoad(foundation::runtime::PluginContext& context)
    {
        g_partLog.PushBack(Format(u8"load:{}", foundation::runtime::PluginPartKindName(Kind)));
        if (Kind == foundation::runtime::PluginPartKind::Editor)
        {
            g_contextSeen = context.Find<EditorContext>();
            g_pageServicesSeen = context.Find<app::AssetPageServicesSource>();
        }
        if (Kind == foundation::runtime::PluginPartKind::Pipeline)
            g_pipelineSeen = context.Find<pipeline::PipelinePluginServices>();
    }
    template <foundation::runtime::PluginPartKind Kind>
    void PartUnload(foundation::runtime::PluginContext&)
    {
        g_partLog.PushBack(Format(u8"unload:{}", foundation::runtime::PluginPartKindName(Kind)));
    }
    // A page holding an entity of its own scene, as a preview page does: what it finds by the
    // entity's id when told the scenes were restored.
    class RestoredPage final : public EditorPage
    {
    public:
        explicit RestoredPage(foundation::scene::Scene& scene) : EditorPage(DefaultAllocator()), m_scene(&scene)
        {
            taken = scene.CreateEntity(u8"Probe");
            id = scene.GetEntityId(taken);
        }

        [[nodiscard]] StringView Title() const override { return u8"restored"; }
        [[nodiscard]] Status Save() override { return Status{}; }

        void OnScenesRestored() override
        {
            ++restores;
            found = m_scene->FindEntity(id);
        }

        foundation::scene::EntityHandle taken;
        foundation::scene::EntityHandle found;
        Guid id;
        u32 restores = 0;

    private:
        foundation::scene::Scene* m_scene;
    };

    template <foundation::runtime::PluginPartKind Kind>
    const foundation::runtime::PluginPart* Part()
    {
        static constexpr foundation::runtime::PluginPart part{kFourParts, Kind, &PartLoad<Kind>, &PartUnload<Kind>};
        return &part;
    }
}

TEST_CASE("editor session: a project's plugins load with it into the embedded runtime, every part an editor takes, and unload as it closes")
{
    app::RegisterEditorProjectSettingsTypes();
    const String dir(u8"scratch_editor_session_plugins");
    (void)RemoveDirectoryRecursive(dir.AsView());
    REQUIRE(EditorProject::Create(DefaultAllocator(), dir.AsView(), u8"Plugins").IsOk());
    {
        UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), dir.AsView());
        REQUIRE(project);
        foundation::runtime::EnabledPlugin entry;
        entry.id = String(kFourParts);
        project->Settings().plugins.PushBack(Move(entry));
        REQUIRE(project->SaveSettings().IsOk());
    }

    foundation::runtime::PluginManifest manifest;
    manifest.id = String(kFourParts);
    manifest.version = String(u8"1.0");
    manifest.engineVersion = String(engine::project::kEngineVersionString);
    for (foundation::runtime::PluginPartKind kind : foundation::runtime::kPluginPartKinds)
        manifest.parts.PushBack(foundation::runtime::PluginManifestPart{String(foundation::runtime::PluginPartKindName(kind))});
    manifest.platforms.PushBack(foundation::runtime::PluginPlatform{String(GetHostPlatformName())});
    MemoryStream xml;
    REQUIRE(foundation::runtime::WritePluginManifest(manifest, xml).IsOk());
    Array<byte> text;
    for (byte b : xml.Bytes())
        text.PushBack(b);
    text.PushBack(byte{0});
    const foundation::runtime::PluginPartEntryFn parts[] = {
        &Part<foundation::runtime::PluginPartKind::Engine>, &Part<foundation::runtime::PluginPartKind::Pipeline>,
        &Part<foundation::runtime::PluginPartKind::Tooling>, &Part<foundation::runtime::PluginPartKind::Editor>};
    const foundation::runtime::LinkedPlugin linked[] = {{reinterpret_cast<const char8_t*>(text.Data()), parts, 4}};

    StubHost host;
    engine::runtime::DefaultApplication embedded;
    embedded.Configure(host);
    EditorContext context{DefaultAllocator()};
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    EditorCookService cook;
    ThumbnailService thumbnails;
    app::EditorSession::Services services;
    services.context = &context;
    services.cook = &cook;
    services.builders = &builders;
    services.thumbnails = &thumbnails;
    services.embeddedHost = &host;
    services.embeddedApp = &embedded;
    services.runtime = &host.Subsystems(); // whose scenes a reload captures and restores
    services.linkedPlugins = Span<const foundation::runtime::LinkedPlugin>(linked, 1);
    app::AssetPageServicesSource pageServices;
    services.pageServices = &pageServices;
    g_partLog.Clear();
    g_contextSeen = nullptr;
    g_pageServicesSeen = nullptr;
    {
        app::EditorSession session(DefaultAllocator(), Move(services));
        REQUIRE(session.Open(dir.AsView(), app::EditorSession::OpenOptions{}));
        REQUIRE(context.Plugins() != nullptr);
        CHECK(context.Plugins() == embedded.Plugins());
        CHECK(context.Plugins()->Role() == foundation::runtime::HostRole::Editor);
        CHECK(context.Plugins()->IsLoaded(kFourParts));
        REQUIRE(g_partLog.Size() == 4u);
        CHECK(g_partLog[0] == String(u8"load:Engine"));
        CHECK(g_partLog[3] == String(u8"load:Editor"));
        CHECK(g_contextSeen == &context);
        CHECK(g_pageServicesSeen == &pageServices); // what its pages are made with
        REQUIRE(g_pipelineSeen != nullptr); // a Pipeline part adds to the editor's registries
        CHECK(g_pipelineSeen->Registries().builders == &builders);
        CHECK(g_pipelineSeen->Registries().importers == &context.Importers());

        // A page's own scene, registered as a preview registers its scenes: the reload captures and
        // restores it with the rest. The page hears of it once the scene is back, and finds its
        // entity again by its id; the handle it took at the start names nothing now.
        auto* scenes = host.Subsystems().GetSubsystem<engine::scene::SceneSubsystem>();
        REQUIRE(scenes != nullptr);
        foundation::scene::SceneManager previews(DefaultAllocator());
        scenes->RegisterManager(&previews);
        foundation::scene::Scene* preview = previews.CreateScene(u8"probe.preview");
        REQUIRE(preview != nullptr);
        auto* page = static_cast<RestoredPage*>(context.AdoptPage(MakeUnique<RestoredPage>(DefaultAllocator(), *preview)));
        REQUIRE(page != nullptr);
        session.ReloadPlugins();
        CHECK(context.Plugins() != nullptr);
        CHECK(page->restores == 1u);
        CHECK_FALSE(preview->IsValid(page->taken));
        REQUIRE(preview->IsValid(page->found));
        CHECK(preview->GetEntityId(page->found) == page->id);
        context.ClosePage(page);
        scenes->UnregisterManager(&previews);
        g_partLog.Clear(); // the reload unloaded and loaded again; what follows is the close
        session.Close();
        CHECK(context.Plugins() == nullptr);
        CHECK(embedded.Plugins() == nullptr);
        REQUIRE(g_partLog.Size() == 4u);
        CHECK(g_partLog[0] == String(u8"unload:Editor")); // the reverse of the load
    }
    context.Tasks().Finish();
    embedded.OnShutdown(host);
    (void)RemoveDirectoryRecursive(dir.AsView());
}

TEST_CASE("editor session: each cook's reload asks for the references it revealed that wait for the cook, once, until a round adds none")
{
    Random rng(11);
    const Guid terrain = Guid::Generate(rng);
    const Guid weights = Guid::Generate(rng);
    const Guid albedo = Guid::Generate(rng);
    const Guid deleted = Guid::Generate(rng); // a reference with no source: it never waits for the cook
    const auto waits = [&](const Guid& id) { return id != deleted; };

    app::ReferenceCookRounds rounds{DefaultAllocator()};

    // The page's first bind: only the terrain is known, and the deleted reference does not cook.
    Array<Guid> unresolved;
    unresolved.PushBack(terrain);
    unresolved.PushBack(deleted);
    Array<Guid> next = rounds.Next(Span<const Guid>{unresolved.Data(), unresolved.Size()}, waits);
    REQUIRE(next.Size() == 1u);
    CHECK(next[0] == terrain);

    // The terrain cooked and reloaded: its product names the weights and the albedo.
    unresolved.Clear();
    unresolved.PushBack(weights);
    unresolved.PushBack(albedo);
    unresolved.PushBack(deleted);
    next = rounds.Next(Span<const Guid>{unresolved.Data(), unresolved.Size()}, waits);
    REQUIRE(next.Size() == 2u);
    CHECK(next[0] == weights);
    CHECK(next[1] == albedo);

    // The albedo's cook made no product: it is not asked for again, and the rounds end.
    unresolved.Clear();
    unresolved.PushBack(albedo);
    CHECK(rounds.Next(Span<const Guid>{unresolved.Data(), unresolved.Size()}, waits).IsEmpty());

    // A later cook starts the rounds over: the albedo may be asked for once more.
    next = rounds.Next(Span<const Guid>{unresolved.Data(), unresolved.Size()}, waits);
    REQUIRE(next.Size() == 1u);
    CHECK(next[0] == albedo);
}
