// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::App - EditorApplication's lifecycle: configure, start the parts in order, hand each
// frame to them, shut them down in reverse. What
// each part does is its own file; what is here is the order and the wiring between them.
module;
#include "Core/Prelude.h"
#include "Profiler/Profiler.h" // PROFILE_SCOPE (compiles to nothing when disabled)
#include "Core/Log/Log.h"

module editor.app;

import foundation.core;
import foundation.shell;
import foundation.graphics;
import foundation.runtime;
import foundation.runtime.client;
import foundation.render.api;
import foundation.content;
import foundation.resource;
import foundation.settings;
import foundation.gui; // MessageBox (About)
import pipeline.core;
import script.pipeline; // ScriptLanguageCookRegistry: the script checks prepared at project open
import engine.defaultapp;
import engine.input; // the embedded runtime's scene-input policy
import engine.gui;
import editor.core;
import editor.preview; // ThumbnailStage: staged each frame, rendered in the scene bracket
import foundation.mcp; // McpServer (the layout tools added to the host)
import foundation.profiler;         // the process's store the Profiler page records
import foundation.profiler.capture; // the process's recorder (a saved capture's platform and build)
import engine.project; // ProjectSettings (a folder probed for a project)
import foundation.net.tls;          // the Samples tab's https
import foundation.net.tls.mbedtls;
import foundation.http.client;

using namespace foundation::core;

// The build identity compiled into Runtime.Client: the version About shows. Resolved at the final link.
extern "C" const char* BuildStamp();
extern "C" unsigned BuildNumber(); // defined in Runtime.Client: the build number CI stamped, 0 locally

namespace editor::app
{
    EditorApplication::EditorApplication(EditorAppConfig config)
        : m_config(Move(config)),
          // In the constructor, not at their declarations: MSVC does not take a lambda capturing
          // this in a member's brace initializer as the Function its constructor wants.
          m_pageServices(Function<AssetPageServices()>([this]() { return PageServices(); })),
          m_codeLanguages(m_editorAllocator, Function<bool(StringView, String&)>([this](StringView path, String& out) { return m_window.LoadText(path, out); })),
          m_creation(CreationServices()), m_session(m_editorAllocator, SessionServices())
    {
        editor::SetEditorRootAllocator(m_editorAllocator);
        m_context.SetThumbnails(&m_thumbnailService);
        // When a thumbnail is ready, tell the views that show thumbnails (the assets browser).
        m_thumbnailService.OnThumbnailReady = [self = this](const Guid& id) { self->m_context.NotifyThumbnailReady(id); };
    }

    EditorApplication::~EditorApplication() = default;

    EditorAssetCreation::Services EditorApplication::CreationServices()
    {
        EditorAssetCreation::Services services;
        services.context = &m_context;
        services.cook = &m_cookService;
        services.builders = &m_builders;
        EditorApplication* self = this;
        // New code opens where the Code Editor preference says, like code opened from the browser.
        services.openPage = [self](foundation::content::Instance& instance)
        {
            if (!self->m_codeOpener || !self->m_codeOpener->OpenAsset(instance))
                (void)self->m_pages->Open(instance);
        };
        return services;
    }

    EditorSession::Services EditorApplication::SessionServices()
    {
        EditorSession::Services services;
        services.context = &m_context;
        services.cook = &m_cookService;
        services.builders = &m_builders;
        services.thumbnails = &m_thumbnailService;
        services.userSettings = &m_editorSettings;
        services.projects = &m_projectManager;
        services.runtime = &m_runtimeContext;
        services.pluginsChanged = [this](foundation::runtime::PluginHost* plugins)
        {
            if (m_mcp)
                m_mcp->SetPlugins(plugins); // its session reports and edits the project's plugins
        };
        services.linkedPlugins = m_config.linkedPlugins;
        services.pluginTools = &m_mcpPluginTools;
        services.exportHooks = &m_exportHooks;
        services.pageServices = &m_pageServices;
        EditorApplication* self = this;
        services.seedNewProject = [self](editor::EditorContext& context, editor::EditorProject& project)
        {
            if (self->m_config.seedNewProject)
                self->m_config.seedNewProject(context, project);
        };
        services.opened = [self](editor::EditorProject& project)
        {
            // Restore the project's layout, else the default; the layout in place belonged to the
            // previous project.
            foundation::settings::Settings* store = self->m_session.Store();
            if (store == nullptr || !ApplyDockLayout(self->m_dock.Controller(), *store).IsOk())
                self->m_dock.ResetLayout();
            // Reopen the pages from the last session (a restored layout keeps their places), else
            // open the project's default scene.
            const auto progress = [self](StringView name, f32 done)
            { self->ReportStartup(Format(u8"Opening {}", name).AsView(), 0.72f + 0.26f * done); };
            if (store == nullptr || !self->m_pages->Restore(*store, progress))
                self->OpenDefaultScene(project);
            // Panels the layout names but nothing reopened (a Game tab, a page whose asset is
            // gone) are removed rather than left as placeholders.
            ForgetUnprovidedPanels(self->m_dock.Controller());
            // The Project panel shows the project's page; its links open assets as the pages do.
            if (self->m_window.IsOpen())
            {
                self->m_home = MakeUnique<ProjectHomeView>(self->m_editorAllocator, self->m_editorAllocator, self->m_context, &self->m_cookService,
                                                           self->m_window.LoadMarkup(ProjectHomeView::kPath));
                self->m_home->SetOnOpenAsset([self](const Guid& id) { (void)self->m_pages->Open(id); });
                self->m_home->SetOnNewScene([self]()
                {
                    for (const pipeline::AssetCreator& creator : self->m_context.Creators().All())
                        if (creator.setsDefaultScene) // the scene's creator, as File > New Scene
                        {
                            self->m_creation.CreateAndOpen(creator);
                            return;
                        }
                });
                self->m_home->SetOnShowFolder([self](StringView folder)
                {
                    if (foundation::shell::IDialogService* dialogs = self->ShellDialogs())
                        dialogs->OpenPath(folder);
                });
                self->m_home->SetOnProjectSettings([self]() { self->OpenProjectSettings(); });
                self->m_home->SetOnOpenDocs([self](StringView page)
                {
                    if (foundation::shell::IDialogService* dialogs = self->ShellDialogs())
                        dialogs->OpenPath(Format(u8"{}{}", ProjectManagerView::kDocumentationUrl, page).AsView());
                });
                self->m_dock.SetProjectContent(self->m_home->Content());
            }
            if (self->m_export)
                self->m_export->SetProject(&project);
            self->m_creation.SetProject(&project);
            if (self->m_mcp)
                (void)self->m_mcp->Start(project); // the agent surface over this project, if enabled
            // The script checks' engines, built now on a worker: registering the engine's API in
            // one takes about half a second, which the first script page opened would wait for.
            (void)self->m_context.Tasks().Submit(
                u8"Prepare script checks", [](TaskContext&) -> Status
                {
                    pipeline::ScriptLanguageCookRegistry::Get().PrepareChecks();
                    return Status{};
                },
                {}, self->m_context.LightLane());
            // The Code folder's declarations follow the engine (and the plugins loaded) from the
            // engines just prepared.
            self->KeepCodeTooling(true);
            // Log lines name the project's files and assets: they become links.
            editor::EditorContext* context = &self->m_context;
            self->m_logRecognizers.PushBack(context->LogRecognizers().Add(editor::SourcePathRecognizer(PathAbsolute(project.Directory()).AsView())));
            self->m_logRecognizers.PushBack(context->LogRecognizers().Add(editor::AssetIdRecognizer(
                [context](const Guid& id) { return context->Project() != nullptr && context->Project()->SourceDb().GetInstance(id) != nullptr; })));
        };
        services.closing = [self]()
        {
            for (const u64 recognizer : self->m_logRecognizers)
                self->m_context.LogRecognizers().Remove(recognizer);
            self->m_logRecognizers.Clear();
            self->m_dock.SetProjectContent({}); // show the welcome again
            self->m_home.Reset();
            self->m_pages->CloseAll(); // close them while the project's services still live
            if (self->m_mcp)
                self->m_mcp->Stop(u8"the project closed"); // no agent call may run against services that are going away; one waiting is told why
            if (self->m_export)
                self->m_export->SetProject(nullptr);
            self->m_creation.SetProject(nullptr);
        };
        services.captureState = [self](foundation::settings::Settings& store)
        {
            CaptureDockLayout(self->m_dock.Controller(), store);
            self->m_pages->Capture(store);
        };
        services.cookFinished = [self]()
        {
            // Failures stay until dismissed (the Console has the log); a cook of nothing says nothing.
            // Skipped assets are no fault: their plugin is not loaded, which the Console names.
            const usize failed = self->m_cookService.LastCookSummary().failed;
            const usize cooked = self->m_cookService.LastCookSummary().cooked;
            const usize skipped = self->m_cookService.LastCookSummary().skipped;
            if (failed > 0)
                self->ShowToast(editor::NoticeKind::Error, Format(u8"Cook: {} failed, {} cooked (see Console).", failed, cooked).AsView());
            else if (skipped > 0)
                self->ShowToast(editor::NoticeKind::Info,
                                Format(u8"Cook: {} cooked, {} skipped: their plugin is not loaded (see Console).", cooked, skipped).AsView());
            else if (cooked > 0)
                self->ShowToast(editor::NoticeKind::Success, Format(u8"Cook finished: {} asset(s).", cooked).AsView());
        };
        return services;
    }

    void EditorApplication::Configure(runtime::IApplicationHost& host)
    {
        if (m_config.configureEngine)
            m_config.configureEngine(host);
    }

    void EditorApplication::ReportStartup(StringView status, f32 progress)
    {
        if (m_starting && m_config.startupProgress)
            m_config.startupProgress(status, progress);
    }

    void EditorApplication::LoadEditorSettings()
    {
        editor::RegisterEditorSettingsTypes();
        editor::RegisterProjectRegistryTypes(); // the manager's recent projects
        editor::RegisterMcpFolderTypes();       // the user's answers on a project's MCP folders
        RegisterEditorProjectSettingsTypes();   // the per-project store's sections
        // NotFound is a first run; a file that does not read is set aside and logged by the load.
        (void)editor::LoadEditorSettingsFromUserData(m_editorSettings);
        // The Android SDK and JDK an export runs, as Preferences names them.
        if (const editor::EditorExportSettings* exportSettings = m_editorSettings.Find<editor::EditorExportSettings>())
            editor::ApplyExportToolEnvironment(*exportSettings, m_inheritedTools);
    }

    void EditorApplication::PlaceMainWindow(runtime::IApplicationHost& host)
    {
        foundation::shell::IShell* shell = host.Shell();
        foundation::shell::IWindowManager* windows = shell != nullptr ? shell->WindowManager() : nullptr;
        foundation::shell::IWindow* main = shell != nullptr ? shell->MainWindow() : nullptr;
        if (windows == nullptr || main == nullptr)
            return;
        m_windowPlace.Apply(*main, EditorWindowPlace::Initial(m_editorSettings, windows->Screens()),
                            windows->Capabilities().placesWindows);
    }

