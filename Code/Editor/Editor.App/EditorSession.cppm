// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::App - :session partition.
//
// EditorSession: the project the editor has open, kept out of the application. Opening one (or,
// from the command line, scaffolding a bare folder into one) sets up what lives as long as the
// project: the context's project, the per-project editor store (dock layout, favorites, open
// pages), the resources over its cooked database attached to the embedded runtime, its plugins
// (those this editor links and its own packages, reloaded on request), the cook service and the hooks the context reaches it through, the thumbnails, and the
// game UI's defaults. It also records the open in the user's project registry and seeds a new
// project's starter content. Closing takes these down in reverse order. What the views do at
// those moments (the pages, the layout, the MCP host) goes through the hooks the application
// gives it.
module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module editor.app:session;

import foundation.core;
import foundation.content;
import foundation.fonts;
import foundation.fonts.resource; // Font (the game UI's default and other fonts)
import foundation.resource;
import foundation.runtime;
import foundation.runtime.client; // IApplicationHost
import foundation.settings;
import pipeline.core;
import pipeline.importer; // PipelinePluginServices (a plugin's builders, importers, creators)
import engine.project;    // kProjectCacheDir
import engine.defaultapp; // the embedded game application
import engine.gui;        // GuiSubsystem (the engine GUI's fonts and sheets)
import editor.core;
import editor.mcp;        // SourceAssetTypesFor
import editor.preview;    // ThumbnailStage (the GPU half of the thumbnails)
import foundation.scene;
import foundation.scene.resource; // SceneSnapshot (the reload's scene bracket)
import engine.scene;              // SceneSubsystem (the live scenes a reload carries across)
import :layout; // the per-project store's sections and files
import :asset_page; // AssetPageServicesSource (what a plugin's pages are made with)

using namespace foundation::core;

export namespace editor::app
{
    /// The references the cook reaches one round at a time. A reference held inside a product is
    /// known only once that product is built and loaded, so each cook can reveal references no
    /// earlier one could see (a terrain's splat weights, held by its product). After each cook's
    /// reload, Next takes the references still unresolved and answers those that wait for the
    /// cook and no round has asked for yet: they cook next. The rounds end when one adds nothing
    /// new, and then they start over, so a later cook may ask again. An id asked for that still has
    /// no product after its cook is not asked for again in the same rounds.
    class ReferenceCookRounds
    {
    public:
        explicit ReferenceCookRounds(IAllocator& allocator) noexcept : m_allocator(allocator), m_asked(allocator) {}

        [[nodiscard]] Array<Guid> Next(Span<const Guid> unresolved, const Function<bool(const Guid&)>& waitsForCook)
        {
            Array<Guid> fresh(m_allocator);
            for (const Guid& id : unresolved)
            {
                if (m_asked.Contains(id) || !waitsForCook(id))
                    continue;
                (void)m_asked.Insert(id);
                fresh.PushBack(id);
            }
            if (fresh.IsEmpty())
                m_asked.Clear();
            return fresh;
        }

    private:
        IAllocator& m_allocator;
        HashSet<Guid> m_asked;
    };

    class EditorSession
    {
    public:
        /// The services it works with: the application's services, the embedded runtime the project's
        /// resources attach to, and what the application does when a project opens or closes.
        struct Services
        {
            editor::EditorContext* context = nullptr;
            editor::EditorCookService* cook = nullptr;
            pipeline::BuilderRegistry* builders = nullptr;
            editor::ThumbnailService* thumbnails = nullptr;
            foundation::settings::Settings* userSettings = nullptr;
            editor::ProjectManagerController* projects = nullptr;
            foundation::runtime::SubsystemManager* runtime = nullptr;
            foundation::runtime::IApplicationHost* embeddedHost = nullptr;
            engine::runtime::DefaultApplication* embeddedApp = nullptr;
            /// The plugins this editor links; each project's enabled ones load with it.
            Span<const foundation::runtime::LinkedPlugin> linkedPlugins;
            /// What the project's plugins' Tooling parts add their MCP tools through (null: none).
            editor::mcp::McpPluginServices* pluginTools = nullptr;
            /// What the project's plugins' Tooling parts add their export hooks through (null: none).
            editor::ExportPluginServices* exportHooks = nullptr;
            /// What a plugin's Editor part makes its asset pages with, as the editor's own pages do
            /// (null: none, and a plugin's pages are not made).
            AssetPageServicesSource* pageServices = nullptr;
            /// Called when the project's plugin host changed (made at open, remade at a reload, gone
            /// at close), so what holds it follows (the MCP host's session).
            Function<void(foundation::runtime::PluginHost*)> pluginsChanged;
            /// Seeds a new project's starter content (the executable composes it); null: none.
            Function<void(editor::EditorContext&, editor::EditorProject&)> seedNewProject;
            /// Called when the project has opened and its services are up: the application brings
            /// up its views (the MCP host, the pages, the layout).
            Function<void(editor::EditorProject&)> opened;
            /// Called when the project is about to close, with its services still up, so the views
            /// close first.
            Function<void()> closing;
            /// Called when a cook finishes (its summary is on the cook service), so the views
            /// refresh and the user is told.
            Function<void()> cookFinished;
            /// Captures the views' state into the store before it is written (the dock's layout).
            Function<void(foundation::settings::Settings&)> captureState;
        };

