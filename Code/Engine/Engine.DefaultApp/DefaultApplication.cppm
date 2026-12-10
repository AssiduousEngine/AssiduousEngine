// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::DefaultApp - the `engine.defaultapp` module.
//
// DefaultApplication: an opinionated IApplication base that registers the standard
// engine subsystems. A game that wants the batteries-included engine writes
// `class MyGame : DefaultApplication` and adds its own subsystems in Configure
// (calling the base first); a game that wants only its own subsystems implements
// IApplication directly and links none of this.
//
// This lives in its own library, separate from foundation.runtime.client, so the base client
// never pulls in the engine subsystem libraries. It registers all standard gameplay subsystems
// (the editor embeds this same class against its runtime context, so subsystem registration
// lives here, not in entry points) and owns the game-script lifecycle (the `Game` class
// bracket), which the player and the editor's Game tab both use instead of keeping copies.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module engine.defaultapp;
export import foundation.rhi.capture; // ScreenshotCapture and the --screenshot flags (this API takes ScreenshotOptions)
export import :profiler_overlay; // ProfilerOverlayHost (F3, --profile-overlay)
export import :quality; // the quality levels a run offers, and the player's saved choice
export import :display; // how a run's window presents, and the player's saved choice

import foundation.core;
import foundation.rhi;
import foundation.runtime;              // PluginHost (the process's plugins, CreatePluginHost)
import foundation.runtime.client;       // IApplication, IApplicationHost, ClientServices
import engine.run; // ApplicationRun: this app's running game (scene and script bracket)
import foundation.shell;                // IShell, IKeyboard, KeyCode (the profile-dump hotkey)
import foundation.graphics;             // GraphicsDevice, FrameContext
import foundation.vfs;                  // the data root: ResolveDataRoot and the NativeFileSystem mounted over it
import foundation.scene;                // Scene
import engine.scene;      // SceneSubsystem (the standard scene driver)
import engine.render;     // RenderSubsystem (the standard renderer)
import engine.animation; // AnimationSubsystem (drives skeletal animation from the scene)
import foundation.input;               // the action model/runtime
import engine.input;     // InputSubsystem and the Input facade
import foundation.script;              // IScriptManager/Context (the game script)
import foundation.script.resource;     // BehaviorClass (the cooked game class StartRunBehavior takes)
import engine.behavior;    // BehaviorSubsystem (behaviors and the run's shared context)
import foundation.resource;            // ResourceManager (owned or borrowed: see the infrastructure preset)
import foundation.content;             // IContentDatabase (preset by the entry point)
import foundation.scene.resource;      // SceneDocument (product-type registration)
import engine.gui; // the engine's GUI on foundation.gui
import engine.composition; // FullSceneComposition (the one source of scene assembly)
import engine.domain;      // DomainModule (a plugin's, whose factories follow it)
import foundation.net;                 // UdpSocket / DatagramEndpoint (the transport)
import foundation.net.replication;     // NetworkId / StateReplication (the spawn handler)
import foundation.net.manager;   // NetworkManager, NetworkStartup/StartNetworking and the Net facade
import foundation.run;           // RunRegistry: the live runs, for every subsystem
import engine.net; // NetworkSubsystem (injects the NetworkComponentManager into scenes)
import foundation.profiler;      // the CPU scope profiler (P-key dump)

namespace core = foundation::core;
namespace net = foundation::net;   // NetworkManager, NetworkStartup and the Net facade
using namespace foundation::runtime; // foundation runtime: IApplication/IApplicationHost/Subsystem/Context
using namespace foundation::shell; // IShell and the input/window types
using namespace foundation::graphics; // GraphicsDevice/RenderWindow/FrameContext

export namespace engine::runtime
{
    // Foundation aliases (sibling engine::* namespaces would otherwise shadow these).
    namespace net = foundation::net;

    /// Lays the plugin's data folder `folder` (its package's Data/) over `data` under the plugin's
    /// id, so a file it holds is read at the path it would have under the data root. True when laid
    /// or when there is no such folder; false, logged naming both, when a file in it is already in
    /// the mount.
    bool LayPluginData(foundation::vfs::LayeredFileSystem& data, core::StringView id, core::StringView folder);
    /// Lays the data folder of every plugin the running binary has: the packages the build listed
    /// beside it (a source checkout's), and the copies an editor distribution keeps under
    /// `dataRoot` (Plugins/<id>/Data).
    void LayOwnPluginData(foundation::vfs::LayeredFileSystem& data, core::StringView dataRoot);