    void EditorApplication::OnStartup(runtime::IApplicationHost& host)
    {
        m_host = &host;
        OpenPages(); // first, because every frame calls their hooks
        if (host.MainRenderWindow() == nullptr)
            return;
        m_starting = true; // the splash hears startup's steps until the editor is ready
        m_dataMount = MakeUnique<foundation::vfs::LayeredFileSystem>(
            m_editorAllocator, MakeUnique<foundation::vfs::NativeFileSystem>(m_editorAllocator, m_config.dataRoot.AsView(), m_editorAllocator),
            u8"the data root", m_editorAllocator);
        engine::runtime::LayOwnPluginData(*m_dataMount, m_config.dataRoot.AsView());
        ReportStartup(u8"Loading settings", 0.12f);
        LoadEditorSettings();
        m_context.SetUserEditorSettings(&m_editorSettings);
        // The main window, still hidden, goes where the user left it (on a first run, most of the
        // screen and maximized), so it shows there.
        PlaceMainWindow(host);

        // The asset operations shared by the asset browser and the MCP tools, made before the dock
        // because its browser uses them.
        EditorApplication* self = this;
        {
            AssetOperations::Services ops;
            ops.context = &m_context;
            ops.cook = &m_cookService;
            ops.closePages = [self](const Guid& id)
            {
                if (self->m_pages)
                    self->m_pages->CloseAssetNow(id);
            };
            ops.later = [self](Function<void()> work) { self->Later(Move(work)); };
            m_assetOps = MakeUnique<AssetOperations>(m_editorAllocator, Move(ops));
        }
        {
            AssetImport::Services imports;
            imports.context = &m_context;
            imports.cook = &m_cookService;
            imports.tasks = &m_context.Tasks();
            imports.lane = m_context.BuildLane();
            m_assetImport = MakeUnique<AssetImport>(m_editorAllocator, Move(imports));
        }

        ReportStartup(u8"Preparing the interface", 0.30f);
        const EditorLook look = LookFrom(m_editorSettings.Find<editor::EditorUiSettings>());
        if (m_window.Open(host, *m_dataMount, m_config.dataRoot.AsView(), look,
                          PathJoin(GetUserDataDirectory().AsView(), StringView(EditorWindow::kThemeFolder)).AsView()))
            OpenDock();
        // Back from another window (where a pull or another tool changed the project's files):
        // Sources/ and Content/ are looked at now, not at the next tick of their clocks.
        if (m_window.Host() != nullptr)
            m_focusListener = m_window.Host()->AddWindowEventListener(
                [self](gui::SceneRoot&, const foundation::shell::WindowEvent& event)
                {
                    if (event.type == foundation::shell::WindowEventType::FocusGained)
                        self->m_cookService.PollSoon();
                });
        // The window's close button asks about unsaved pages first, as File > Exit does.
        if (host.Shell() != nullptr)
            host.Shell()->OnMainWindowCloseRequested = [self]() { return self->ConfirmExit(); };
        m_context.OnNotice = [self](editor::NoticeKind kind, StringView message)
        {
            self->ShowToast(kind, message);
            self->m_context.SetStatus(message);
        };
        m_context.OnStatus = [self](StringView message) { self->m_window.SetStatus(message); };

        ReportStartup(u8"Starting the renderer", 0.45f);
        StartEmbeddedRuntime(host);
        m_session.SetEmbedded(m_embeddedHost.Get(), m_embeddedApp.Get());
        EditorExport::Services exportServices;
        exportServices.context = &m_context;
        exportServices.cook = &m_cookService;
        exportServices.tasks = &m_context.Tasks();
        exportServices.lane = m_context.BuildLane();
        exportServices.builders = &m_builders;
        exportServices.userSettings = &m_editorSettings;
        exportServices.dataRoot = m_config.dataRoot;
        // The toast stays, its button showing the build in the system's file manager.
        exportServices.onExported = [self](StringView folder)
        {
            const String where(folder);
            self->ShowToast(editor::NoticeKind::Success, Format(u8"Exported to {}", folder).AsView(), u8"Open Folder", [self, where]()
                            {
                                if (foundation::shell::IDialogService* dialogs = self->ShellDialogs())
                                    dialogs->OpenPath(where.AsView());
                            });
        };
        exportServices.askName = [self](NameRequest request) { self->AskName(Move(request)); };
        m_export = MakeUnique<EditorExport>(m_editorAllocator, m_editorAllocator, Move(exportServices));

        EditorMcpService::Services mcp;
        mcp.context = &m_context;
        mcp.cook = &m_cookService;
        mcp.builders = &m_builders;
        mcp.userSettings = &m_editorSettings;
        mcp.log = m_config.logBuffer;
        mcp.pluginTools = &m_mcpPluginTools;
        mcp.linkedPlugins = m_config.linkedPlugins;
        mcp.dataRoot = m_config.dataRoot;
        mcp.forceEnabled = m_config.mcpEnabled;
        mcp.port = m_config.mcpPort;
        mcp.allowedFolders = m_config.mcpAllowedFolders;
        // A project listing folders outside it for its tools: the user says once, per project and
        // folder, whether an agent may reach them; until then it may not.
        mcp.askProjectFolders = [self](editor::EditorProject& project, Array<String> folders)
        { self->Later([self, project = &project, folders = Move(folders)]() { self->AskMcpFolders(*project, folders); }); };
        mcp.templatesRoot = [self]() { return self->m_export->TemplatesRoot(); };
        mcp.deleteAsset = [self](const Guid& id) { return self->m_assetOps->DeleteOne(id); }; // the browser's own delete
        mcp.created = [self](const pipeline::AssetCreator& creator, foundation::content::Instance& instance)
        { self->m_creation.AfterCreate(creator, instance); };
        // After an import, notify the editor as the Import dialog does (so a model's prefab is made).
        mcp.imported = [self](foundation::content::Instance& primary, const pipeline::ImportOptions* options)
        { self->m_context.NotifyImported(primary, options); };
        mcp.addTools = [self](foundation::mcp::McpServer& server)
        {
            RegisterLayoutTools(server, self->m_dock.Controller());
            ActionToolSeams actions;
            actions.context = &self->m_context;
            actions.dialogs = self->m_window.Root() != nullptr ? self->m_window.Root()->GetEventDispatcher() : nullptr;
            RegisterActionTools(server, Move(actions));
        };
        mcp.openPage = [self](const Guid& id) -> editor::EditorPage* { return self->m_pages->Open(id); };
        mcp.closePage = [self](editor::EditorPage* page) { self->m_pages->Close(page); };
        mcp.openCode = [self](StringView file, u32 line, u32 column) { return self->m_codeOpener && self->m_codeOpener->Open(file, line, column); };
        mcp.windows.windows = [self]() { return self->CapturableWindows(); };
        mcp.windows.request = [self](Span<const WindowShotRequest> requests) { self->m_windowCapture.Request(requests); };
        mcp.windows.shots = [self]() { return self->m_windowCapture.Shots(); };
        mcp.guiRoot = [self]() { return self->m_window.Root(); };
        mcp.dropFiles = [self](Span<const String> paths, String& error) { return self->DropFiles(paths, error); };
        mcp.screen = [self]() { return self->m_window.ShowsScreen() ? StringView(u8"projectManager") : StringView(u8"editor"); };
        m_mcp = MakeUnique<EditorMcpService>(m_editorAllocator, m_editorAllocator, Move(mcp));

        // Per-subsystem editor plugins register here with the embedded host (every page's scenes
        // live there); once per run, since what they register outlives a project.
        ReportStartup(u8"Loading the editors", 0.62f);
        RegisterActions(); // the editor-wide set first: the menu bar follows registration order
        if (m_config.registerEditors)
            m_config.registerEditors(*this, *m_embeddedHost);
        // The user's shortcut overrides, once every domain has declared its actions.
        (void)editor::ApplyShortcutOverrides(m_editorSettings.Section<editor::EditorShortcutSettings>(), m_context.Actions());
        BuildMenus();

        if (m_config.startInProjectManager)
        {
            ReportStartup(u8"Opening the project manager", 0.80f);
            EnterManagerMode();
        }
        else
        {
            const StringView name = PathFilename(m_config.projectDirectory.AsView());
            ReportStartup(Format(u8"Opening {}", name).AsView(), 0.64f);
            EditorSession::OpenOptions options;
            // The scan's count is not known ahead, so the bar closes on 0.70 without reaching it;
            // every hundredth asset is enough to keep the splash moving.
            options.onScanned = [self = this, name](usize count)
            {
                if (count % 100 != 0)
                    return;
                const f32 done = static_cast<f32>(count) / static_cast<f32>(count + 2000);
                self->ReportStartup(Format(u8"Opening {}: reading assets ({} so far)", name, count).AsView(), 0.64f + 0.06f * done);
            };
            options.scaffold = true; // a command line's bare folder becomes a project
            options.scaffoldName = m_config.projectName;
            options.seed = m_config.seedOnScaffold;
            (void)m_session.Open(m_config.projectDirectory.AsView(), options);
        }

        ReportStartup(u8"Ready", 1.0f);
        m_starting = false;
        if (m_config.startupFinished)
            m_config.startupFinished();
    }

    // The editor owns a second, persistent subsystem manager populated by the same DefaultApplication
    // the player runs: gameplay subsystems live there, and every scene (editing pages, Simulate,
    // previews, the Game tab) is hosted there. It starts with no resource manager: projects open
    // and close at runtime, so each project's manager attaches and detaches (EditorSession).
    void EditorApplication::StartEmbeddedRuntime(runtime::IApplicationHost& host)
    {
        m_embeddedHost = MakeUnique<runtime::EmbeddedApplicationHost>(m_editorAllocator, host, m_runtimeContext);
        m_embeddedHost->SetExitHandler(Function<void(int)>{[](int code)
                                                           {
                                                               // A Game tab routes its own instance's exit to its own run; what
                                                               // reaches here is an instance no tab is playing.
                                                               LOG_INFO(u8"Editor", u8"embedded app requested exit({}) with no Game tab playing it", code);
                                                           }});
        m_embeddedApp = MakeUnique<engine::runtime::DefaultApplication>(m_editorAllocator);
        m_embeddedApp->SetDataLayers(*m_dataMount); // the editor's data mount, rather than searching for the root again
        m_embeddedApp->Configure(*m_embeddedHost);
        // Unbound input does not reach scene-tier game UI here: editing and Simulate HUDs render as
        // they will in the game but take no input. The Game tab is where the game is played.
        if (m_embeddedApp->Input() != nullptr)
            m_embeddedApp->Input()->SetUnboundScenePolicy(engine::input::UnboundInputScenePolicy::ScreenTierOnly);
        // Each Game tab runs its own game in this one application, with screens of its own.
        if (m_embeddedApp->GUI() != nullptr)
            m_embeddedApp->GUI()->SetRunScreens(true);
        m_runtimeContext.Startup();
        m_embeddedApp->OnStartup(*m_embeddedHost);
    }