        EditorSession(IAllocator& allocator, Services services) : m_allocator(allocator), m_services(Move(services)), m_referenceRounds(allocator) {}
        EditorSession(const EditorSession&) = delete;
        EditorSession& operator=(const EditorSession&) = delete;
        ~EditorSession() { Close(); }

        struct OpenOptions
        {
            /// A folder with no project becomes one (the command line's fallback; the manager
            /// scaffolds only through its New Project flow).
            bool scaffold = false;
            String scaffoldName{u8"Untitled"};
            /// Hears how many source assets the open's scan has read, as it reads them.
            Function<void(usize)> onScanned;
            /// The script languages a project this open makes enables (their plugin ids); they must
            /// outlive the open.
            Span<const StringView> scaffoldLanguages{editor::kNewProjectLanguages};
            /// Seeds the starter content into a project this open created.
            bool seed = false;
        };

        /// Opens the project in `directory`; false (reported on the status line) when there is
        /// none there and none may be made.
        bool Open(StringView directory, const OpenOptions& options)
        {
            editor::EditorContext& context = *m_services.context;
            if (directory.IsEmpty())
            {
                context.SetStatus(u8"No project directory - pass one on the command line.");
                return false;
            }
            Close();
            bool seed = false;
            const auto scanned = [&options](usize count)
            {
                if (options.onScanned)
                    options.onScanned(count);
            };
            m_project = editor::EditorProject::Open(editor::EditorRootAllocator(), directory, scanned);
            if (!m_project && options.scaffold)
                if (editor::EditorProject::Create(editor::EditorRootAllocator(), directory, options.scaffoldName.AsView(), options.scaffoldLanguages).IsOk())
                {
                    m_project = editor::EditorProject::Open(editor::EditorRootAllocator(), directory, scanned);
                    seed = m_project && options.seed;
                }
            if (!m_project)
            {
                context.SetStatus(Format(u8"Failed to open project: {}", directory).AsView());
                return false;
            }
            editor::EditorProject& project = *m_project;
            context.SetProject(&project);
            LoadPlugins(project, context);
            // Every type the project's files are read as is registered now.
            project.PlaceAllFiles();
            (void)project.NameBehaviorsByKey(); // after the files are in place: a project made when code was assets
            (void)project.UpgradeAssets();      // assets saved in an older shape: never in a cook
            ConfigureThumbnails(directory);
            {
                // What the open-time header scans read: how many envelopes, in files of how many bytes.
                const auto& source = project.SourceDb().LastScanStats();
                const auto& cooked = project.CookedDb().LastScanStats();
                LOG_INFO(u8"Editor", u8"project open scan: sources {} envelopes in {} KB of files, cooked {} envelopes in {} KB of files",
                         static_cast<u64>(source.envelopes), source.bytesOpened / 1024, static_cast<u64>(cooked.envelopes),
                         cooked.bytesOpened / 1024);
            }
            OpenProjectStore();
            AttachResources();
            // The GPU half of the thumbnails, made once the resources exist (the stage keeps them; a
            // null one stalls every queued job), on the embedded host whose context holds the scene
            // and render subsystems. It is torn down before the service resets, so a job in flight
            // unstages.
            if (m_services.embeddedHost != nullptr && m_services.thumbnails != nullptr)
                m_thumbnailStage = MakeUnique<editor::ThumbnailStage>(m_allocator, *m_services.embeddedHost, *m_services.thumbnails, m_resources.Get());
            ReportPluginsNotLoaded(project, context);
            if (m_services.embeddedApp != nullptr)
                m_services.embeddedApp->SetContentDatabase(&project.SourceDb()); // scripted scene loads read the sources
            ApplyGameUiDefaults();
            if (m_services.embeddedApp != nullptr && m_services.embeddedApp->GUI() != nullptr && project.Settings().defaultUiFontId.IsNil() &&
                HasFontAssets(project.SourceDb().RootGroup()))
                // A project with fonts and no default draws with the built-in one: name the setting.
                LOG_INFO(u8"UI", u8"the project has fonts but none is the default UI font, so game UI text draws with the built-in "
                                 u8"font; set Project Settings > Default UI font to use one of them");
            EditorSession* self = this;
            context.OnProjectSettingsChanged = [self]() { self->ApplyGameUiDefaults(); };
            StartCook();

            if (m_services.opened)
                m_services.opened(project);
            if (m_services.projects != nullptr)
            {
                m_services.projects->NoteOpened(directory, project.Name(), project.Settings().engineVersion.AsView());
                if (m_services.userSettings != nullptr)
                    (void)editor::SaveEditorSettingsToUserData(*m_services.userSettings);
            }
            if (seed && m_services.seedNewProject)
            {
                m_services.seedNewProject(context, project);
                (void)project.SaveSettings(); // the seed set the manifest's defaults
                m_services.cook->RequestCook(false);
                context.SetStatus(u8"Project created with starter content.");
            }
            else
                context.SetStatus(Format(u8"Project: {}  ({})", project.Name(), project.Directory()).AsView());
            return true;
        }