    class DefaultApplication : public IApplication,
                               public foundation::scene::ISceneObserver,
                               public engine::IPluginDomainObserver
    {
    public:
        // Press P to print the previous frame's CPU scope tree and per-pass GPU timing. A game
        // subclass that overrides OnUpdate should call DefaultApplication::OnUpdate(host, dt) to
        // keep the hotkey. (It reads the GPU timestamps after a device stall, which is fine for an
        // on-demand dump.)
        void OnUpdate(IApplicationHost& host, core::f32 deltaTime) override;

        // Ticks the game script with gameplay time: dt x the context scale x the primary scene's
        // scale (per-scene time). Subclasses overriding OnUpdate call the base to keep the script
        // (and the profile hotkey) alive.
        void TickRunBehavior(IApplicationHost& host, core::f32 deltaTime);

        // Registers all standard engine subsystems. A game subclass overrides this, calls
        // DefaultApplication::Configure(host) first, then adds its own. Entry points (player,
        // editor) do not register gameplay subsystems; this is the one place.
        void Configure(IApplicationHost& host) override;

        [[nodiscard]] engine::behavior::BehaviorSubsystem* Scripts() const noexcept;

        /// The app's primary running game. The launch flow creates the game scene in its
        /// Scenes() manager so it groups, ticks and renders as this run's scenes.
        [[nodiscard]] ApplicationRun& PrimaryRun() noexcept { return m_primaryRun; }
        /// The live runs (null before Configure); also on the subsystem manager, for subsystems. A
        /// run the app does not make (an editor scene page's) joins them here.
        [[nodiscard]] foundation::run::RunRegistry* Runs() noexcept { return m_runs.Get(); }

        /// The primary instance's scene group: a scene created here renders (the app renders
        /// instance scenes; there is no default manager). Returns SceneManager& directly so callers
        /// need not name ApplicationRun.
        [[nodiscard]] foundation::scene::SceneManager& PrimaryScenes() noexcept;

        /// Create an additional running game (multi-instance play in editor, an in-editor headless
        /// dedicated server). Wired like the primary: its scene group ticks on the Context lane and
        /// its run host gets the app services. Stable address (UniquePtr), so the SceneSubsystem's
        /// borrowed manager pointer stays valid. Returns null before Configure ran.
        [[nodiscard]] ApplicationRun* CreateRun(bool headless = false);

        /// Destroy an extra instance (a "Play New Instance" tab closing). Unregisters its scene
        /// manager from the SceneSubsystem (else a dangling borrowed pointer is ticked and
        /// rendered), tears down its run host, and frees it. The primary instance is permanent (a
        /// member), so this is a no-op for it.
        void ReleaseRun(ApplicationRun* instance);

        [[nodiscard]] engine::input::InputSubsystem* Input() const noexcept { return m_input; }

        /// Preset before Configure: the primary instance enters a server or client role at startup
        /// (default: single-player, no socket). The player's launch flow and the editor's Game tab
        /// fill this from project settings. Extra instances go online at runtime via the Net facade.
        void SetNetworkStartup(const net::NetworkStartup& startup) { m_netStartup = startup; }
        /// The primary instance's live endpoint (null when offline or single-player).
        [[nodiscard]] net::NetworkManager* Net() const noexcept { return m_primaryRun.NetEndpoint(); }

        // Networking's per-frame transport pump lives in engine::net::NetworkSubsystem::PostUpdate;
        // the app does not override OnFixedUpdate for it (the base app-level fixed hook stays
        // available for other apps).
        /// The engine's GUI subsystem, there whenever the GUI is built.
        [[nodiscard]] engine::gui::GuiSubsystem* GUI() const noexcept { return m_gui; }

        /// The game draws at `width` x `height`, fitted into the window by `fit` (the bars black),
        /// and its screen UI lays out at that size and draws crisp at the window's; its pointer
        /// reads in render pixels. Nought on either axis draws at the window's own size. After
        /// Configure.
        void SetRenderResolution(core::u32 width, core::u32 height, core::FitMode fit);
        /// The shape the game is made for: on a window of the other shape it is presented turned a
        /// quarter, with input turned back. Any takes the window's shape.
        void SetOrientation(core::ScreenOrientation orientation);
        [[nodiscard]] core::ScreenOrientation Orientation() const noexcept { return m_orientation; }
        [[nodiscard]] bool HasRenderResolution() const noexcept { return m_renderWidth > 0 && m_renderHeight > 0; }

        /// Preset before Configure: an explicit data-root directory (from `--data-root`);
        /// empty means discover it (the `Data/.dataroot` walk from the executable, then the cwd).
        /// Configure resolves it once, mounts a filesystem over it, and hands that mount to every
        /// subsystem that reads engine data (shaders, the built-in UI font). With no root it logs
        /// an error and calls RequestExit(1); there is no compile-time path fallback.
        void SetDataRoot(core::StringView directory) { m_dataRootOverride = core::String(directory); }
        /// Preset before Configure: the data mount itself, made by the host, for engine data that
        /// is not a folder (an Android app's, under its APK's assets/Data, read in place). No data
        /// root is resolved then, and DataRoot() stays empty.
        void SetDataFileSystem(core::UniquePtr<foundation::vfs::IFileSystem> mount) { m_dataFileSystem = core::Move(mount); }
        /// The resolved data-root directory (valid after Configure; empty = not found).
        [[nodiscard]] core::StringView DataRoot() const noexcept { return m_dataRoot.AsView(); }
        /// The mount over the data root (valid after Configure). Subsystems and samples read
        /// engine data through it by data-relative path ("Engine/Fonts/...", "Engine/Shaders/...").
        [[nodiscard]] foundation::vfs::IFileSystem& DataFileSystem() noexcept
        {
            return *m_dataLayers;
        }
        /// Preset before Configure: a layered data mount the host made and keeps (the editor reads
        /// its own files through the same one), borrowed; plugin packages are laid on it. No data
        /// root is resolved then.
        void SetDataLayers(foundation::vfs::LayeredFileSystem& mount) { m_dataLayers = &mount; }
        /// Lays the `Data/` folder of each project package `enabled` names that the plugin host
        /// loaded over the data mount, under the plugin's id, so a file it holds is read at the path
        /// it would have under the data root. Called after the project's plugins load; they come off
        /// again with the plugin host (DestroyPluginHost). The packages the binary links are laid in
        /// Configure, from the list the build writes beside it. A package whose Data/ holds a file
        /// already in the mount is not laid, and that is logged naming both.
        void LayProjectPluginData(core::StringView projectDir, core::Span<const foundation::runtime::EnabledPlugin> enabled);

        /// The process's plugin host, for `role`: over this app's subsystem manager, checking
        /// plugins against this engine's version, and given what this app offers its plugins (the
        /// client services, its host and data mount, and the engine's service for Engine parts).
        /// One per process, owned by the app: the caller adds the plugins it links and loads the
        /// enabled ones. A host made before is unloaded and replaced (the editor makes one per open
        /// project). The app destroys it in OnShutdown, so no plugin outlives the subsystems it
        /// added to, and an app overriding OnShutdown calls this one. Null before Configure.
        [[nodiscard]] foundation::runtime::PluginHost* CreatePluginHost(foundation::runtime::HostRole role);
        /// Unloads the process's plugins and destroys their host (nothing when there is none).
        /// `closeLibraries` false keeps their shared libraries mapped (a hot reload of them).
        void DestroyPluginHost(bool closeLibraries = true);
        /// The process's plugin host, or null when none is made.
        [[nodiscard]] foundation::runtime::PluginHost* Plugins() const noexcept { return m_plugins.Get(); }

        // ---- infrastructure preset: shared pieces are handed in before Startup; anything not
        // preset the app creates for itself and owns. The editor presets its existing manager (a
        // second manager over the same cooked DB would load every product twice); the player
        // presets its cooked DB and lets the app build the manager. ----

        /// Borrow an existing manager (editor). Wins over SetContentDatabase.
        void SetResourceManager(foundation::resource::ResourceManager* borrowed) noexcept;
        /// Late-bind a borrowed manager after OnStartup (the editor's project manager opens and
        /// closes projects at runtime): sets the borrow and registers the app's standard resource
        /// factories into it, as OnStartup does for a preset manager. Pass null to detach (the
        /// editor destroys the old manager after this returns; the app's lazy Resources()
        /// consumers all tolerate null between projects).
        void AttachResourceManager(foundation::resource::ResourceManager* borrowed,
                                   IApplicationHost& host);
        /// The cooked-content database the app should build its own manager over (player).
        void SetContentDatabase(foundation::content::IContentDatabase* database) noexcept;
        /// The same, over a layered view (a game run from its project folder: its cooked products
        /// over its sources): the manager this application makes over it gives the view its
        /// predicate while it lives, so the authored records its factories read (a prefab) come
        /// from beneath, and takes it back before it goes.
        void SetContentDatabase(foundation::content::LayeredContentDatabase& view) noexcept;
        /// The database scenes load from: a script's loadScene and loadSceneAsync resolve their
        /// ids in it. A game run from its project folder names its sources here, as its content
        /// database is its cooked one over them, which lets no scene through. Unnamed, it is the
        /// content database (the editor, an exported game: one database holds them all). Spawns
        /// load their prefabs through the resources instead.
        void SetSceneDatabase(foundation::content::IContentDatabase* database) noexcept;
        [[nodiscard]] foundation::content::IContentDatabase* SceneDatabase() const noexcept;
        [[nodiscard]] foundation::resource::ResourceManager* Resources() const noexcept;

        // Registers the runtime product types and the standard resource factories into the
        // preset or created manager. Subclasses overriding OnStartup call the base after
        // presetting the database or manager.
        void OnStartup(IApplicationHost& host) override;

        /// Leaving play: the runs' scenes go while the subsystems they live in are alive (the host
        /// shuts the subsystems down next, and calls OnShutdown after that).
        void OnExit(IApplicationHost& host) override;
        void OnShutdown(IApplicationHost&) override;

        // Going to the background, each run writes what its game saved: the platform may end the
        // app there without asking, and a run's save is otherwise written as the run ends.
        void OnEnterBackground(IApplicationHost&) override;

        // ---- screenshots ----

        /// Capture the next presented frame of the main window to `path` as a PNG. F11 does this
        /// with a timestamped name in the working directory; --screenshot does it at a chosen
        /// frame. The write lands one frame later (the GPU has to finish the copy first).
        void CaptureScreenshot(core::StringView path);
        /// The --screenshot flags (ScreenshotOptionsFromArguments): capture at frame N or after
        /// S seconds, optionally exit once written. OnCommandLine reads them for every app.
        void SetScreenshotOptions(foundation::rhi::ScreenshotOptions options) { m_screenshotOptions = core::Move(options); }
        void OnCommandLine(int argc, char** argv) override; // --screenshot ..., --profile-overlay
        /// Show the profiler overlay once the GUI is up (`--profile-overlay`; the web player's
        /// `?profile-overlay`). F3 toggles it at any time.
        void SetProfilerOverlayAtStart(bool shown) noexcept { m_profilerOverlayAtStart = shown; }
        /// The overlay host, made on first use; it shows on this app's GUI.
        [[nodiscard]] ProfilerOverlayHost& ProfilerOverlay();
        /// Whether the host exists at all: OnShutdown takes it down with the GUI it drew on, so
        /// nothing of it outlives that GUI's element tables.
        [[nodiscard]] bool HasProfilerOverlay() const noexcept { return m_profilerOverlay.Get() != nullptr; }
        /// Exit the host after this many seconds of updates (0 = never). The player's --exit-after.
        void SetExitAfterSeconds(core::f32 seconds) noexcept { m_exitAfterSeconds = seconds; }
        /// `--measure <frames>`: after a warm-up, average this many frames from the profiler (every
        /// CPU scope and GPU pass, per frame), print them, write them to `--measure-out <file>` if
        /// given, and exit. For numbers that compare across builds; measure a RelWithDebInfo build.
        void SetMeasureFrames(core::u64 frames) noexcept { m_measureFrames = frames; }
        [[nodiscard]] bool Measuring() const noexcept { return m_measureFrames > 0; }
        /// What the measurement's report names as the scene measured (a sample's own settings).
        void SetMeasureLabel(core::StringView label) { m_measureLabel = core::String(label); }

    protected:
        /// The base OnRenderWindow is RenderFrame then FinishFrame. A subclass that draws its own
        /// overlay (ImGui, a HUD) overrides OnRenderWindow and calls the two around it, so the
        /// overlay is in the screenshot: RenderFrame(host, frame); <overlay>; FinishFrame(host, frame).
        /// RenderFrame: every instance's scenes and the window-space overlays into the backbuffer.
        void RenderFrame(IApplicationHost& host, FrameContext& frame);
        /// FinishFrame: the last thing before the host presents, the armed screenshot copy off
        /// the backbuffer (in RenderTarget state, left in RenderTarget state).
        void FinishFrame(IApplicationHost& host, FrameContext& frame);

    public:
        /// ISceneObserver: every composed scene's PrefabSpawnSystem gets the app's resource
        /// manager, which its prefabs load through; the scene knows nothing of content, the app
        /// owns it.
        void OnSystemsReady(foundation::scene::Scene& scene) override;

        /// IPluginDomainObserver: a plugin's resource factories follow its domain. A plugin that
        /// loads after the app's manager exists (the player's load after the startup, the editor's
        /// on a reload) has its factories created and registered as it loads; one that unloads has
        /// them taken out of the manager, with what they made, before its library closes.
        void OnDomainAdded(const engine::DomainModule& module) override;
        void OnDomainRemoved(const engine::DomainModule& module) override;

        // ---- the game script (a `Game` class: construct new(), onStart(), onUpdate(dt),
        // onStop(), all optional except the class). Faults disable the script, not the game. ----

        /// The scene whose time scale the behavior's onUpdate(dt) follows. Set by the launch flow;
        /// null means context time.
        void SetPrimaryScene(foundation::scene::Scene* scene) noexcept;
        [[nodiscard]] foundation::scene::Scene* PrimaryScene() const noexcept;

        /// Optional per-run error sink (the editor surfaces notices); set before
        /// StartRunBehavior, cleared automatically on StopRunBehavior.
        void SetRunBehaviorErrorHandler(foundation::script::IScriptErrorHandler* handler) noexcept;

        /// Compiles and launches the cooked game class, delegated to the run's ApplicationRun, with
        /// the class's declared handlers so its on<Event> inbox hears the run bus. The caller binds
        /// the class (the player: from its content DB).
        bool StartRunBehavior(foundation::script::BehaviorClass& scriptClass);

        /// onStop() and release (idempotent; the update fault path also lands here). The run host tears
        /// down via the scene-stop observer once the run's scene stops.
        void StopRunBehavior() { m_primaryRun.StopRunBehavior(); }
        [[nodiscard]] bool RunBehaviorRunning() const noexcept { return m_primaryRun.RunBehaviorRunning(); }

        // Default render: draw every active scene into the window via the RenderSubsystem.
        // A game overrides this for custom rendering. (Single scene: multiple active scenes
        // would each clear; compositing is not handled here.)
        void OnRenderWindow(IApplicationHost& host, FrameContext& frame) override;

    protected:
        // The render and simulation policy applied to a scene the moment an async load completes
        // (Game.loadSceneAsync). The base starts it and enables simulation (the generic half). The
        // player overrides it to seed a default camera first (EnsureCamera) so a script-loaded
        // level renders. ApplicationRun::PumpScriptLoads does SetScene (current-scene bookkeeping)
        // before this.
        virtual void ApplyLoadedSceneActivation(foundation::scene::Scene* scene);

    private:
        // Install the Game.* level-load facade on one instance's run host: the six binding
        // pointers forward to gi's ticket registry, and gi's activation policy is wired to this
        // app's ApplyLoadedSceneActivation. Called per instance right after ConfigureRunHost,
        // capturing the specific instance (the orchestrator script has no scene to route by). The
        // host is threaded in so run.requestExit routes to it (standalone stops the loop; the
        // editor stops the Game tab's session). Borrowed pointer: the host outlives the binding.
        void InstallRunLoadFacade(ApplicationRun& gi, IApplicationHost& host);

        // The standard factory set, the composition's, created with this host's services and
        // registered into whichever manager the app uses (preset at OnStartup or late-attached by
        // the editor's project manager).
        void RegisterStandardFactories(foundation::resource::ResourceManager& resources,
                                       IApplicationHost& host);
        // What this host offers a factory beyond an allocator: the graphics device, the shader
        // system, the scene composer.
        void AddFactoryServices(foundation::resource::ResourceServiceTable& services, IApplicationHost& host);


        // Every scene manager of the composition, plugins' included, for a factory that reads scene
        // data it does not own: the prefab factory turns a text prefab into the binary wire with
        // it. The factories borrow it, so it is declared BEFORE them and goes after them.
        foundation::scene::SceneComposer m_sceneComposer{[](foundation::scene::Scene& scene) { engine::AddAllSceneManagers(scene); }};
        // The standard factory set, composed from the engine composition's resource modules:
        // every domain the runtime links brings its factories, and the set owns them. Device- and
        // shader-gated factories are created when the host offers the service (the runtime's
        // graphics device, the render subsystem's shader system).
        foundation::resource::ResourceFactorySet m_factories;
        foundation::resource::ResourceManager* m_borrowedResources = nullptr;
        foundation::content::IContentDatabase* m_contentDatabase = nullptr;
        foundation::content::IContentDatabase* m_sceneDatabase = nullptr; // null: the content database
        foundation::content::LayeredContentDatabase* m_layeredContent = nullptr; // the content database, when it is a view
        core::UniquePtr<foundation::resource::ResourceManager> m_ownedResources;
        engine::input::InputSubsystem* m_input = nullptr;
        engine::gui::GuiSubsystem* m_gui = nullptr;
        // The resolution the game draws at, fitted into the window by m_renderFit; nought draws at
        // the window's size. With it, the pointer the game and its screen UI read is in render
        // pixels (m_fittedInput).
        core::u32 m_renderWidth = 0;
        core::u32 m_renderHeight = 0;
        core::FitMode m_renderFit = core::FitMode::Letterbox;
        core::UniquePtr<engine::input::FittedInputSource> m_fittedInput;
        core::ScreenOrientation m_orientation = core::ScreenOrientation::Any;
        // The window's safe area is less than the window (a phone's bars, its camera's cutout): the
        // game's frame is fitted into it, and the pointer through that fit.
        bool m_inset = false;
        // The window's units are not its pixels (a scaled display): the pointer, which arrives in
        // units, goes through the fit, which scales it to pixels.
        bool m_scaledPointer = false;
        // The fitted input while a render resolution or an orientation may move the game's frame
        // off the window's; the shell's devices directly otherwise.
        void UpdateFittedInput();
        // The source an application run reads: the fitted one with a render resolution, else the shell's.
        [[nodiscard]] foundation::input::IInputSourceProvider* GameInputSource() noexcept;
        core::String m_dataRootOverride; // preset (SetDataRoot); empty = discover
        core::String m_dataRoot;         // resolved in Configure
        core::UniquePtr<foundation::vfs::IFileSystem> m_dataFileSystem; // the data mount (owned)
        foundation::vfs::LayeredFileSystem* m_dataLayers = nullptr;    // the data mount every reader is given: owned through m_dataFileSystem, or the host's
        core::Array<core::String> m_projectDataLayers;                  // the project packages' layers, off with the plugin host
        // What CreatePluginHost hands the process's plugin host, which goes before them.
        foundation::runtime::ClientServices m_clientServices;
        core::UniquePtr<engine::EnginePluginServices> m_enginePluginServices;
        core::UniquePtr<foundation::runtime::PluginHost> m_plugins;
        engine::animation::AnimationSubsystem* m_animation = nullptr; // none without graphics
        foundation::resource::ApplicationResources m_resourcesService; // offered to the subsystems
        engine::render::RenderSubsystem* m_render = nullptr; // for the `scene.debugDraw` service

        net::NetworkStartup m_netStartup; // preset before Configure (default = single-player)
        engine::behavior::BehaviorSubsystem* m_scripts = nullptr;
        // The app host, captured in Configure (stable for the app's lifetime). Used to route
        // run.requestExit through an ApplicationRun's load facade when an extra instance is created
        // outside a host-bearing call (CreateInstance). Borrowed: the host outlives the app.
        IApplicationHost* m_host = nullptr;
        // Every running game: the primary (a stable member) and any extras (stable UniquePtr
        // addresses, required because the SceneSubsystem borrows each SceneManager's pointer).
        // Every run's networking, scenes and scripts stopped and gone (leaving play).
        void TearDownRuns();
        template <typename Fn>
        void ForEachRun(Fn&& fn)
        {
            fn(m_primaryRun);
            for (core::UniquePtr<ApplicationRun>& gi : m_extraRuns)
            {
                fn(*gi);
            }
        }

        // The client-side prefab net-spawn resolver injected onto every ApplicationRun's
        // NetworkController: it turns a replicated prefab id into a live prefab from the content DB
        // (replication then applies the transform and fields on top). The server assigns ids; game
        // rules set relevancy. The controller applies it to each endpoint, so reconnecting keeps
        // it; the app hands it over once at wiring, since it needs the content DB.
        [[nodiscard]] net::StateReplication::SpawnHandler MakeSpawnResolver();
        /// The resolver's body: the one runtime spawn recipe (PrefabSpawnSystem::SpawnInto) with
        /// the app's manager supplied; a script's scene.spawn runs the same one through the scene's
        /// own system. A prefab not loaded yet is loaded at once, so the entity exists in the frame
        /// the message arrives. Invalid (never a partial spawn) when there is no manager, or the
        /// prefab does not load.
    public:
        [[nodiscard]] static foundation::scene::EntityHandle
        ResolveNetworkPrefab(foundation::resource::ResourceManager* resources, foundation::scene::Scene& scene,
                             const core::Guid& prefabId);

    private:

        // Enter the preset startup role on the primary instance (None = single-player, no-op). The
        // reliable-config tuning uses the endpoint defaults here; the preset path is the CLI or
        // dedicated launch (scripts go online via the Net facade instead).
        void ApplyNetworkStartup(ApplicationRun& instance);

        /// Re-points every live scene's spawn system at the resource manager its prefabs load
        /// through: the manager's creation or attachment can land after scenes exist, and one left
        /// pointing at a closed project's manager would spawn from freed memory.
        void PointSpawnersAtScenes();

        foundation::rhi::ScreenshotCapture m_screenshot;
        foundation::rhi::ScreenshotOptions m_screenshotOptions;
        core::u64 m_renderedFrames = 0; // frames FinishFrame saw (the --screenshot-frame count)
        core::u32 m_screenshotsTaken = 0; // of the --screenshot run (--screenshot-count frames, then done)
        bool m_screenshotExitPending = false;
        bool m_profilerArmedByKey = false; // the P key armed the profiler (for the rest of the run)
        bool m_profilerOverlayAtStart = false; // --profile-overlay: the overlay shown from the start
        core::UniquePtr<ProfilerOverlayHost> m_profilerOverlay; // made on first show (F3, --profile-overlay)
        core::f32 m_exitAfterSeconds = 0.0f;
        core::f32 m_runSeconds = 0.0f;

        // --measure: the frames it averages, the profiler frames read so far, and the sums by name.
        void MeasureStep(IApplicationHost& host);
        void ReportMeasurement(const foundation::profiler::Profiler& profiler);
        static constexpr core::u64 kMeasureWarmupFrames = 120;
        static constexpr core::u64 kMeasureGpuLagFrames = 4; // a frame's GPU passes arrive a few frames late
        core::u64 m_measureFrames = 0;
        bool m_meshScenesAtStart = true; // --mesh-scene / --no-mesh-scene: RenderSubsystem::SetMeshScenes
        core::String m_measureOut;
        core::String m_measureLabel;
        core::u64 m_measureUpdates = 0;
        core::u64 m_measureFirst = 0; // the first profiler frame measured
        core::u64 m_measured = 0;
        core::f64 m_measureFrameMs = 0.0;
        core::f64 m_measureGpuFrameMs = 0.0;
        core::u64 m_measureGpuFrames = 0;
        core::HashMap<core::u32, core::f64> m_measureCpuMs;
        core::HashMap<core::u32, core::f64> m_measureGpuMs;
        // What the GPU counted per pass (where the device counts pipeline statistics), summed.
        struct MeasuredPassCounts
        {
            core::f64 primitives = 0.0;
            core::f64 vertices = 0.0;
            core::f64 fragments = 0.0;
            core::u64 frames = 0;
        };
        core::HashMap<core::u32, MeasuredPassCounts> m_measurePassCounts;
        core::HashMap<core::u32, core::f64> m_measureCounters; // the profiler's counters, summed

        engine::scene::SceneSubsystem* m_scenes = nullptr;
        // The live runs (every ApplicationRun), handed to the subsystem manager for every subsystem.
        // Made in Configure; declared before the instances so it outlives them and hears each one
        // go.
        core::UniquePtr<foundation::run::RunRegistry> m_runs;
        core::u32 m_runsMade = 1; // names the extra instances' runs ("Game 2", ...)
        ApplicationRun m_primaryRun; // the primary running game (app-level ops target this one)
        core::Array<core::UniquePtr<ApplicationRun>>
            m_extraRuns; // multi-instance play in editor / headless server
    };
}