    // The dock in the frame: the shared panels, their contents the window's markup.
    void EditorApplication::OpenDock()
    {
        gui::Node* into = m_window.FindById(u8"frame-dock");
        if (into == nullptr)
        {
            LOG_ERROR(u8"Editor", u8"the frame has no frame-dock: the editor runs without its dock");
            return;
        }
        EditorApplication* self = this;
        EditorDock::Contents contents;
        contents.welcome = [self]() { return self->m_window.LoadMarkup(u8"Editor/Welcome.xml"); };
        {
            AssetsView::Services assets;
            assets.context = &m_context;
            assets.cook = &m_cookService;
            (void)RefServices(); // the type icons
            assets.icons = m_typeIcons.Get();
            assets.open = [self](foundation::content::Instance& instance) { (void)self->m_pages->OpenForUser(instance.Id()); };
            assets.openBuiltIn = [self](foundation::content::Instance& instance) { (void)self->m_codeOpener->OpenAsset(instance, true); };
            assets.picture = [self](const Guid& id) { return self->m_thumbnailService.Get(id); };
            assets.operations = m_assetOps.Get();
            assets.import = [self](foundation::content::Group& group)
            {
                foundation::shell::IDialogService* dialogs = self->ShellDialogs();
                if (dialogs == nullptr)
                    return;
                foundation::content::Group* target = &group;
                dialogs->ShowOpenFile(foundation::shell::DialogResultCallback{[self, target](Span<const String> paths)
                                                                               {
                                                                                   if (!paths.IsEmpty())
                                                                                       self->ImportFiles(paths, *target);
                                                                               }},
                                      {}, {}, true);
            };
            assets.create = [self](const pipeline::AssetCreator& creator, foundation::content::Group* group, StringView name)
            { self->m_creation.CreateAndOpen(creator, group, name); };
            assets.askName = [self](NameRequest request) { self->AskName(Move(request)); };
            assets.code = [self]() { return self->m_session.Code(); };
            assets.openCode = [self](StringView file, bool builtIn) { (void)self->m_codeOpener->Open(file, 0, 0, builtIn); };
            assets.codeOpensOutside = [self]() { return self->m_codeOpener->OpensOutside(); };
            assets.openPath = [self](StringView path)
            {
                if (foundation::shell::IDialogService* dialogs = self->ShellDialogs())
                    dialogs->OpenPath(path);
            };
            m_assets = MakeUnique<AssetsView>(m_editorAllocator, m_editorAllocator, Move(assets), m_window.LoadMarkup(AssetsView::kPath));
            // Revealing an asset (from a slot or anywhere else) shows it at its location in the
            // Assets panel and brings the panel to the front.
            m_context.RevealAsset = [self](const Guid& id)
            {
                if (self->m_assets && self->m_assets->Reveal(id))
                    (void)self->m_dock.Controller().Show(kPanelAssets);
            };
            if (!m_context.OpenAsset)
                m_context.OpenAsset = [self](const Guid& id) { (void)self->m_pages->OpenForUser(id); };
        }
        contents.assets = [self]() { return self->m_assets->Content(); };
        m_console = MakeUnique<LogView>(m_editorAllocator, m_editorAllocator, m_window.LoadMarkup(LogView::kPath));
        m_console->SetFollow([self](const LogReference& reference) { return self->m_context.CanFollow(reference); },
                             [self](const LogReference& reference, bool open) { (void)self->m_context.FollowLogReference(reference, open); });
        m_console->SetOnCopied([self](usize lines)
                               {
                                   const String text = lines == 1 ? String(u8"Copied 1 log line.") : Format(u8"Copied {} log lines.", lines);
                                   self->ShowToast(editor::NoticeKind::Info, text.AsView());
                               });
        contents.console = [self]() { return self->m_console->Content(); };
        {
            ProfilerPanelSeams seams;
            seams.store = &foundation::profiler::Profiler::Get();
            seams.recorder = &foundation::profiler::CaptureRecorder::Get();
            seams.folder = []() { return PathJoin(GetUserDataDirectory().AsView(), u8"profiles"); };
            seams.pick = [self](PickerRequest request) { self->ShowPicker(Move(request)); };
            // A save's toast stays up with an Open Folder button, as an export's does.
            seams.notify = [self](editor::NoticeKind kind, StringView message, StringView folder)
            {
                if (folder.IsEmpty())
                {
                    self->ShowToast(kind, message);
                    return;
                }
                const String where(folder);
                self->ShowToast(kind, message, u8"Open Folder", [self, where]()
                                {
                                    if (foundation::shell::IDialogService* dialogs = self->ShellDialogs())
                                        dialogs->OpenPath(where.AsView());
                                });
            };
            m_profiler = MakeUnique<ProfilerPanel>(m_editorAllocator, m_editorAllocator, Move(seams), m_window.LoadMarkup(ProfilerPanel::kPath));
        }
        contents.profiler = [self]() { return self->m_profiler->Content(); };
        {
            McpPanelSeams seams;
            seams.activity = [self]() { return self->m_mcp ? &self->m_mcp->Activity() : nullptr; };
            seams.listening = [self]() { return self->m_mcp && self->m_mcp->IsRunning(); };
            seams.port = [self]() { return self->m_mcp ? self->m_mcp->Port() : u16(0); };
            seams.configuredPort = [self]() { return self->m_mcp ? self->m_mcp->ConfiguredPort() : 0u; };
            seams.client = [self]()
            {
                if (!self->m_mcp || self->m_mcp->Client().name.IsEmpty())
                    return String();
                const foundation::mcp::McpClientInfo& client = self->m_mcp->Client();
                return client.version.IsEmpty() ? client.name : Format(u8"{} {}", client.name, client.version);
            };
            seams.start = [self]() { return self->m_mcp && self->m_mcp->StartByUser(self->m_session.Project()); };
            seams.stop = [self]()
            {
                if (self->m_mcp)
                    self->m_mcp->StopByUser();
            };
            seams.connectCommand = [self]() { return self->m_mcp ? self->m_mcp->ConnectCommand() : String(); };
            seams.startsWithProject = [self]() { return self->m_editorSettings.Section<editor::EditorMcpSettings>().enabled; };
            seams.setStartsWithProject = [self](bool on)
            {
                self->m_editorSettings.Section<editor::EditorMcpSettings>().enabled = on;
                if (!editor::SaveEditorSettingsToUserData(self->m_editorSettings).IsOk())
                    self->m_context.Notify(editor::NoticeKind::Warning, u8"The MCP preference could not be saved.");
            };
            seams.copy = [self](StringView text, StringView what)
            {
                foundation::gui::SceneRoot* r = self->m_window.Root();
                foundation::gui::EventDispatcher* dispatcher = r != nullptr ? r->GetEventDispatcher() : nullptr;
                (void)self->m_context.CopyText(dispatcher != nullptr ? dispatcher->GetClipboard() : nullptr, text, what);
            };
            seams.preferences = [self]() { self->OpenPreferences(); };
            m_mcpPanel = MakeUnique<McpPanel>(m_editorAllocator, m_editorAllocator, Move(seams), m_window.LoadMarkup(McpPanel::kPath));
        }
        contents.mcp = [self]() { return self->m_mcpPanel->Content(); };
        m_dock.Open(*into, m_window.Host(), Move(contents));
        if (EditorStatusBar* status = m_window.StatusBar())
        {
            status->SetOnAgentClicked([self]() { self->m_dock.Present(kPanelMcp); });
            status->SetBuild(BuildLine().AsView());
        }
    }

    // Opens the pages in the dock; their dialogs open over the main window.
    void EditorApplication::OpenPages()
    {
        EditorPages::Services services;
        services.context = &m_context;
        services.dock = &m_dock;
        services.cook = &m_cookService;
        EditorApplication* self = this;
        services.project = [self]() { return self->m_session.Project(); };
        services.resources = [self]() { return self->m_session.Resources(); };
        services.dialogRoot = [self]() { return self->m_window.Root(); };
        services.loadMarkup = [self](StringView path) { return self->m_window.LoadMarkup(path); };
        m_pages = MakeUnique<EditorPages>(m_editorAllocator, m_editorAllocator, Move(services));

        // Code the user opens goes where the Code Editor preference says; a code asset opened
        // from the browser or a slot takes that way too (page_open opens Pages directly).
        EditorCodeOpener::Services code;
        code.context = &m_context;
        code.openPage = [self](foundation::content::Instance& instance) -> editor::EditorPage* { return self->m_pages->Open(instance); };
        code.openFile = [self](StringView file) -> editor::EditorPage* { return self->m_pages->OpenFile(file); };
        code.beforeLaunch = [self]() { self->KeepCodeTooling(false); };
        code.showFolder = [self](StringView folder)
        {
            if (foundation::shell::IDialogService* dialogs = self->ShellDialogs())
                dialogs->OpenPath(folder);
        };
        m_codeOpener = MakeUnique<EditorCodeOpener>(m_editorAllocator, Move(code));
        m_context.OpenCode = [self](StringView file, u32 line, u32 column) { (void)self->m_codeOpener->Open(file, line, column); };
        // A log line's file opens where code opens; its asset is selected in the Assets panel, and
        // opened on a double click.
        m_context.SetLogReferenceHandler(kLogSourceReference, [self](const LogReference& reference, bool)
                                         {
                                             const u32 line = static_cast<u32>(ParseInt(reference.Field(1)).ValueOr(0));
                                             const u32 column = static_cast<u32>(ParseInt(reference.Field(2)).ValueOr(0));
                                             // A script names its file by its source path (Code/Player.luau).
                                             StringView file = reference.Field(0);
                                             String onDisk;
                                             if (!PathIsAbsolute(file) && self->m_context.Project() != nullptr)
                                             {
                                                 onDisk = self->m_context.Project()->SourceFile(file);
                                                 file = onDisk.AsView();
                                             }
                                             (void)self->m_codeOpener->Open(file, line, column);
                                         });
        m_context.SetLogReferenceHandler(kLogAssetReference, [self](const LogReference& reference, bool open)
                                         {
                                             Guid id;
                                             if (!Guid::TryParse(reference.Field(0), id))
                                                 return;
                                             if (open && self->m_context.OpenAsset)
                                                 self->m_context.OpenAsset(id);
                                             else if (self->m_context.RevealAsset)
                                                 self->m_context.RevealAsset(id);
                                         });
        (void)m_context.AddOpenAssetInterceptor([self](foundation::content::Instance& instance) { return self->m_codeOpener->OpenAsset(instance); });
    }