        /// Loads the plugins the project enables into the embedded runtime's plugin host, before
        /// anything reads their types (the resources, the pages): those this editor links, and the
        /// project's own packages from copies of their development build (a shared editor loads
        /// them; a static one refuses them). Their Engine, Pipeline, Tooling and Editor parts load,
        /// each part given the editor's context. Without an embedded runtime no plugin loads.
        void LoadPlugins(editor::EditorProject& project, editor::EditorContext& context)
        {
            if (m_services.embeddedApp == nullptr)
                return;
            foundation::runtime::PluginHost* plugins = m_services.embeddedApp->CreatePluginHost(foundation::runtime::HostRole::Editor);
            if (plugins == nullptr)
                return;
            (void)plugins->Provide(context);
            if (m_services.pageServices != nullptr)
                (void)plugins->Provide(*m_services.pageServices);
            if (!m_pipelinePlugins)
                m_pipelinePlugins = MakeUnique<pipeline::PipelinePluginServices>(
                    m_allocator, m_allocator, pipeline::PipelineRegistries{m_services.builders, &context.Importers(), &context.Creators()});
            (void)m_pipelinePlugins->Attach(*plugins);
            if (m_services.pluginTools != nullptr)
                (void)m_services.pluginTools->Attach(*plugins);
            if (m_services.exportHooks != nullptr)
                (void)m_services.exportHooks->Attach(*plugins);
            context.SetExportHooks(m_services.exportHooks);
            // One folder per load, so a package's parts land together and find each other there.
            ++m_stageGeneration;
            // The enabled plugins' content, linked into the source database (a plugin turned on or
            // off since the project opened comes or goes with its records).
            (void)project.RelinkPluginContent();
            engine::project::AddProjectPackages(*plugins, project.Directory(), project.Settings(), m_allocator,
                                                [this, &project](StringView library) { return StageLibrary(project, library); });
            (void)engine::project::LoadProjectPlugins(*plugins, m_services.linkedPlugins, project.Settings());
            // The loaded packages' Data/ over the data mount, off again with the plugin host.
            m_services.embeddedApp->LayProjectPluginData(project.Directory(),
                                                         Span<const foundation::runtime::EnabledPlugin>(project.Settings().plugins.Data(),
                                                                                                        project.Settings().plugins.Size()));
            context.SetPlugins(plugins);
            if (m_services.pluginsChanged)
                m_services.pluginsChanged(plugins);
        }

        /// Reloads the project's plugins, its packages as last built (Project > Build Project
        /// Plugins). Every game run stops, every live scene is captured, the plugins unload and load
        /// again, and the scenes are restored, their components rehydrating through the plugins'
        /// registrations; the scenes are restored whatever loads, so they are never left stripped.
        void ReloadPlugins()
        {
            editor::EditorContext& context = *m_services.context;
            if (!m_project || m_services.embeddedApp == nullptr)
            {
                context.Notify(editor::NoticeKind::Info, u8"No project is open.");
                return;
            }
            for (const UniquePtr<editor::EditorPage>& open : context.OpenPages())
                if (editor::IGameRunPage* run = editor::ServiceOf<editor::IGameRunPage>(open.Get()))
                    run->StopRun();
            struct SceneBracket
            {
                foundation::scene::Scene* scene;
                UniquePtr<foundation::scene::SceneSnapshot> snapshot;
            };
            Array<SceneBracket> brackets;
            if (m_services.runtime != nullptr)
                if (auto* scenes = m_services.runtime->GetSubsystem<engine::scene::SceneSubsystem>())
                    scenes->Registry().ForEachScene(
                        [&](foundation::scene::Scene& scene)
                        {
                            SceneBracket b{&scene, foundation::scene::SceneSnapshot::Capture(scene)};
                            if (b.snapshot)
                                brackets.PushBack(Move(b));
                        });
            context.SetPlugins(nullptr);
            m_services.embeddedApp->DestroyPluginHost(/*closeLibraries*/ false);
            LoadPlugins(*m_project, context);
            for (SceneBracket& b : brackets) // after the plugins, so their components rehydrate
                if (!b.snapshot->Restore(*b.scene, m_resources.Get()).IsOk())
                    LOG_ERROR(u8"Editor", u8"plugin reload: scene '{}' failed to restore", b.scene->Name());
            for (const UniquePtr<editor::EditorPage>& open : context.OpenPages())
                open->OnScenesRestored();
            const foundation::runtime::PluginHost* plugins = context.Plugins();
            const bool refused = plugins == nullptr || !plugins->Report().refused.IsEmpty();
            context.Notify(refused ? editor::NoticeKind::Warning : editor::NoticeKind::Success,
                           refused ? u8"Plugins reloaded; some did not load (see Console)." : u8"Plugins reloaded.");
        }

        /// A copy of a package's built library to load (Windows holds a loaded library open against
        /// the next build's write, and a reload must map a fresh path): under a numbered folder in
        /// the project's cache. Empty (logged) when it cannot be read or written.
        ///
        /// The folder is numbered, not the file. A package's parts import each other by filename,
        /// and a renamed copy does not answer to the name in a dependent's import table: the
        /// loader would go looking for `NativeSample.Pipeline.dll` while the staged copy sat there
        /// as `2-NativeSample.Pipeline.dll`, find whatever stood beside the executable, and load a
        /// second one - or, where nothing stood there, fail to load the dependent at all. Keeping
        /// the filenames and giving each reload its own folder answers both: the name matches, and
        /// the folder is the fresh path the next build needs. It is the directory the loader
        /// searches first, through LOAD_WITH_ALTERED_SEARCH_PATH (sys::LibraryOpen).
        [[nodiscard]] String StageLibrary(const editor::EditorProject& project, StringView library)
        {
            Result<Array<byte>> bytes = ReadFile(library, m_allocator);
            if (!bytes.HasValue())
            {
                // The build names its libraries at configure time and makes them at the end, so a
                // build still running is the usual reason one is missing. Saying "build them
                // first" alone tells whoever is waiting on that build to do what they are doing.
                LOG_ERROR(u8"Editor",
                          u8"plugin library '{}' cannot be read - if Project > Build Project "
                          u8"Plugins is running, wait for it to finish; otherwise run it",
                          library);
                return String{};
            }
            const String hotDir =
                PathJoin(project.Directory(),
                         Format(u8"{}/plugins-hot/{}", engine::project::kProjectCacheDir, m_stageGeneration).AsView());
            (void)CreateDirectories(hotDir.AsView());
            const String staged = PathJoin(hotDir.AsView(), PathFilename(library));
            if (!WriteFile(staged.AsView(), Span<const byte>{bytes.Value().Data(), bytes.Value().Size()}).IsOk())
            {
                LOG_ERROR(u8"Editor", u8"plugin library '{}' cannot be staged at '{}'", library, staged);
                return String{};
            }
            return staged;
        }

        /// Tells the user which of the project's plugins did not load here (missing or refused), each
        /// with why in the log; their entries and settings are kept as written.
        static void ReportPluginsNotLoaded(editor::EditorProject& project, editor::EditorContext& context)
        {
            String names;
            for (const foundation::runtime::EnabledPlugin& entry : project.Settings().plugins)
            {
                const engine::project::PluginStatus status = engine::project::PluginStatusOf(entry, context.Plugins(), project.Allocator());
                if (status.state != engine::project::PluginState::Missing && status.state != engine::project::PluginState::Refused)
                    continue;
                if (context.Plugins() == nullptr) // a host logged its own refusals as it loaded
                    LOG_WARNING(u8"Editor", u8"{}; its entry and settings are kept as written", status.reason);
                names += names.IsEmpty() ? u8"" : u8", ";
                names += entry.id.AsView();
            }
            if (!names.IsEmpty())
                context.Notify(editor::NoticeKind::Warning,
                               Format(u8"Plugins not loaded: {} (the Console says why; their settings are kept).", names).AsView());
        }