    // A project's first open: its default scene, by guid (else by path, for a manifest without one).
    void EditorApplication::OpenDefaultScene(editor::EditorProject& project)
    {
        foundation::content::Instance* instance = nullptr;
        if (!project.Settings().defaultSceneId.IsNil())
            instance = project.SourceDb().GetInstance(project.Settings().defaultSceneId);
        if (instance == nullptr && !project.Settings().defaultScene.IsEmpty())
            instance = project.SourceDb().GetInstance(project.Settings().defaultScene.AsView());
        if (instance != nullptr)
            (void)m_pages->Open(*instance);
    }

    // The frame's menu bar and keys from the action registry, File > New <creator> leading the
    // File menu (a creator with a category in a submenu of that name).
    void EditorApplication::BuildMenus()
    {
        auto* bar = Cast<gui::MenuBar>(m_window.FindById(u8"menubar"));
        if (bar == nullptr || m_window.Root() == nullptr)
            return; // no interface
        m_shortcuts = MakeUnique<ActionShortcuts>(m_editorAllocator, m_editorAllocator, m_window.Host()->Context().GetKeymap(), *m_window.Root(),
                                                  m_context.Actions());
        m_menus = MakeUnique<ActionMenuBar>(m_editorAllocator, m_editorAllocator, *bar, m_context.Actions());
        // The application's menus in their places; a domain's menu (Scene) or an extension's takes
        // the "*" slot, so Help stays last however late they register.
        const StringView order[] = {u8"File", u8"Edit", u8"Project", u8"Build", u8"Game", u8"View", u8"*", u8"Help"};
        m_menus->SetMenuOrder(Span<const StringView>(order, sizeof(order) / sizeof(order[0])));
        EditorApplication* self = this;
        m_menus->AddLeadingItems(u8"File", [self](gui::Menu& file)
        {
            Array<StringView> categories;
            for (const pipeline::AssetCreator& creator : self->m_context.Creators().All())
            {
                const pipeline::AssetCreator* entry = &creator;
                if (creator.category.IsEmpty())
                {
                    (void)file.AddItem(Format(u8"New {}", creator.label).AsView(), [self, entry]() { self->m_creation.CreateAndOpen(*entry); });
                    continue;
                }
                bool seen = false;
                for (StringView category : categories)
                    seen = seen || category == creator.category.AsView();
                if (!seen)
                    categories.PushBack(creator.category.AsView());
            }
            categories.Sort([](StringView a, StringView b) { return a.Compare(b) < 0; });
            for (StringView category : categories)
            {
                gui::Menu* submenu = file.AddSubMenu(category);
                for (const pipeline::AssetCreator& creator : self->m_context.Creators().All())
                    if (creator.category.AsView() == category)
                    {
                        const pipeline::AssetCreator* entry = &creator;
                        (void)submenu->AddItem(creator.label.AsView(), [self, entry]() { self->m_creation.CreateAndOpen(*entry); });
                    }
            }
        });
    }