        /// Closes the project: the views first (the hook), then the cook, the thumbnails, the
        /// resources, the plugins and the store, the project last.
        void Close()
        {
            if (!m_project)
                return;
            editor::EditorContext& context = *m_services.context;
            SaveStore(); // the views' state, while they are up
            // The pages close next, and a page saves its own state as it closes (a scene saves its
            // view), which requests a save. That save writes what the pages add without capturing
            // the views again; otherwise the open pages would be recorded as they close, and the
            // last one would leave none to reopen.
            m_closingViews = true;
            if (m_services.closing)
                m_services.closing();
            m_closingViews = false;
            // The editor's long work reads the project (an export, an import's writes, a preview): what
            // waits is dropped and what runs is told to stop and waited for, before the project goes.
            context.Tasks().CancelAll();
            context.Tasks().Finish();
            m_services.cook->Shutdown(); // joins a cook in flight before the databases go
            m_services.cook->OnContentChanged = {};
            m_services.cook->OnSourcesSwept = {};
            m_codeFolders.Reset(); // after the pool's work, which may hold it
            m_thumbnailStage.Reset(); // unstages and drops its GPU objects while the renderer lives
            m_services.thumbnails->Reset();
            context.OnCookRequested = {};
            context.CookBusy = {};
            context.OnFavoritesChanged = {};
            context.OnProjectSettingsChanged = {};
            if (m_services.embeddedApp != nullptr)
            {
                m_services.embeddedApp->AttachResourceManager(nullptr, *m_services.embeddedHost);
                m_services.embeddedApp->SetContentDatabase(nullptr); // the sources go with the project
            }
            context.SetResources(nullptr);
            if (m_project)
                m_project->ResourceDb().SetFallthrough({}); // the view's predicate asks the manager, which goes next
            m_resources.Reset();
            // The project's plugins after what may hold their types (the resources), before the project.
            context.SetPlugins(nullptr);
            if (m_services.embeddedApp != nullptr)
                m_services.embeddedApp->DestroyPluginHost();
            if (m_services.pluginsChanged)
                m_services.pluginsChanged(nullptr);
            context.SetProjectEditorSettings(nullptr);
            context.OnProjectEditorSettingsSaveRequested = {};
            m_store.Reset();
            context.SetProject(nullptr);
            m_project.Reset();
            m_behaviorCheck = editor::NamedBehaviorCheck{}; // the next project is checked afresh
            context.SetStatus(u8"Project closed.");
        }

        /// Sets the embedded runtime's host and application once they are up (the application
        /// starts them after this object is made).
        void SetEmbedded(foundation::runtime::IApplicationHost* host, engine::runtime::DefaultApplication* app) noexcept
        {
            m_services.embeddedHost = host;
            m_services.embeddedApp = app;
        }

        [[nodiscard]] editor::EditorProject* Project() const noexcept { return m_project.Get(); }
        /// The project's code folders as they are on disk (the Assets panel's Code and Plugins
        /// nodes); null with no project, or until their first walk has ended.
        [[nodiscard]] const editor::CodeTree* Code() const noexcept { return m_codeFolders ? m_codeFolders->Tree() : nullptr; }
        /// Once a frame: the code folders' own watch.
        void UpdateCodeFolders()
        {
            if (m_codeFolders)
                m_codeFolders->Update();
        }
        /// The per-project editor store (dock layout, favorites, open pages); null with no project.
        [[nodiscard]] foundation::settings::Settings* Store() const noexcept { return m_store.Get(); }
        [[nodiscard]] foundation::resource::ResourceManager* Resources() const noexcept { return m_resources.Get(); }
        /// The thumbnails' GPU stage while a project is open with a renderer's runtime: the
        /// application stages a job each frame and renders it in the scene renderer's bracket.
        [[nodiscard]] editor::ThumbnailStage* Stage() const noexcept { return m_thumbnailStage.Get(); }

        /// Writes the per-project store, capturing the views' state into it first (except while
        /// they close, since their state is already in it).
        void SaveStore()
        {
            if (!m_project || !m_store)
                return;
            if (m_services.captureState && !m_closingViews)
                m_services.captureState(*m_store);
            (void)SaveProjectEditorSettings(*m_store, m_project->EditorStateRoot().AsView());
        }

        /// Applies the game UI's defaults from the project's settings: its theme, its default and
        /// other fonts, the engine GUI's sheets. It runs again after every cook and settings save,
        /// so a bind that misses (a fresh checkout, nothing cooked yet) recovers then.
        void ApplyGameUiDefaults()
        {
            engine::runtime::DefaultApplication* app = m_services.embeddedApp;
            if (!m_project || !m_resources || app == nullptr)
                return;
            // Bind only once cooked: binding a product that is not there yet warns of a broken reference.
            foundation::content::ContentDatabase& cooked = m_project->CookedDb();
            const auto ready = [&cooked](const Guid& id) { return !id.IsNil() && cooked.GetInstance(id) != nullptr; };
            const Guid fontId = m_project->Settings().defaultUiFontId;
            const foundation::fonts::Font* defaultFont = nullptr;
            if (ready(fontId))
                if (auto font = m_resources->Bind<foundation::fonts::Font>(fontId))
                    defaultFont = font.Get();
            // The other UI fonts, each a family beside the default. Always set, so a font removed
            // from the list leaves the game UI too.
            Array<const foundation::fonts::Font*> extras;
            for (const Guid& id : m_project->Settings().uiFontIds)
                if (ready(id))
                    if (auto extra = m_resources->Bind<foundation::fonts::Font>(id))
                        extras.PushBack(extra.Get());
            const Span<const foundation::fonts::Font* const> extraSpan(extras.Data(), extras.Size());
            if (app->GUI() != nullptr)
            {
                app->GUI()->SetFonts(defaultFont, extraSpan);
                const Array<Guid>& sheets = m_project->Settings().guiStyleSheetIds;
                app->GUI()->SetStyleSheets(Span<const Guid>(sheets.Data(), sheets.Size()));
                app->GUI()->SetScreenReference(m_project->Settings().guiReferenceWidth, m_project->Settings().guiReferenceHeight);
            }
        }

    private:
        // Whether the sources hold a font anywhere.
        [[nodiscard]] static bool HasFontAssets(foundation::content::Group* group)
        {
            if (group == nullptr)
                return false;
            for (foundation::content::Instance* instance : group->Instances())
                if (instance->TypeName() == StringView(u8"FontAsset"))
                    return true;
            for (foundation::content::Group* child : group->Groups())
                if (HasFontAssets(child))
                    return true;
            return false;
        }

        void ConfigureThumbnails(StringView directory)
        {
            const String thumbsDir = Format(u8"{}/{}/thumbs", directory, engine::project::kProjectCacheDir);
            (void)CreateDirectory(thumbsDir.AsView());
            editor::EditorProject* project = m_project.Get();
            editor::EditorCookService* cook = m_services.cook;
            m_services.thumbnails->Configure(
                thumbsDir.AsView(),
                Function<foundation::content::Instance*(const Guid&)>{[project](const Guid& id) { return project->SourceDb().GetInstance(id); }},
                &m_services.context->Tasks(), m_services.context->LightLane(),
                Function<u64(const Guid&)>{[cook](const Guid& id) { return cook->RecipeHashFor(id); }},
                m_project->SourcesRoot().AsView());
            // A scene's or a prefab's thumbnail is named by the recipe hashes of what it shows, which
            // read 0 while a cook runs: it waits for the cook rather than file under a passing name.
            m_services.thumbnails->SetCookBusy([cook]() { return cook->IsReady() && !cook->IsIdle(); });
        }

        // Opens the per-project store; it is absent on a fresh project, whose sections then read
        // as defaults.
        void OpenProjectStore()
        {
            editor::EditorContext& context = *m_services.context;
            m_store = MakeUnique<foundation::settings::Settings>(m_allocator, m_allocator);
            const Status loaded = LoadProjectEditorSettings(*m_store, m_project->EditorStateRoot().AsView());
            if (!loaded.IsOk() && loaded.Code() != ErrorCode::NotFound)
                // A partial load aborted at a section it could not make; a later save would rewrite
                // the file from what is left, losing the layout, favorites or open pages.
                LOG_ERROR(u8"Editor",
                          u8"editor.project.settings.xml load FAILED (partial store) - check for unregistered section types; later "
                          u8"saves may drop sections");
            context.SetProjectEditorSettings(m_store.Get());
            EditorSession* self = this;
            context.OnProjectEditorSettingsSaveRequested = [self]() { self->SaveStore(); };
            ApplyFavorites(context, *m_store);
            context.OnFavoritesChanged = [self]()
            {
                if (self->m_project && self->m_store)
                {
                    CaptureFavorites(*self->m_services.context, *self->m_store);
                    self->m_services.context->RequestProjectEditorSettingsSave();
                }
            };
        }