    // Opens the command palette over the main window, framed by the editor's markup (created on
    // first use).
    void EditorApplication::OpenCommandPalette()
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        if (!m_palette)
            m_palette = MakeUnique<CommandPalette>(m_editorAllocator, m_editorAllocator, m_context.Actions(), m_window.LoadMarkup(u8"Editor/CommandPalette.xml"));
        (void)m_palette->Open(*root);
    }

    // Opens Preferences over the main window (created on first use); appearance changes show live
    // in the window.
    void EditorApplication::OpenPreferences()
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        if (!m_preferences)
        {
            EditorPreferencesDialog::Services services;
            services.user = &m_editorSettings;
            services.actions = &m_context.Actions();
            EditorApplication* self = this;
            services.warn = [self](StringView text) { self->m_context.Notify(editor::NoticeKind::Warning, text); };
            services.contributions = &m_context.EditorSettingsContributions();
            services.mcpChanged = [self]()
            {
                // The MCP host follows the saved settings, over the open project or the manager.
                if (self->m_mcp)
                    self->m_mcp->Restart(self->m_session.Project());
            };
            services.pickFolder = [self](StringView from, Function<void(StringView)> chosen)
            {
                foundation::shell::IDialogService* dialogs = self->ShellDialogs();
                if (dialogs == nullptr)
                    return;
                dialogs->ShowOpenFolder(foundation::shell::DialogResultCallback{[onChosen = Move(chosen)](Span<const String> paths)
                                                                                 {
                                                                                     if (!paths.IsEmpty())
                                                                                         onChosen(paths[0].AsView());
                                                                                 }},
                                        from);
            };
            services.exportChanged = [self]()
            { editor::ApplyExportToolEnvironment(self->m_editorSettings.Section<editor::EditorExportSettings>(), self->m_inheritedTools); };
            services.codeEditorChanged = [self]() { self->KeepCodeTooling(true); };
            services.showLook = [self](const EditorLook& look) { self->m_window.SetLook(look); };
            services.persist = [self]() { return editor::SaveEditorSettingsToUserData(self->m_editorSettings).IsOk(); };
            m_preferences = MakeUnique<EditorPreferencesDialog>(m_editorAllocator, m_editorAllocator, Move(services),
                                                                m_window.LoadMarkup(EditorPreferencesDialog::kPath));
        }
        (void)m_preferences->Open(*root);
    }

    void EditorApplication::KeepCodeTooling(bool onlyWithCode)
    {
        editor::EditorProject* project = m_session.Project();
        if (project == nullptr)
            return;
        const String code = project->CodeRoot();
        if (onlyWithCode && !DirectoryExists(code.AsView()))
            return; // a project with no code yet gets no Code folder for it
        const editor::EditorCodeEditorSettings* preference = m_editorSettings.Find<editor::EditorCodeEditorSettings>();
        const bool vscode = preference != nullptr && preference->editor.AsView() == StringView(u8"vscode");
        const String ledger = PathJoin(project->CacheRoot().AsView(), editor::kCodeToolingLedger);
        (void)m_context.Tasks().Submit(
            u8"Code folder tooling", [code, ledger, vscode](TaskContext&) -> Status
            {
                const Array<editor::CodeToolingFile> files = editor::CodeToolingFiles(vscode);
                const u32 written = editor::KeepCodeToolingFiles(code.AsView(), ledger.AsView(), files.AsSpan());
                if (written > 0)
                    LOG_INFO(u8"Editor", u8"wrote {} tooling file(s) into {}", written, code);
                return Status{};
            },
            {}, m_context.LightLane());
    }

    // Opens Project Settings over the main window (created on first use), showing the manifest as
    // it is now.
    void EditorApplication::OpenProjectSettings()
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        if (!m_projectSettings)
            m_projectSettings = MakeUnique<ProjectSettingsDialog>(m_editorAllocator, m_editorAllocator, m_context, RefServices(),
                                                                  m_config.linkedPlugins,
                                                                  m_window.LoadMarkup(ProjectSettingsDialog::kPath));
        (void)m_projectSettings->Open(*root);
    }

    // Opens Export Templates over the main window (created on first use) and reads the templates
    // again.
    void EditorApplication::OpenTemplates(Function<void()> closed)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr || !m_export)
            return;
        if (!m_templates)
        {
            TemplatesDialogSeams seams;
            EditorApplication* self = this;
            seams.templatesRoot = [self]() { return self->m_export->TemplatesRoot(); };
            seams.refresh = [self](editor::TemplateRegistry& registry) { self->m_export->BuildTemplateRegistry(registry); };
            seams.pickFolder = [self](Function<void(String)> chosen)
            {
                foundation::shell::IDialogService* dialogs = self->ShellDialogs();
                if (dialogs == nullptr)
                    return;
                dialogs->ShowOpenFolder(foundation::shell::DialogResultCallback{[onChosen = Move(chosen)](Span<const String> paths)
                                                                                 {
                                                                                     if (paths.Size() > 0)
                                                                                         onChosen(paths[0]);
                                                                                 }});
            };
            seams.revealFolder = [](StringView folder) { (void)OpenPathInFileManager(folder); };
            m_templates = MakeUnique<TemplatesDialog>(m_editorAllocator, m_editorAllocator, m_context, Move(seams), m_window.LoadMarkup(TemplatesDialog::kPath));
        }
        (void)m_templates->Open(*root, Move(closed));
    }

    foundation::shell::IDialogService* EditorApplication::ShellDialogs() const
    {
        return m_host != nullptr && m_host->Shell() != nullptr ? m_host->Shell()->Dialogs() : nullptr;
    }

    // Opens Export over the main window for the open project. It is made again for each project
    // because it edits that project's presets.
    void EditorApplication::OpenExport()
    {
        gui::SceneRoot* root = m_window.Root();
        editor::EditorProject* project = m_session.Project();
        if (root == nullptr || !m_export || project == nullptr)
            return;
        if (!m_exportDialog || m_exportProject != project)
        {
            m_exportProject = project;
            ExportDialogSeams seams;
            EditorApplication* self = this;
            seams.refresh = [self](editor::TemplateRegistry& registry) { self->m_export->BuildTemplateRegistry(registry); };
            seams.save = [self]() { self->m_export->SavePresets(); };
            seams.runExport = [self](StringView preset, bool all) { self->m_export->Run(preset, all); };
            seams.openTemplates = [self](Function<void()> closed) { self->OpenTemplates(Move(closed)); };
            seams.pickFiles = [self](Function<void(Array<String>)> chosen)
            {
                foundation::shell::IDialogService* dialogs = self->ShellDialogs();
                if (dialogs == nullptr)
                    return;
                dialogs->ShowOpenFile(foundation::shell::DialogResultCallback{[onChosen = Move(chosen)](Span<const String> paths)
                                                                               {
                                                                                   if (paths.IsEmpty())
                                                                                       return;
                                                                                   Array<String> picked;
                                                                                   for (const String& path : paths)
                                                                                       picked.PushBack(path);
                                                                                   onChosen(Move(picked));
                                                                               }},
                                      {}, {}, true);
            };
            seams.pick = [self](PickerRequest request) { self->ShowPicker(Move(request)); };
            seams.notify = [self](StringView message) { self->m_context.Notify(editor::NoticeKind::Warning, message); };
            seams.qualityLevels = [self]()
            {
                editor::EditorProject* open = self->m_context.Project();
                return open != nullptr ? open->QualityLevels() : Array<editor::ProjectQualityLevel>{};
            };
            // Absolute, as the system's dialog answers.
            seams.projectRoot = PathIsAbsolute(project->Directory()) ? String(project->Directory())
                                                                     : PathJoin(GetCurrentDirectory().AsView(), project->Directory());
            seams.hostPlatform = String(GetHostPlatformName());
            seams.outputRoot = PathJoin(project->Directory(), engine::project::kProjectDistDir);
            m_exportDialog = MakeUnique<ExportDialog>(m_editorAllocator, m_editorAllocator, m_export->Presets(), Move(seams),
                                                      m_window.LoadMarkup(ExportDialog::kPath));
        }
        (void)m_exportDialog->Open(*root);
    }

    bool EditorApplication::DropFiles(Span<const String> paths, String& error)
    {
        editor::EditorProject* project = m_session.Project();
        if (project == nullptr && m_manager && m_window.ShowsScreen())
            return m_manager->OpenDropped(paths); // a folder dropped on the manager opens its project
        if (project == nullptr)
        {
            error = String(u8"no project is open");
            return false;
        }
        foundation::content::Group* into = m_assets && m_assets->CurrentGroup() != nullptr ? m_assets->CurrentGroup() : project->SourceDb().RootGroup();
        ImportFiles(paths, *into);
        return true;
    }

    // Imports `paths` into `group`: at once when nothing needs review, else through the import
    // window.
    void EditorApplication::ImportFiles(Span<const String> paths, foundation::content::Group& group)
    {
        RefPtr<AssetImport::Session> session = m_assetImport->Begin(paths, group);
        if (!session)
            return;
        if (AssetImport::NeedsNoReview(*session))
        {
            (void)m_assetImport->Commit(*session);
            return;
        }
        ReviewImport(Move(session));
    }

    // Opens the import window on `session` (a drop's, or a reimport's).
    void EditorApplication::ReviewImport(RefPtr<AssetImport::Session> session)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        if (!m_importWindow)
        {
            ImportWindow::Services services;
            services.import = m_assetImport.Get();
            services.icons = &TypeIcons();
            services.previews = &m_context.ImportPreviews();
            services.tasks = &m_context.Tasks();
            EditorApplication* self = this;
            services.pickGroup = [self](foundation::content::Group& current, Function<void(foundation::content::Group&)> picked)
            {
                editor::EditorProject* project = self->m_session.Project();
                if (project == nullptr)
                    return;
                PickerRequest request = GroupPicker::Request(project->SourceDb(), &current);
                request.OnPicked = [project, onPicked = Move(picked)](StringView key)
                {
                    if (foundation::content::Group* found = GroupPicker::Find(project->SourceDb(), key))
                        onPicked(*found);
                };
                // Right-click a group (or the space under them, for the top one): New Group..., its
                // name asked; the picker stays open with the new group highlighted to pick.
                request.OnContextMenu = [self, project](foundation::gui::Menu& menu, StringView key)
                {
                    foundation::content::Group* parent = key.IsEmpty() ? project->SourceDb().RootGroup() : GroupPicker::Find(project->SourceDb(), key);
                    if (parent == nullptr)
                        return;
                    (void)menu.AddItem(u8"New Group...", [self, project, parent]()
                                       {
                                           NameRequest ask;
                                           ask.title = Format(u8"New Group in {}", GroupPicker::ShownName(*parent));
                                           ask.suggested = parent->UniqueGroupName(u8"Group");
                                           ask.accept = String(u8"Create");
                                           ask.refusal = [parent](StringView name) { return AssetNames::GroupRefusal(*parent, name); };
                                           ask.describe = [parent](StringView name)
                                           { return Format(u8"Makes the group {} in {}.", name, GroupPicker::ShownName(*parent)); };
                                           ask.accepted = [self, project, parent](StringView name)
                                           {
                                               foundation::content::Group* made = self->m_assetOps->CreateGroup(*parent, name);
                                               if (made != nullptr && self->m_picker && self->m_picker->IsOpen())
                                                   self->m_picker->Refill(GroupPicker::Request(project->SourceDb(), nullptr).Items, GroupPicker::KeyOf(*made).AsView());
                                           };
                                           self->AskName(Move(ask));
                                       });
                };
                self->ShowPicker(Move(request));
            };
            m_importWindow = MakeUnique<ImportWindow>(m_editorAllocator, m_editorAllocator, Move(services), m_window.LoadMarkup(ImportWindow::kPath));
        }
        if (!m_importWindow->Open(*root, session))
            m_context.Notify(editor::NoticeKind::Info, u8"An import is open already: finish it first.");
    }

    void EditorApplication::ShowPicker(PickerRequest request)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        if (!m_picker)
            m_picker = MakeUnique<Picker>(m_editorAllocator, m_editorAllocator, m_window.LoadMarkup(Picker::kPath));
        (void)m_picker->Open(*root, Move(request));
    }

    void EditorApplication::AskName(NameRequest request)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        m_namePrompt = NamePrompt::Open(m_editorAllocator, *root, m_window.LoadMarkup(NamePrompt::kPath), Move(request));
    }

    void EditorApplication::ShowCreateAsset(StringView title, StringView suggested, foundation::content::Group* group,
                                            Function<void(foundation::content::Group&, StringView)> create)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr || m_context.Project() == nullptr)
            return;
        foundation::content::ContentDatabase& sources = m_context.Project()->SourceDb();
        m_createAsset = AssetCreate::Open(m_editorAllocator, *root, m_window.LoadMarkup(AssetCreate::kPath), sources, group != nullptr ? *group : *sources.RootGroup(),
                                          title, suggested, Move(create));
    }

    void EditorApplication::ShowAssetPicker(AssetPickRequest request)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        if (!m_assetPicker)
        {
            AssetPickerWindow::Services services;
            services.context = &m_context;
            services.icons = &TypeIcons();
            EditorApplication* self = this;
            services.picture = [self](const Guid& id) { return self->m_thumbnailService.Get(id); };
            m_assetPicker = MakeUnique<AssetPickerWindow>(m_editorAllocator, m_editorAllocator, Move(services), m_window.LoadMarkup(AssetPickerWindow::kPath));
        }
        (void)m_assetPicker->Open(*root, Move(request));
    }

    // Builds the slots' table from the context, the type icons and the picker (created on first
    // use).
    const ResourceRefServices& EditorApplication::RefServices()
    {
        if (!m_typeIcons)
        {
            EditorWindow* window = &m_window;
            m_typeIcons = MakeUnique<editor::EditorIcons>(m_editorAllocator, m_editorAllocator, [window](StringView path)
                                                          { return window->Resources() != nullptr && window->Resources()->Exists(path); });
            EditorApplication* self = this;
            m_refs = ResourceRefServices::From(m_context, *m_typeIcons, [self](AssetPickRequest request) { self->ShowAssetPicker(Move(request)); });
        }
        return m_refs;
    }

    // Moves the log's new lines into the Console.
    void EditorApplication::DrainLog()
    {
        if (!m_console || m_config.logBuffer == nullptr)
            return;
        Array<editor::EditorLogEntry> entries(m_editorAllocator);
        m_logSequence = m_config.logBuffer->CollectSince(m_logSequence, entries);
        for (const editor::EditorLogEntry& entry : entries)
        {
            const Array<LogReference> references = m_context.LogRecognizers().Of(entry.message.AsView(), entry.references.AsSpan());
            m_console->AddEntry(entry.level, entry.category.AsView(), entry.message.AsView(), entry.time, references.AsSpan());
        }
    }

    // Runs `work` at the GUI's next drain, never inside the click that asked for it (a screen swap
    // removes the button that was clicked). With no GUI it runs at once.
    void EditorApplication::Later(Function<void()> work)
    {
        gui::MutationQueue* queue = m_window.Root() != nullptr ? m_window.Root()->GetMutationQueue() : nullptr;
        if (queue == nullptr)
            work();
        else
            queue->Enqueue(Move(work));
    }

    // Shows the project manager over the whole window. It is created on first use; on later visits
    // its list is probed again.
    void EditorApplication::EnterManagerMode()
    {
        if (!m_window.IsOpen())
            return;
        if (!m_manager)
        {
            ProjectManagerView::Services services;
            services.controller = &m_projectManager;
            services.dialogs = m_host != nullptr && m_host->Shell() != nullptr ? m_host->Shell()->Dialogs() : nullptr;
            EditorApplication* self = this;
            services.open = [self](StringView directory)
            {
                const String path(directory);
                self->Later([self, path]() { self->OpenFromManager(path.AsView()); });
            };
            services.create = [self](StringView directory, StringView name, Span<const String> languages)
            {
                const String path(directory);
                const String projectName(name);
                Array<String> chosen;
                for (const String& language : languages)
                    chosen.PushBack(language);
                self->Later([self, path, projectName, chosen = Move(chosen)]()
                            { self->CreateFromManager(path.AsView(), projectName.AsView(), Span<const String>(chosen.Data(), chosen.Size())); });
            };
            services.languages = editor::LinkedScriptLanguages(m_editorAllocator, m_config.linkedPlugins);
            services.storeChanged = [self]() { (void)editor::SaveEditorSettingsToUserData(self->m_editorSettings); };
            services.loadMarkup = [self](StringView path) { return self->m_window.LoadMarkup(path); };
            // The Samples tab downloads from GitHub over https, with the system's roots.
            if (!m_http)
            {
                m_tls = foundation::net::CreateMbedTlsBackend(m_editorAllocator);
                m_http = foundation::http::CreateHttpClient(m_editorAllocator, m_tls.Get());
            }
            services.http = m_http.Get();
            services.releaseFile = ReleaseFiles();
            m_manager = MakeUnique<ProjectManagerView>(m_editorAllocator, m_editorAllocator, Move(services), m_window.LoadMarkup(ProjectManagerView::kPath));
            if (!m_config.releaseFiles.IsEmpty())
                m_manager->ShowSamples(true); // a run pointed at release files is there to try the Samples tab
        }
        else
            m_manager->Rebuild(); // returning from a project: probe the list again
        m_manager->SetStatus({});
        m_window.ShowScreen(m_manager->Content());
        m_manager->Shown();
        // With no project, the MCP host serves the manager (when enabled): an agent can see and
        // drive it as it does the editor.
        if (m_mcp && m_session.Project() == nullptr)
            (void)m_mcp->EnsureRunning();
    }

    // Where the Samples tab reads the release's files: GitHub's release for this version, or what
    // --release-files names (a base URL, or a folder served on loopback).
    Function<String(StringView)> EditorApplication::ReleaseFiles()
    {
        const StringView from = m_config.releaseFiles.AsView();
        if (from.IsEmpty())
            return {};
        if (from.StartsWith(u8"http://") || from.StartsWith(u8"https://"))
        {
            String base(from);
            while (base.Size() > 0 && base[base.Size() - 1] == u8'/')
                base = String(base.AsView().SubStr(0, base.Size() - 1));
            return [base](StringView file) { return Format(u8"{}/{}", base, file); };
        }
        if (!m_releaseFiles)
        {
            m_releaseFiles = MakeUnique<foundation::http::HttpServer>(m_editorAllocator, m_editorAllocator);
            const String folder(from);
            m_releaseFiles->SetHandler([folder](const foundation::http::HttpRequest& request)
                                       { return Optional<foundation::http::HttpResponse>(ReleaseFolder::Serve(folder.AsView(), request)); });
            if (!m_releaseFiles->Start(foundation::http::HttpServerConfig{}))
            {
                LOG_ERROR(u8"Editor", u8"--release-files: the folder {} could not be served", folder);
                m_releaseFiles.Reset();
                return {};
            }
            LOG_INFO(u8"Editor", u8"--release-files: serving {} on 127.0.0.1:{}", folder, m_releaseFiles->BoundPort());
        }
        const u16 port = m_releaseFiles->BoundPort();
        return [port](StringView file) { return Format(u8"http://127.0.0.1:{}/{}", port, file); };
    }

    // Opens a project from the manager. A project saved by another engine version asks first: the
    // controller decides and words the question, and offers to back up an older project's manifest.
    void EditorApplication::OpenFromManager(StringView directory)
    {
        editor::ProjectManagerController::OpenDecision decision;
        m_projectManager.DecideOpen(directory, decision);
        if (decision.gate == editor::ProjectOpenGate::NotAProject)
        {
            if (m_manager)
                m_manager->SetStatus(u8"Not a project (no Project.xml there).");
            return;
        }
        if (decision.gate == editor::ProjectOpenGate::OpenDirectly)
        {
            (void)OpenProject(directory, false);
            return;
        }
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        auto box = MakeRef<gui::MessageBox>(m_editorAllocator);
        box->Configure(decision.promptTitle.AsView(), decision.promptBody.AsView(), gui::MessageBox::Buttons::Ok);
        box->ClearButtons();
        if (decision.gate == editor::ProjectOpenGate::PromptNewerEngine)
        {
            (void)box->AddButton(u8"Cancel", u8"cancel", gui::DialogRole::Cancel);
            (void)box->AddButton(u8"Open Anyway", u8"open", gui::DialogRole::Normal);
        }
        else // a project from an older engine: offer to back up its manifest first
        {
            (void)box->AddButton(u8"Cancel", u8"cancel", gui::DialogRole::Cancel);
            (void)box->AddButton(u8"Open Without Backup", u8"open", gui::DialogRole::Normal);
            (void)box->AddButton(u8"Back Up and Open", u8"backup", gui::DialogRole::Primary);
        }
        EditorApplication* self = this;
        gui::MessageBox* raw = box.Get();
        const String path(directory);
        const bool restamp = editor::ProjectManagerController::RestampsOnOpen(decision.gate);
        (void)box->AddEventListener(gui::EventType::Changed, [self, raw, path, restamp](const gui::Event&)
                                    {
                                        const String answer(raw->GetResultName());
                                        if (answer.AsView() == StringView(u8"cancel"))
                                            return;
                                        self->Later([self, path, answer, restamp]()
                                                    {
                                                        if (answer.AsView() == StringView(u8"backup") &&
                                                            !self->m_projectManager.BackupManifest(path.AsView()).HasValue())
                                                        {
                                                            if (self->m_manager)
                                                                self->m_manager->SetStatus(u8"The backup FAILED: not opening.");
                                                            return;
                                                        }
                                                        // A project from an older engine is stamped with this version at
                                                        // once; one from a newer engine (Open Anyway) keeps its stamp.
                                                        if (self->OpenProject(path.AsView(), false) && restamp && self->m_session.Project() != nullptr)
                                                            (void)self->m_session.Project()->SaveSettings();
                                                    });
                                    });
        box->OpenModal(*root);
    }

    // Play in editor's saves for the open project: its Editor/<project>.saves folder.
    String EditorApplication::PlaySavesFolder()
    {
        const editor::EditorProject* project = m_session.Project();
        if (project == nullptr)
            return String();
        return PathJoin(project->EditorStateRoot().AsView(),
                        engine::project::SavesFolder(project->Settings().name.AsView(), m_editorAllocator).AsView());
    }

    void EditorApplication::OpenPlaySaves()
    {
        const String folder = PlaySavesFolder();
        if (folder.IsEmpty())
            return;
        (void)CreateDirectories(folder.AsView()); // shown even before the first play wrote it
        if (foundation::shell::IDialogService* dialogs = ShellDialogs())
            dialogs->OpenPath(folder.AsView());
    }

    // Clear Saves asks first, and waits for a Game tab's run, which writes the saves as it stops.
    void EditorApplication::AskClearPlaySaves()
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr || m_session.Project() == nullptr)
            return;
        for (const UniquePtr<editor::EditorPage>& open : m_context.OpenPages())
            if (const editor::IGameRunPage* run = editor::ServiceOf<editor::IGameRunPage>(open.Get()); run != nullptr && run->IsRunning())
            {
                m_context.Notify(editor::NoticeKind::Warning, u8"Stop the Game tab first: its run writes the saves as it stops.");
                return;
            }
        auto box = MakeRef<gui::MessageBox>(m_editorAllocator);
        box->Configure(u8"Clear the saves?",
                       u8"Play in editor's saves for this project are deleted: the global store (with the controls "
                       u8"you rebound) and every slot, so the next play starts a new game. A player's saves are not "
                       u8"touched.",
                       gui::MessageBox::Buttons::Ok);
        box->ClearButtons();
        (void)box->AddButton(u8"Cancel", u8"cancel", gui::DialogRole::Cancel);
        (void)box->AddButton(u8"Clear", u8"clear", gui::DialogRole::Primary);
        EditorApplication* self = this;
        gui::MessageBox* raw = box.Get();
        const String folder = PlaySavesFolder();
        (void)box->AddEventListener(gui::EventType::Changed, [self, raw, folder](const gui::Event&)
                                    {
                                        if (raw->GetResultName() != StringView(u8"clear"))
                                            return;
                                        if (DirectoryExists(folder.AsView()) && !RemoveDirectoryRecursive(folder.AsView()))
                                            self->m_context.Notify(editor::NoticeKind::Warning, u8"The saves could not be deleted.");
                                    });
        box->OpenModal(*root);
    }

    // The open project lists folders outside it for its MCP tools that the user has not answered:
    // asked once, per project and folder. Don't Allow is the default and is remembered too.
    void EditorApplication::AskMcpFolders(editor::EditorProject& project, const Array<String>& folders)
    {
        gui::SceneRoot* root = m_window.Root();
        if (root == nullptr || m_session.Project() != &project || !m_mcp)
            return;
        String body(u8"This project lets the MCP tools, the agents you connect, read and write these folders "
                    u8"outside it:\n");
        for (const String& folder : folders)
            body.Append(Format(u8"\n    {}", folder).AsView());
        body.Append(StringView(u8"\n\nAllow them? The answer is kept for this project on this computer."));
        auto box = MakeRef<gui::MessageBox>(m_editorAllocator);
        box->Configure(u8"Folders outside the project", body.AsView(), gui::MessageBox::Buttons::Ok);
        box->ClearButtons();
        (void)box->AddButton(u8"Don't Allow", u8"deny", gui::DialogRole::Cancel);
        (void)box->AddButton(u8"Allow", u8"allow", gui::DialogRole::Primary);
        EditorApplication* self = this;
        gui::MessageBox* raw = box.Get();
        editor::EditorProject* asked = &project;
        Array<String> listed(folders);
        (void)box->AddEventListener(gui::EventType::Changed, [self, raw, asked, listed](const gui::Event&)
                                    {
                                        const bool allowed = raw->GetResultName() == StringView(u8"allow");
                                        self->Later([self, asked, listed, allowed]()
                                                    {
                                                        // Closed or switched while it was asked: it asks again next time.
                                                        if (self->m_session.Project() != asked || !self->m_mcp)
                                                            return;
                                                        (void)self->m_mcp->RecordProjectFolders(
                                                            *asked, Span<const String>(listed.Data(), listed.Size()), allowed);
                                                    });
                                    });
        box->OpenModal(*root);
    }

    // New Project from the manager: a folder that already holds a project is refused; otherwise the
    // project is made there (its location too, when that is new) with the starter content and
    // opened.
    void EditorApplication::CreateFromManager(StringView directory, StringView name, Span<const String> languages)
    {
        engine::project::ProjectSettings probed;
        if (editor::ProbeProject(directory, probed).IsOk())
        {
            if (m_manager)
                m_manager->SetStatus(u8"That folder is a project already: Open Folder opens it.");
            return;
        }
        // New Project's check said a location that does not exist yet is made: the project's
        // own folder's parent first.
        (void)CreateDirectories(PathParent(directory));
        EditorSession::OpenOptions options;
        options.scaffold = true;
        options.scaffoldName = String(name);
        Array<StringView> languageIds;
        for (const String& language : languages)
            languageIds.PushBack(language.AsView());
        options.scaffoldLanguages = Span<const StringView>(languageIds.Data(), languageIds.Size());
        options.seed = true;
        m_window.ShowScreen({});
        if (!m_session.Open(directory, options))
        {
            EnterManagerMode();
            if (m_manager)
                m_manager->SetStatus(u8"The project could not be made there (is the folder writable?).");
        }
    }

    // Restores the frame and opens the project; on failure, shows the manager again with the error.
    bool EditorApplication::OpenProject(StringView directory, bool seed)
    {
        EditorSession::OpenOptions options;
        options.seed = seed;
        m_window.ShowScreen({});
        if (m_session.Open(directory, options))
            return true;
        EnterManagerMode();
        if (m_manager)
            m_manager->SetStatus(Format(u8"The project in {} did not open (see the log).", directory).AsView());
        return false;
    }

    // File > Close Project: asks about unsaved pages, then closes the project and shows the
    // manager.
    void EditorApplication::CloseProjectToManager()
    {
        if (m_session.Project() == nullptr)
            return;
        EditorApplication* self = this;
        (void)m_pages->ConfirmUnsavedThen(u8"Save All and Close", u8"Close Without Saving", [self]()
                                          {
                                              self->Later([self]()
                                                          {
                                                              self->m_session.Close();
                                                              self->EnterManagerMode();
                                                          });
                                          });
    }

    // Exits once the unsaved pages are saved or let go; true when nothing needed asking.
    bool EditorApplication::ConfirmExit()
    {
        EditorApplication* self = this;
        return m_pages->ConfirmUnsavedThen(u8"Save All and Exit", u8"Exit Without Saving", [self]()
                                           {
                                               if (self->m_host != nullptr)
                                                   self->m_host->RequestExit();
                                           });
    }

    void EditorApplication::RegisterActions()
    {
        EditorActionRegistry& actions = m_context.Actions();
        EditorApplication* self = this;

        FileActions file;
        file.save = [self](editor::EditorPage& page) { self->m_pages->Save(page); };
        file.saveAs = [self](editor::EditorPage& page) { self->m_pages->SaveAs(page); };
        file.exit = [self]() { (void)self->ConfirmExit(); };
        // Back to the project manager: only when it launched the editor (a project given on the
        // command line keeps its one project; Exit is the way out).
        if (m_config.startInProjectManager)
            file.closeProject = [self]() { self->CloseProjectToManager(); };
        RegisterFileActions(actions, Move(file));
        EditActions edit;
        edit.discard = [self](editor::EditorPage& page)
        {
            if (!self->m_context.DiscardPage(page))
                self->m_context.Notify(editor::NoticeKind::Error,
                                       Format(u8"'{}' could not go back to its last save: its file did not read (see Console). Its changes are kept.", page.Title()).AsView());
        };
        edit.preferences = [self]() { self->OpenPreferences(); };
        edit.exportTemplates = [self]() { self->OpenTemplates(); };
        RegisterEditActions(actions, Move(edit));

        ProjectActions project;
        project.context = &m_context;
        project.settings = [self]() { self->OpenProjectSettings(); };
        project.exportPresets = [self]() { self->OpenExport(); };
        project.openCodeFolder = [self]() { (void)self->m_codeOpener->Open(StringView{}, 0, 0); };
        project.addNativeCode = [self]() { self->AddNativeCode(); };
        project.buildPlugins = [self]() { self->BuildProjectPlugins(); };
        project.reloadPlugins = [self]() { self->m_session.ReloadPlugins(); };
        project.reportResourceMemory = [self]() { EditorExport::ReportResourceMemory(self->m_session.Resources()); };
        RegisterProjectActions(actions, Move(project));

        BuildActions build;
        build.context = &m_context;
        build.cookAll = [self]() { self->m_cookService.RequestCook(false); };
        build.rebuildAll = [self]() { self->m_cookService.RequestCook(true); };
        // Cooks one page's asset, saving its changes first so the cook matches what the page shows.
        const auto cookPage = [self](editor::EditorPage& page, bool force)
        {
            if (page.IsDirty())
                self->m_pages->Save(page);
            Array<Guid> ids;
            ids.PushBack(page.InstanceId());
            self->m_cookService.RequestCookFor(Move(ids), force);
        };
        build.cookPage = [cookPage](editor::EditorPage& page) { cookPage(page, false); };
        build.rebuildPage = [cookPage](editor::EditorPage& page) { cookPage(page, true); };
        build.reimportPage = [self](editor::EditorPage& page)
        {
            String why;
            RefPtr<AssetImport::Session> session = self->m_assetImport->BeginReimport(page.InstanceId(), why);
            if (!session)
            {
                self->m_context.Notify(editor::NoticeKind::Warning, why.AsView());
                return;
            }
            self->ReviewImport(Move(session));
        };
        RegisterBuildActions(actions, Move(build));

        GameActions game;
        game.context = &m_context;
        game.play = [self]() { self->m_pages->OpenGame(false); };
        game.playNewInstance = [self]() { self->m_pages->OpenGame(true); };
        game.openSaves = [self]() { self->OpenPlaySaves(); };
        game.clearSaves = [self]() { self->AskClearPlaySaves(); };
        RegisterGameActions(actions, Move(game));

        ViewActions view;
        view.resetLayout = [self]() { self->m_dock.ResetLayout(); };
        view.assets = [self]() { self->m_dock.Present(kPanelAssets); };
        view.console = [self]() { self->m_dock.Present(kPanelConsole); };
        view.mcp = [self]() { self->m_dock.Present(kPanelMcp); };
        view.profiler = [self]() { self->m_dock.Present(kPanelProfiler); };
        view.profilerRecording = [self]() { return self->m_profiler && self->m_profiler->IsRecording(); };
        view.profilerRecord = [self]()
        {
            if (!self->m_profiler)
                return;
            self->m_dock.Present(kPanelProfiler);
            self->m_profiler->IsRecording() ? self->m_profiler->Stop() : self->m_profiler->Start();
        };
        view.screenshot = [self]() { self->TakeEditorScreenshot(); };
        view.commandPalette = [self]() { self->OpenCommandPalette(); };
        RegisterViewActions(actions, Move(view));

        HelpActions help;
        help.about = [self]() { self->ShowAbout(); };
        RegisterHelpActions(actions, Move(help));
    }

    void EditorApplication::AddNativeCode()
    {
        editor::EditorProject* project = m_session.Project();
        gui::SceneRoot* root = m_window.Root();
        if (project == nullptr || root == nullptr)
            return;
        // The parts to scaffold, asked first: those the game's package has show checked.
        NativeCodeRequest request;
        if (const Optional<editor::GamePackage> package = editor::FindGamePackage(*project))
        {
            request.path = package->path;
            request.existing = package->parts;
        }
        else
            request.path = Format(u8"{}/{}", engine::project::kProjectPluginsDir,
                                  editor::NativeTargetNameFromProjectName(project->Settings().name.AsView()));
        EditorApplication* self = this;
        request.accepted = [self](Span<const foundation::runtime::PluginPartKind> parts)
        {
            editor::EditorProject* open = self->m_session.Project();
            if (open == nullptr)
                return;
            const Status scaffolded = editor::ScaffoldGamePackage(*open, parts);
            if (scaffolded.IsOk())
                self->m_context.Notify(editor::NoticeKind::Success,
                                       u8"Native code scaffolded in the game's plugin package - use Project > Build Project Plugins, then Reload.");
            else if (scaffolded.Code() == ErrorCode::AlreadyExists)
                self->m_context.Notify(editor::NoticeKind::Warning, u8"Those parts are there already, or Plugins/ holds another folder of that name - nothing was touched.");
            else
                self->m_context.Notify(editor::NoticeKind::Error, u8"Native scaffold failed (see Console).");
        };
        m_nativeCodeDialog = NativeCodeDialog::Open(m_editorAllocator, *root, m_window.LoadMarkup(NativeCodeDialog::kPath), Move(request));
    }

    void EditorApplication::BuildProjectPlugins()
    {
        editor::EditorProject* project = m_session.Project();
        if (project == nullptr || editor::ProjectPackageDirs(*project).IsEmpty())
        {
            m_context.Notify(editor::NoticeKind::Info, u8"The project has no plugin packages of its own - Project > Add Native Code... first.");
            return;
        }
        editor::EditorContext* context = &m_context;
        // Said when it starts, not only when it ends: the first build of a project's plugins
        // configures and compiles the engine beside them, which takes minutes.
        m_context.Notify(editor::NoticeKind::Info,
                         u8"Building the project's plugins - this takes a few minutes (see Console).");
        (void)m_context.Tasks().Submit(
            u8"Plugin Build", [project](TaskContext&) -> Status { return editor::BuildProjectPlugins(*project); },
            [context](Status built) // main thread
            {
                if (built.IsOk())
                    context->Notify(editor::NoticeKind::Success, u8"Project plugins built - Project > Reload Project Plugins to pick them up.");
                else
                    context->Notify(editor::NoticeKind::Error, u8"Project plugin build failed (see Console).");
            },
            m_context.BuildLane());
    }

    // What the editor runs on (BuildLine): this build's configuration, the graphics API and the
    // adapter of the device it draws with.
    String EditorApplication::BuildLine() const
    {
        auto* graphics = m_host != nullptr ? m_host->Graphics() : nullptr;
        return app::BuildLine(GetBuildConfigName(), graphics != nullptr ? graphics->ApiName() : StringView{},
                              graphics != nullptr ? graphics->Adapter().name.AsView() : StringView{});
    }

    // Shows this build's identity in a message box over the editor, with a button that copies it.
    void EditorApplication::ShowAbout()
    {
        foundation::gui::SceneRoot* root = m_window.Root();
        if (root == nullptr)
            return;
        const String identity =
            engine::project::BuildIdentity(StringView(reinterpret_cast<const char8_t*>(BuildStamp())), BuildNumber());
        EditorApplication* self = this;
        const String build = BuildLine();
        RefPtr<foundation::gui::MessageBox> about = MakeAboutBox(
            m_editorAllocator, identity.AsView(), build.AsView(),
            [self](StringView line)
            {
                foundation::gui::SceneRoot* r = self->m_window.Root();
                foundation::gui::EventDispatcher* dispatcher = r != nullptr ? r->GetEventDispatcher() : nullptr;
                (void)self->m_context.CopyText(dispatcher != nullptr ? dispatcher->GetClipboard() : nullptr, line,
                                               u8"the version");
            });
        about->OpenModal(*root);
    }

    void EditorApplication::OnUpdate(runtime::IApplicationHost& host, f32 dt)
    {
        // How the user leaves the main window, once it is up.
        if (!m_starting && host.Shell() != nullptr && host.Shell()->WindowManager() != nullptr)
            m_windowPlace.Observe(host.Shell()->MainWindow(), host.Shell()->WindowManager()->Capabilities().placesWindows);
        // Each step is scoped, so a frame capture accounts for the whole update.
        {
            PROFILE_SCOPE("Editor.Pumps");
            if (m_mcp)
                m_mcp->Pump(); // a waiting agent call is answered here: tools touch main-thread state
            if (m_releaseFiles)
                (void)m_releaseFiles->Pump(); // --release-files <folder>: before the client asks again
            if (m_manager)
                m_manager->Tick(); // the Samples tab's fetches and downloads, which go on while a project is open
        }

        // The embedded runtime's frame first (fixed steps in BeginFrame, interpolation in Update):
        // pages then read fresh state. EndFrame closes after the scene bracket (OnRenderWindow).
        if (m_embeddedApp)
        {
            PROFILE_SCOPE("Editor.Runtime");
            const f32 scaled = dt * m_runtimeContext.TimeScale();
            m_runtimeContext.BeginFrame(dt);
            m_runtimeContext.Update(scaled);
            m_runtimeContext.PostUpdate(scaled);
            // Every application run's script ticks once a frame here, however many Game tabs.
            m_embeddedApp->OnUpdate(*m_embeddedHost, dt);
        }
        {
            PROFILE_SCOPE("Editor.Captures");
            UpdateCaptures(host, dt);
            if (editor::ThumbnailStage* stage = m_session.Stage())
                stage->Update(); // take and stage the next queued GPU thumbnail
        }
        // Report cook and job progress on the status line, and start an export that was waiting on
        // its cook.
        EditorApplication* self = this;
        {
            PROFILE_SCOPE("Editor.Cook");
            m_cookService.Update(Function<void(StringView)>{[self](StringView line) { self->m_context.SetStatus(line); }});
            m_session.UpdateCodeFolders();
            if (m_export)
                m_export->Pump();
        }
        {
            // The editor's long work: the import previews' reads, done off this thread; their
            // completions run here, their lines go to the status bar as the job service's do.
            PROFILE_SCOPE("Editor.Tasks");
            m_context.Tasks().Pump(Function<void(const TaskHandle&, StringView)>{[self](const TaskHandle&, StringView line) { self->m_context.SetStatus(line); }});
            UpdateStatusBar();
        }
        if (foundation::resource::ResourceManager* resources = m_session.Resources())
        {
            PROFILE_SCOPE("Editor.Resources");
            resources->Pump();           // async loads finish
            resources->CollectGarbage(); // products a hot reload replaced go
        }
        {
            PROFILE_SCOPE("Editor.Log");
            DrainLog();
        }
        if (m_profiler)
        {
            PROFILE_SCOPE("Editor.Profiler");
            m_profiler->Update(); // take the frames recorded since the last update, while recording
        }
        if (m_mcpPanel)
        {
            PROFILE_SCOPE("Editor.McpPanel");
            m_mcpPanel->Update(); // the host's state and the calls agents made since
        }
        if (m_assets)
        {
            PROFILE_SCOPE("Editor.Assets");
            m_assets->Refresh();
        }
        // Files dropped on the window: imported into the group the Assets panel shows.
        if (host.Shell() != nullptr)
        {
            Array<foundation::shell::DroppedFile> dropped(m_editorAllocator);
            host.Shell()->DrainDroppedFiles(dropped);
            if (!dropped.IsEmpty())
            {
                Array<String> paths(m_editorAllocator);
                for (const foundation::shell::DroppedFile& file : dropped)
                    paths.PushBack(file.path);
                String ignored; // with no project and no manager, a drop does nothing
                (void)DropFiles(paths.AsSpan(), ignored);
            }
        }
        {
            PROFILE_SCOPE("Editor.Window");
            m_window.Update(dt);
        }
        {
            PROFILE_SCOPE("Editor.Pages");
            m_pages->Update(host, dt); // after the GUI laid out: viewport rects are current
        }
        if (m_importWindow)
        {
            PROFILE_SCOPE("Editor.ImportWindow");
            m_importWindow->OnUpdate(host, dt); // the same for the import window's preview (a model's view)
        }
        if (m_home)
        {
            PROFILE_SCOPE("Editor.Home");
            m_home->Refresh();
        }
        // What the pages and panels showed, hid or changed above is laid out before the draw: a
        // badge shown as a run starts is drawn in its place, not first in its bar's corner.
        m_window.LayOutChanges();
    }

    // Updates the status bar: the running job (its title, progress and step count), else a cook
    // (of unknown length), and the MCP item: its port or off, and the tool of a call still running.
    void EditorApplication::UpdateStatusBar()
    {
        EditorStatusBar* status = m_window.StatusBar();
        if (status == nullptr)
            return;
        if (const RefPtr<TaskHandle> job = m_context.Tasks().RunningIn(m_context.BuildLane()))
        {
            const TaskProgress progress = job->Progress();
            const String name = progress.step.IsEmpty() ? String(job->Name()) : Format(u8"{}: {}", job->Name(), progress.step);
            const String count = progress.stepCount > 0 ? Format(u8"{} of {}", progress.stepIndex + 1, progress.stepCount) : String();
            status->SetJob(name.AsView(), progress.fraction, count.AsView());
        }
        else if (m_cookService.IsCooking())
            status->SetJob(u8"Cooking", -1.0f, {});
        else if (status->ShowsJob())
            status->ClearJob();
        const EditorMcpHost* host = m_mcp ? m_mcp->Host() : nullptr;
        if (host != nullptr && host->IsRunning())
        {
            const McpActivity::Entry* running = m_mcp->Activity().RunningCall();
            const String& client = m_mcp->Client().name;
            status->SetAgent(true, Format(u8"MCP {}", host->BoundPort()).AsView(), running != nullptr ? running->tool.AsView() : StringView{},
                             client.IsEmpty() ? Format(u8"MCP: listening on 127.0.0.1:{}. Show the MCP panel", host->BoundPort()).AsView()
                                              : Format(u8"MCP: listening on 127.0.0.1:{}, {} connected. Show the MCP panel", host->BoundPort(), client).AsView());
        }
        else
            status->SetAgent(false, u8"MCP off", {}, u8"MCP: stopped. Show the MCP panel to start it");
    }

    // Window screenshots: writes the last frame's captures, fails those for windows that are gone
    // and tells the user; also runs the command line's timed screenshot, rebuild and exit.
    void EditorApplication::UpdateCaptures(runtime::IApplicationHost& host, f32 dt)
    {
        if (auto* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr)
            m_windowCapture.Complete(*gfx->Raw(), host.Subsystems().Allocator());
        if (m_windowCapture.Busy())
        {
            Array<u32> open(m_editorAllocator);
            if (host.Shell() != nullptr && host.Shell()->WindowManager() != nullptr)
                for (foundation::shell::IWindow* window : host.Shell()->WindowManager()->Windows())
                    if (window != nullptr && window->IsOpen())
                        open.PushBack(window->Id());
            m_windowCapture.FailMissing(Span<const u32>(open.Data(), open.Size()));
        }
        if (m_announceScreenshot && !m_windowCapture.Busy())
        {
            m_announceScreenshot = false;
            const Array<WindowShot> shots = m_windowCapture.Shots();
            if (!shots.IsEmpty() && shots[0].state == WindowCaptureState::Written)
                m_context.Notify(editor::NoticeKind::Success, Format(u8"Screenshot saved: {}", shots[0].path.AsView()).AsView());
            else
                m_context.Notify(editor::NoticeKind::Error, u8"The screenshot failed (the Console, category Screenshot, says why)");
        }
        const bool screenshotRequested = !m_config.screenshotPath.IsEmpty();
        if (m_config.autoExitSeconds <= 0.0f && m_config.autoRebuildSeconds <= 0.0f && !screenshotRequested)
            return;
        m_elapsed += dt;
        if (m_config.autoExitSeconds > 0.0f && m_elapsed >= m_config.autoExitSeconds)
            host.Shell()->RequestExit();
        if (m_config.autoRebuildSeconds > 0.0f && !m_autoRebuilt && m_elapsed >= m_config.autoRebuildSeconds)
        {
            m_autoRebuilt = true;
            m_cookService.RequestCook(true);
        }
        if (screenshotRequested && !m_screenshotFired && m_elapsed >= m_config.screenshotAfterSeconds)
        {
            m_screenshotFired = true; // one shot: the next main-window frame records it
            if (graphics::RenderWindow* main = host.MainRenderWindow(); main != nullptr)
            {
                WindowShotRequest request;
                request.window = main->Window().Id();
                request.main = true;
                request.path = m_config.screenshotPath;
                m_windowCapture.Request(Span<const WindowShotRequest>(&request, 1));
            }
        }
        // The capture settles a frame or two after it fires; Busy clears whether it was written or failed.
        if (screenshotRequested && m_config.screenshotExit && m_screenshotFired && !m_windowCapture.Busy())
            host.Shell()->RequestExit();
    }

    void EditorApplication::OnRenderWindow(runtime::IApplicationHost& host, graphics::FrameContext& frame)
    {
        // Every page's viewport content renders in the main window's frame, inside one
        // scene-renderer bracket, before the GUI draws: floats' windows sample what it made.
        if (frame.valid && frame.window == host.MainRenderWindow())
        {
            if (m_sceneRenderer != nullptr)
                m_sceneRenderer->BeginRendering(*frame.encoder, frame.frameIndex);
            {
                PROFILE_SCOPE("Editor.PagesRender");
                m_pages->Render(host, frame);
            }
            if (m_importWindow)
            {
                PROFILE_SCOPE("Editor.ImportWindowRender");
                m_importWindow->OnRenderWindow(host, frame); // the import window's model preview
            }
            if (editor::ThumbnailStage* stage = m_session.Stage())
                stage->Render(frame); // a thumbnail in the same bracket
            if (m_sceneRenderer != nullptr)
            {
                PROFILE_SCOPE("Editor.SceneEnd");
                m_sceneRenderer->EndRendering();
            }
            {
                PROFILE_SCOPE("Editor.AfterScene");
                m_pages->AfterSceneRender(host, frame); // overlays on the composed targets (the Game tab's UI)
                if (m_embeddedApp)
                    m_runtimeContext.EndFrame();
            }
        }
        {
            PROFILE_SCOPE("Editor.WindowRender");
            m_window.Render(frame);
        }
        // A window screenshot: this window's finished backbuffer, the GUI included, when one is armed;
        // OnUpdate writes it next frame.
        if (frame.valid && frame.window != nullptr && frame.encoder != nullptr && host.Graphics() != nullptr && host.Graphics()->Raw() != nullptr)
            m_windowCapture.Record(*host.Graphics()->Raw(), *frame.encoder, frame.window->Window().Id(), frame.backbuffer,
                                   frame.window->Swap()->Format(), frame.width, frame.height);
    }

    Array<u32> EditorApplication::CapturableWindows()
    {
        Array<u32> windows(m_editorAllocator);
        if (m_host == nullptr)
            return windows;
        graphics::RenderWindow* main = m_host->MainRenderWindow();
        if (main == nullptr || !main->Window().IsOpen() || main->Window().IsMinimized())
            return windows; // a minimised editor draws no frame
        windows.PushBack(main->Window().Id());
        if (m_host->Shell() != nullptr && m_host->Shell()->WindowManager() != nullptr)
            for (foundation::shell::IWindow* window : m_host->Shell()->WindowManager()->Windows())
                if (window != nullptr && window->Id() != main->Window().Id() && window->IsOpen() && !window->IsMinimized())
                    windows.PushBack(window->Id());
        return windows;
    }

    void EditorApplication::TakeEditorScreenshot()
    {
        const Array<u32> windows = CapturableWindows();
        if (windows.IsEmpty())
            return;
        WindowShotRequest request;
        request.window = windows[0];
        request.main = true;
        request.path = NewScreenshotPath(u8"editor");
        if (request.path.IsEmpty())
        {
            m_context.Notify(editor::NoticeKind::Error, u8"Could not create the screenshots folder");
            return;
        }
        m_windowCapture.Request(Span<const WindowShotRequest>(&request, 1));
        m_announceScreenshot = true;
    }

    void EditorApplication::OnShutdown(runtime::IApplicationHost& host)
    {
        if (auto* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr)
            m_windowCapture.Release(*gfx->Raw()); // the readback buffers, while the device lives
        // The main window as the user leaves it, for the next run.
        if (m_windowPlace.Remember(m_editorSettings))
            (void)editor::SaveEditorSettingsToUserData(m_editorSettings);
        if (host.Shell() != nullptr)
            host.Shell()->OnMainWindowCloseRequested = {};
        if (m_focusListener != 0 && m_window.Host() != nullptr)
            m_window.Host()->RemoveWindowEventListener(m_focusListener);
        m_focusListener = 0;
        m_session.Close(); // the MCP host, the cook, the native module and the resources, in order
        if (m_mcp)
            m_mcp->Stop(u8"the editor closed");
        m_mcp.Reset();
        m_cookService.Shutdown(); // joins a cook in flight
        if (m_embeddedApp)
        {
            m_embeddedApp->OnShutdown(*m_embeddedHost);
            m_runtimeContext.Shutdown();
        }
        m_preferences.Reset();
        m_manager.Reset();
        m_http.Reset(); // after the manager, which cancels its requests as it goes
        m_releaseFiles.Reset();
        m_tls.Reset();
        m_palette.Reset();
        m_menus.Reset();
        m_shortcuts.Reset();
        m_dock.Close(); // its floating windows, then the GUI, before the device goes away
        m_console.Reset();
        m_profiler.Reset();
        m_mcpPanel.Reset();
        m_window.Close();
    }
}