        // Attaches the project's resources to the embedded runtime (which registers the engine's
        // factories into it), decoding on the editor's task pool. They read the project's cooked
        // products and, beneath them, the authored records a factory here declares (a prefab), which
        // only the sources hold: the manager answers which, from its factories at each lookup, and
        // Close takes that answer back before the manager goes.
        void AttachResources()
        {
            foundation::content::LayeredContentDatabase& view = m_project->ResourceDb();
            m_resources = MakeUnique<foundation::resource::ResourceManager>(m_allocator, m_allocator, view,
                                                                             &m_services.context->Tasks());
            foundation::resource::ResourceManager* resources = m_resources.Get();
            view.SetFallthrough([resources](StringView ns, StringView name) { return resources->ReadsAuthoredRecord(ns, name); });
            // An asset with a source and no product yet (an uncooked project's first open) waits for
            // the cook: the page that binds it says so once (EditorPages::CookMissing) instead of a
            // warning per reference. A reference to no source at all still warns.
            editor::EditorProject* project = m_project.Get();
            m_resources->SetAwaitsBuild([project](const Guid& id)
                                        { return project->CookedDb().GetInstance(id) == nullptr && project->SourceDb().GetInstance(id) != nullptr; });
            m_services.context->SetResources(m_resources.Get());
            if (m_services.embeddedApp != nullptr)
                m_services.embeddedApp->AttachResourceManager(m_resources.Get(), *m_services.embeddedHost);
        }

        // Starts the cook over the project and wires how the context reaches it.
        void StartCook()
        {
            editor::EditorContext& context = *m_services.context;
            editor::EditorCookService* cook = m_services.cook;
            pipeline::BuilderRegistry* builders = m_services.builders;
            cook->Initialize(*m_project, *builders);
            cook->SetTasks(&context.Tasks(), context.WatchLane()); // the watchers' sweeps off the frame
            context.OnCookRequested = [cook](bool rebuild) { cook->RequestCook(rebuild); };
            // Cook-gated starts (play waits for the cook) wait for anything in flight or a request still waiting.
            context.CookBusy = [cook]() { return cook->IsReady() && !cook->IsIdle(); };
            // A view drawn before the project was cooked (a scene's thumbnail) asks for what it shows,
            // and waits while the cook has not made it. A cook that ran and failed is not waited on.
            editor::EditorProject* project = m_project.Get();
            context.AwaitsCook = [project, cook](const Guid& id)
            {
                if (!cook->IsReady() || !cook->IsIdle())
                    return false;
                foundation::content::Instance* source = project->SourceDb().GetInstance(id);
                return source != nullptr && cook->BadgeFor(*source) == editor::CookBadge::Missing;
            };
            context.OnCookRequestedFor = [cook](Array<Guid> roots) { cook->RequestCookFor(Move(roots), false); };
            // What the settings name cooks though no record refers to it (a plugin's box sheet).
            editor::EditorContext* settingsContext = &context;
            cook->SettingsAssets = [settingsContext](Array<Guid>& out)
            {
                if (editor::EditorProject* project = settingsContext->Project())
                    engine::project::ForEachSettingAsset(project->Settings(), [&out](const PropertyInfo&, const Guid& id) { out.PushBack(id); });
                if (const foundation::runtime::PluginHost* plugins = settingsContext->Plugins())
                    engine::project::ForEachPluginSettingAsset(*plugins, [&out](StringView, const PropertyInfo&, const Guid& id) { out.PushBack(id); });
            };
            context.SourceAssetTypesOf = [builders](const TypeInfo& product) { return editor::mcp::SourceAssetTypesFor(*builders, product); };
            // The build lane's work (an export, an import's writes) reads the databases: mutations and new
            // cooks wait while it has any, as during a cook.
            editor::EditorContext* lanes = &context;
            cook->ExternalMutationLock = [lanes]() { return lanes->Tasks().IsLaneBusy(lanes->BuildLane()); };
            EditorSession* self = this;
            cook->OnCookFinished = [self]() { self->CookFinished(); };
            // What changed under Content/ outside the editor reaches the open pages, the thumbnails
            // and the asset selection; the assets view follows the database's revision.
            editor::EditorContext* told = &context;
            cook->OnContentChanged = [told](const foundation::content::ContentChanges& changes,
                                            Span<const editor::ContentWatcher::RemovedRecord> removed)
            { told->ApplyContentChanges(changes, removed); };
            // The code folders follow what the cook's sweep finds under Code/, and walk Plugins/
            // themselves.
            m_codeFolders = MakeUnique<editor::CodeFolders>(m_allocator, m_project->Directory(), m_allocator);
            m_codeFolders->Start(context.Tasks(), context.WatchLane());
            editor::CodeFolders* folders = m_codeFolders.Get();
            cook->OnSourcesSwept = [folders](Span<const String> changed) { folders->TakeSourceChanges(changed); };
        }

        // Rebuilt products swap in behind their handles (live scenes see them without reopening),
        // then the game UI binds again. A fresh checkout's first cook makes what the open-time bind
        // missed, and the bind comes after the reload because the game UI borrows the font product
        // itself.
        void CookFinished()
        {
            m_services.thumbnails->InvalidateAll(); // recipe hashes changed; unchanged thumbnails load from disk
            if (m_resources)
                for (const Guid& product : m_services.cook->LastCookedProducts())
                    (void)m_resources->Reload(product);
            ApplyGameUiDefaults();
            CookRevealedReferences();
            CheckNamedBehaviors();
            if (m_services.cookFinished)
                m_services.cookFinished();
        }

        // After the code changes, every behavior the project names is checked against it: each one
        // no file or class provides is a warning in the Console, with where it is named, and the
        // editor says how many.
        void CheckNamedBehaviors()
        {
            editor::EditorContext& context = *m_services.context;
            if (!m_project || !context.SceneRefScanner)
                return;
            editor::EditorContext* contextPtr = &context;
            const editor::SceneReferenceScanner scanner =
                [contextPtr](foundation::content::Instance& instance, foundation::content::ContentDatabase& db, editor::SceneReferences& refs)
            { (void)contextPtr->SceneRefScanner(instance, db, refs); };
            Array<editor::MissingBehavior> missing;
            if (!m_behaviorCheck.RunIfCodeChanged(*m_project, context.Plugins(), scanner, missing) || missing.IsEmpty())
                return;
            for (const editor::MissingBehavior& entry : missing)
                LOG_WARNING(u8"Editor", u8"{}", editor::DescribeMissingBehavior(entry));
            context.Notify(editor::NoticeKind::Warning,
                           Format(u8"The project names {} behavior{} its code does not provide (see Console).", missing.Size(),
                                  missing.Size() == 1 ? StringView{} : StringView(u8"s")).AsView());
        }

        // The reload just now built products that may hold references no earlier bind could see
        // (a terrain's splat weights): those with a source and no product cook next, as a page's
        // open cooks what it binds, until a round reveals nothing new.
        void CookRevealedReferences()
        {
            if (!m_resources || !m_project)
                return;
            Array<Guid> unresolved(m_allocator);
            m_resources->CollectUnresolved(unresolved);
            editor::EditorProject* project = m_project.Get();
            editor::EditorCookService* cook = m_services.cook;
            Array<Guid> roots = m_referenceRounds.Next(Span<const Guid>{unresolved.Data(), unresolved.Size()},
                                                       [project, cook](const Guid& id)
                                                       {
                                                           foundation::content::Instance* source = project->SourceDb().GetInstance(id);
                                                           return source != nullptr && cook->BadgeFor(*source) == editor::CookBadge::Missing;
                                                       });
            if (roots.IsEmpty())
                return;
            LOG_INFO(u8"Editor", u8"{} more referenced assets wait for the cook", roots.Size());
            cook->RequestCookFor(Move(roots), false);
        }

        IAllocator& m_allocator;
        Services m_services;
        ReferenceCookRounds m_referenceRounds;
        editor::NamedBehaviorCheck m_behaviorCheck; // run after the code changes (CheckNamedBehaviors)
        UniquePtr<editor::EditorProject> m_project;
        UniquePtr<foundation::settings::Settings> m_store;
        bool m_closingViews = false; // Close is closing the views: a save writes the store without capturing them
        UniquePtr<foundation::resource::ResourceManager> m_resources;
        UniquePtr<editor::ThumbnailStage> m_thumbnailStage;
        UniquePtr<editor::CodeFolders> m_codeFolders; // with the cook, from StartCook
        // What the projects' Pipeline parts add to the editor's registries, attached to each
        // project's plugin host, which goes before it.
        UniquePtr<pipeline::PipelinePluginServices> m_pipelinePlugins;
        u32 m_stageGeneration = 0; // numbers the folders the packages' libraries are staged in
    };
}
