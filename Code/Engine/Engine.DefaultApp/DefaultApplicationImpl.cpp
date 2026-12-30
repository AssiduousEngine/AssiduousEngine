// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Runtime - engine.defaultapp implementation unit.
//
// Out-of-line definitions for DefaultApplication's member functions. The class declaration and
// trivial inline accessors stay in DefaultApplication.cppm.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Profiler/Profiler.h" // BUILD_PROFILING (0 in Shipping)

module engine.defaultapp;

import foundation.core;
import foundation.rhi;
import foundation.shaders.system;      // ShaderSystem: the service the shader factory asks for
import engine.project;                 // kEngineVersionString (what plugins are checked against)
import foundation.runtime;              // PluginHost (the process's plugins, CreatePluginHost)
import foundation.runtime.client;       // IApplication, IApplicationHost, ClientServices
import engine.run; // ApplicationRun: this app's running game (scene and script bracket)
import foundation.shell;                // IShell, IKeyboard, KeyCode (the profile-dump hotkey)
import foundation.graphics;             // GraphicsDevice, FrameContext
import foundation.vfs;                  // ResolveDataRoot and NativeFileSystem (the data mount)
import foundation.scene;                // Scene
import engine.scene;      // SceneSubsystem (the standard scene driver)
import engine.composition; // FullSceneComposition (the one source of scene assembly)
import engine.render;     // RenderSubsystem (the standard renderer)
import engine.animation; // AnimationSubsystem (drives skeletal animation from the scene)
import foundation.input;               // the action model/runtime
import engine.input;     // InputSubsystem and the Input facade
import foundation.script;              // IScriptManager/Context (the game script)
import engine.behavior;    // BehaviorSubsystem (behaviors and the run's shared context)
import foundation.resource;            // ResourceManager (owned or borrowed: see the infrastructure preset)
import foundation.content;             // IContentDatabase (preset by the entry point)
import foundation.scene.resource;      // SceneDocument (product-type registration)
import foundation.image;               // Image (the screenshot the capture hands back)
import engine.gui;
import foundation.net;                 // UdpSocket / DatagramEndpoint (the transport)
import foundation.net.replication;     // NetworkId / StateReplication (the spawn handler)
import foundation.net.manager;   // NetworkManager, NetworkStartup/StartNetworking and the Net facade
import foundation.run;           // RunRegistry: the live runs, for every subsystem
import engine.net; // NetworkSubsystem (injects the NetworkComponentManager into scenes)
import foundation.profiler;      // the CPU scope profiler (P-key dump)
import foundation.profiler.capture; // F9's capture

namespace rhi = foundation::rhi;
namespace core = foundation::core;
namespace net = foundation::net;
using namespace foundation::runtime; // foundation runtime: IApplication/IApplicationHost/Subsystem/Context
using namespace foundation::shell;
using namespace foundation::graphics;
namespace scene = foundation::scene;

namespace engine::runtime
{
    void DefaultApplication::OnUpdate(IApplicationHost& host, core::f32 deltaTime)
    {
        if (m_measureFrames > 0)
        {
            MeasureStep(host);
        }
        // A back button nothing in the game handled (no GUI used it, no action binds it) is the
        // platform's: a phone puts the app in the background.
        if (m_gui != nullptr && m_gui->BackUnhandled())
        {
            if (foundation::shell::IShell* shell = host.Shell())
            {
                shell->PassBackToPlatform();
            }
        }
        // A screenshot recorded last frame: the GPU has run that frame by now for any slot the
        // host reuses, but not necessarily this one. A screenshot is a one-off, so wait for
        // everything, then map, write, and honour --screenshot-exit.
        if (m_screenshot.Recorded())
        {
            if (auto* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr)
            {
                gfx->Raw()->WaitIdle();
                foundation::image::Image written;
                (void)m_screenshot.Complete(*gfx->Raw(), host.Subsystems().Allocator(), written);
            }
            if (m_screenshotExitPending)
            {
                host.RequestExit(0);
            }
        }
        m_runSeconds += deltaTime;
        if (m_render != nullptr)
        {
            m_render->SetTime(m_runSeconds); // the wind sway clock
        }
        if (m_exitAfterSeconds > 0.0f && m_runSeconds >= m_exitAfterSeconds)
        {
            host.RequestExit(0);
        }
        // Finalize any async resource loads first, so this frame's spawns and ticks see ready
        // resources. Pump only the manager this app owns: when this DefaultApplication is embedded
        // in the editor it borrows the editor's manager (m_ownedResources stays null), and the
        // editor pumps that manager itself, so pumping it here too would double-pump.
        if (m_ownedResources)
        {
            m_ownedResources->Pump();
            // Once a frame, as the editor does for its own: products a reload replaced, and those
            // nothing has held for a while, go.
            m_ownedResources->CollectGarbage();
        }

        // Tick every instance (the primary and any extras: multi-instance play in editor, a headless
        // server). Their input was evaluated as the frame began (the input subsystem drives every
        // run's), so the game script sees this frame's keys; then the run host clock, then the tick.
        const core::f32 contextScale = host.Subsystems().TimeScale();
        ForEachRun(
            [&](ApplicationRun& gi)
            {
                gi.PumpScriptLoads(); // activate any script-initiated load that finished (after Pump)
                gi.RunHost().Advance(deltaTime); // its scripts' clock
                gi.TickRunBehavior(deltaTime, contextScale);
                gi.DrainRunEvents(); // deliver this frame's run-bus events (after the game script ticked)
            });
        IShell* plat = host.Shell();
        IInputManager* input = (plat != nullptr) ? plat->Input() : nullptr;
        IKeyboard* kb = (input != nullptr) ? input->Keyboard() : nullptr;
        if (kb != nullptr && kb->IsKeyPressed(KeyCode::F11))
        {
            // F11: a timestamped PNG in the working directory.
            core::String path;
            core::AppendFormat(path, u8"screenshot_{}.png", core::Clock::Now().Ticks());
            CaptureScreenshot(path.AsView());
        }
        if (kb != nullptr && kb->IsKeyPressed(KeyCode::F9))
        {
            // F9: a capture of the next five seconds, to <user-data>/profiles (a .aeprofile for the
            // editor's profiler panel, a .json beside it for Perfetto).
            core::String folder = core::GetUserDataDirectory();
            folder.Append(u8"/profiles");
            if (foundation::profiler::CaptureRecorder::Get().Start(foundation::profiler::Profiler::Get(), 5.0,
                                                                   folder.AsView()))
            {
                LOG_INFO(u8"Profiler", u8"capturing five seconds to {}", folder);
            }
        }
        if (kb != nullptr && kb->IsKeyPressed(KeyCode::F3) && m_gui != nullptr)
        {
            ProfilerOverlay().Toggle(*m_gui); // F3: the profiler overlay on and off
        }
        if (m_profilerOverlay.Get() != nullptr)
        {
            m_profilerOverlay->Refresh(); // the frames that ended since, before the GUI draws
        }
        if (kb == nullptr || !kb->IsKeyPressed(KeyCode::P))
        {
            return;
        }

        // The profiler records only while something watches it: the first press arms it for the
        // rest of the run, and each press prints the newest frame.
        foundation::profiler::Profiler& profiler = foundation::profiler::Profiler::Get();
        if (!m_profilerArmedByKey)
        {
            profiler.Arm();
            m_profilerArmedByKey = true;
            core::ConsoleWrite(core::StringView(u8"Profiler armed; press P again for a frame.\n"));
            return;
        }
        // The newest frame, its GPU passes included once they have arrived (a frame or two late).
        core::ConsoleWrite(profiler.BuildReport().AsView());
    }

    void DefaultApplication::TickRunBehavior(IApplicationHost& host, core::f32 deltaTime)
    {
        m_primaryRun.TickRunBehavior(deltaTime, host.Subsystems().TimeScale());
    }

    void DefaultApplication::Configure(IApplicationHost& host)
    {
        m_host = &host; // stable for the app's lifetime; extra instances route run.requestExit through it
        // The runs: the primary instance first, extra ones as CreateInstance makes them; every
        // subsystem finds them through the subsystem manager.
        m_runs = core::MakeUnique<foundation::run::RunRegistry>(host.Subsystems().Allocator(), host.Subsystems().Allocator());
        m_runs->Add(m_primaryRun);
        host.Subsystems().SetRunManager(m_runs.Get());
        // The current resource manager, for subsystems that read the project's content themselves
        // (the audio plugin's bus layout): a getter, as the manager changes with the project.
        DefaultApplication* app = this;
        m_resourcesService.current = [app]() { return app->Resources(); };
        host.Subsystems().RegisterService(m_resourcesService);

        // The data root, resolved once: the explicit override (validated) or the discovery walk.
        // Every consumer below reads through the mount, and none knows the location. If it is
        // missing, the run ends with an error naming what was searched; the mount still points at
        // the place a dist would need (Data/ beside the executable), so every miss on the way out
        // is explicit.
        if (m_dataLayers != nullptr)
        {
            LOG_INFO(u8"App", u8"data root: the layered mount the host gave");
        }
        else
        {
            if (m_dataFileSystem)
            {
                LOG_INFO(u8"App", u8"data root: the mount the host gave");
            }
            else if (m_dataRoot = foundation::vfs::ResolveDataRoot(m_dataRootOverride.AsView()); m_dataRoot.IsEmpty())
            {
                LOG_ERROR(u8"App", u8"no data root - cannot start (expected Data/.dataroot beside the "
                                   u8"executable or up the tree, or --data-root <dir>)");
                host.RequestExit(1);
                m_dataFileSystem = core::MakeUnique<foundation::vfs::NativeFileSystem>(
                    host.Subsystems().Allocator(),
                    core::PathJoin(core::GetExecutableDirectory().AsView(), u8"Data").AsView(),
                    host.Subsystems().Allocator());
            }
            else
            {
                LOG_INFO(u8"App", u8"data root: {}", m_dataRoot);
                m_dataFileSystem = core::MakeUnique<foundation::vfs::NativeFileSystem>(
                    host.Subsystems().Allocator(), m_dataRoot.AsView(), host.Subsystems().Allocator());
            }
            // Plugin packages lay their Data/ over the root: in a source checkout each linked
            // plugin's package, as the build listed it beside the binary.
            core::IAllocator& allocator = host.Subsystems().Allocator();
            core::UniquePtr<foundation::vfs::LayeredFileSystem> layered = core::MakeUnique<foundation::vfs::LayeredFileSystem>(
                allocator, core::Move(m_dataFileSystem), u8"the data root", allocator);
            LayOwnPluginData(*layered, m_dataRoot.AsView());
            m_dataLayers = layered.Get();
            m_dataFileSystem = core::Move(layered);
        }
        m_scenes = host.Subsystems().AddSubsystem<engine::scene::SceneSubsystem>();
        // The scene-assembly blueprint: every registered manager's CreateScene assembles from the
        // full composition.
        m_scenes->SetComposition(engine::FullSceneComposition());
        // The run's scene group lives on the ApplicationRun: register it so it ticks on the Context
        // lane. Extra instances are registered the same way in CreateInstance.
        m_scenes->RegisterManager(&m_primaryRun.Scenes());
        // A script's scene.spawn reaches content through the scene's spawn system, which only the
        // app can point at the database and the manager, at every scene's SystemsReady.
        m_scenes->RegisterObserver(this, foundation::scene::SceneLifecycleStage::SystemsReady);
        if (GraphicsDevice* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr)
        {
            m_render = host.Subsystems().AddSubsystem<engine::render::RenderSubsystem>(
                host.Subsystems().Allocator(), *gfx->Raw(), gfx->FramesInFlight(), *m_dataLayers);
            // Camera views draw plain meshes from retained mesh scenes (unless --no-mesh-scene), which see a
            // reload through whichever resource manager the app has at the time.
            m_render->SetMeshSceneResources(core::Function<const foundation::resource::ResourceManager*()>{
                [this]() -> const foundation::resource::ResourceManager* { return Resources(); }});
            m_render->SetMeshScenes(m_meshScenesAtStart);
            // Drives skeletal animation from the scene tick (injects the animation managers,
            // ticks players, feeds bone matrices to mesh components). Needs the render managers.
            m_animation = host.Subsystems().AddSubsystem<engine::animation::AnimationSubsystem>();
        }
        // Networking scene integration: injects the NetworkComponentManager into every scene so
        // authored NetworkComponents work (the per-instance endpoint replicates over it). The
        // subsystem also owns the per-frame transport pump over the runs' endpoints (it finds the
        // runs on the subsystem manager).
        (void)host.Subsystems().AddSubsystem<engine::net::NetworkSubsystem>();
        m_input = host.Subsystems().AddSubsystem<engine::input::InputSubsystem>(
            host.Shell() != nullptr ? host.Shell()->Input() : nullptr);
        // The primary instance's per-instance input reads the shell devices by default (the player
        // path); the editor Game tab overrides this to its gated viewport source per tab.
        m_primaryRun.SetInputSource(&m_input->ShellSource());
        // Every run's action runtime reaches the GUI's consumption and touch guide through the runs.
        // The engine's GUI: every game has it (its screen tier, its components, `gui` in its scripts).
        m_gui = host.Subsystems().AddSubsystem<engine::gui::GuiSubsystem>(host.Subsystems().Allocator(), *m_dataLayers);
        // Its prompts name the game's bindings: the primary instance's runtime, which the game runs on.
        m_gui->SetPromptRuntime(&m_primaryRun.InputRuntime());

        // Entity behaviors. Facade and backend registration is batteries-included here
        // (idempotent; entry points may register more). The subsystem creates the run context
        // lazily and shares it with the game script: one gameplay context per run.
        m_scripts = host.Subsystems().AddSubsystem<engine::behavior::BehaviorSubsystem>();
        // The instance owns its run host; wire it with the app's facades, Scene.spawn and
        // entity.send routing so its context has them when the game script starts. (The
        // subsystem's own default host, for editor scenes, is wired in its OnReady.)
        m_scripts->ConfigureRunHost(m_primaryRun.RunHost());
        InstallRunLoadFacade(m_primaryRun, host); // run.* level-load facade for the primary instance
        // The complete facade surface via the composition root, never a hand-picked subset. A
        // hand-kept list here drifts, and a missing facade shows only in an exported player, whose
        // game scripts then compile against a prelude without it. The root keeps every host
        // (editor, cook, MCP, exported player) on the same registered surface and under the same
        // kSubsystemFacadeNameCount tripwire.
        engine::RegisterAllScriptFacades();
        // The script languages are plugins (angelscript, luau, csharp): each registers its backend
        // as the project's plugins load. A run resolves by the game script's language, with one
        // gameplay context per run.
        // Networking: the Net facade type is registered by the surface root above. Each
        // ApplicationRun owns its own endpoint and goes online at runtime via the facade
        // (Net.startServer/connect from the game's menu); there is no app-owned socket. The primary
        // instance carries the online hook (the prefab net-spawn resolver) and the optional startup
        // preset below; extras get the hook in CreateInstance. ApplicationRun installs the
        // per-instance net binding itself.
        m_primaryRun.Network().SetSpawnResolverFactory([this] { return MakeSpawnResolver(); });
        ApplyNetworkStartup(
            m_primaryRun); // enter a preset server/client role at startup (None = offline)

        DefaultApplication* self = this;

        // The subsystems offer their own script services (Input, Audio, Render, GUI) to every
        // context through the subsystem manager; nothing here lists them.

        // Resource swaps (SceneRender.setMesh, ...): give the run a getter for the app's resource
        // manager (created later, in OnStartup), so a behavior can bind a resource id onto a
        // component's Ref. Borrowed: the app owns it.
        m_scripts->SetResourceManager(core::Function<foundation::resource::ResourceManager*()>{
            [self]() -> foundation::resource::ResourceManager* { return self->Resources(); }});

    }

    bool LayPluginData(foundation::vfs::LayeredFileSystem& data, core::StringView id, core::StringView folder)
    {
        if (!core::DirectoryExists(folder) || data.HasLayer(id))
            return true;
        core::IAllocator& allocator = data.Allocator();
        core::String refusal;
        if (!data.AddLayer(id, core::MakeUnique<foundation::vfs::NativeFileSystem>(allocator, folder, allocator), &refusal).IsOk())
        {
            LOG_ERROR(u8"App", u8"plugin '{}': its data files are not laid over the data root: {}", id, refusal);
            return false;
        }
        LOG_INFO(u8"App", u8"plugin '{}': data files laid over the data root from {}", id, folder);
        return true;
    }

    void LayOwnPluginData(foundation::vfs::LayeredFileSystem& data, core::StringView dataRoot)
    {
        for (const foundation::runtime::PluginDataFolder& plugin : foundation::runtime::FindOwnPluginDataFolders(dataRoot))
            (void)LayPluginData(data, plugin.id.AsView(), plugin.folder.AsView());
    }

    void DefaultApplication::LayProjectPluginData(core::StringView projectDir, core::Span<const foundation::runtime::EnabledPlugin> enabled)
    {
        if (!m_plugins || m_dataLayers == nullptr || projectDir.IsEmpty())
            return; // a dist player runs no project folder: its packages' data is staged with it
        for (const foundation::runtime::EnabledPlugin& entry : enabled)
        {
            if (entry.path.IsEmpty() || !m_plugins->IsLoaded(entry.id.AsView()) || m_dataLayers->HasLayer(entry.id.AsView()))
                continue;
            const core::String folder = core::PathJoin(core::PathJoin(projectDir, entry.path.AsView()).AsView(), u8"Data");
            if (LayPluginData(*m_dataLayers, entry.id.AsView(), folder.AsView()) && m_dataLayers->HasLayer(entry.id.AsView()))
                m_projectDataLayers.PushBack(core::String(entry.id.AsView()));
        }
    }

    engine::behavior::BehaviorSubsystem* DefaultApplication::Scripts() const noexcept
    {
        return m_scripts;
    }

    foundation::scene::SceneManager& DefaultApplication::PrimaryScenes() noexcept
    {
        return m_primaryRun.Scenes();
    }

    foundation::input::IInputSourceProvider* DefaultApplication::GameInputSource() noexcept
    {
        if (m_input == nullptr)
        {
            return nullptr;
        }
        return m_fittedInput ? static_cast<foundation::input::IInputSourceProvider*>(m_fittedInput.Get())
                             : &m_input->ShellSource();
    }

    void DefaultApplication::SetRenderResolution(core::u32 width, core::u32 height, core::FitMode fit)
    {
        const bool fixedSize = width > 0 && height > 0;
        m_renderWidth = fixedSize ? width : 0;
        m_renderHeight = fixedSize ? height : 0;
        m_renderFit = fit;
        if (m_gui != nullptr)
        {
            m_gui->SetScreenResolution(m_renderWidth, m_renderHeight, fit); // the GUI's screen tier too
        }
        UpdateFittedInput();
    }

    void DefaultApplication::SetOrientation(core::ScreenOrientation orientation)
    {
        m_orientation = orientation;
        if (m_gui != nullptr)
        {
            m_gui->SetScreenOrientation(orientation);
        }
        UpdateFittedInput();
    }

    void DefaultApplication::UpdateFittedInput()
    {
        if (m_input == nullptr)
        {
            return;
        }
        if (HasRenderResolution() || m_orientation != core::ScreenOrientation::Any || m_inset || m_scaledPointer)
        {
            if (!m_fittedInput)
            {
                m_fittedInput = core::MakeUnique<engine::input::FittedInputSource>(core::DefaultAllocator(),
                                                                                    m_input->ShellSource());
            }
            // A placeholder until the first frame fits it to the window (RenderFrame).
            m_fittedInput->fit = core::ContentFit{core::Rectangle{0.0f, 0.0f, 1.0f, 1.0f},
                                                  core::Float2{static_cast<core::f32>(m_renderWidth),
                                                               static_cast<core::f32>(m_renderHeight)},
                                                  m_renderFit};
            m_input->SetSourceProvider(m_fittedInput.Get());
        }
        else if (m_fittedInput)
        {
            m_input->ClearSourceProviderIf(m_fittedInput.Get());
            ForEachRun([this](ApplicationRun& instance) { instance.SetInputSource(&m_input->ShellSource()); });
            m_fittedInput.Reset();
            return;
        }
        ForEachRun([this](ApplicationRun& instance) { instance.SetInputSource(GameInputSource()); });
    }

    ApplicationRun* DefaultApplication::CreateRun(bool headless)
    {
        if (m_scenes == nullptr || m_scripts == nullptr || m_host == nullptr)
        {
            return nullptr;
        }
        core::UniquePtr<ApplicationRun> owned =
            core::MakeUnique<ApplicationRun>(core::DefaultAllocator());
        ApplicationRun* gi = owned.Get();
        gi->SetName(core::Format(u8"Game {}", ++m_runsMade).AsView());
        if (m_runs)
        {
            m_runs->Add(*gi); // it leaves the registry as it is destroyed (ReleaseInstance)
        }
        gi->SetHeadless(headless);
        m_scenes->RegisterManager(&gi->Scenes());
        m_scripts->ConfigureRunHost(gi->RunHost());
        InstallRunLoadFacade(*gi, *m_host); // run.* level-load facade for this extra instance
        gi->Network().SetSpawnResolverFactory( // its endpoints, wired like the primary
            [this] { return MakeSpawnResolver(); });
        if (m_input != nullptr)
        {
            gi->SetInputSource(GameInputSource());
        } // editor tabs override to their viewport
        m_extraRuns.PushBack(Move(owned));
        return gi;
    }

    void DefaultApplication::ReleaseRun(ApplicationRun* instance)
    {
        if (instance == nullptr || instance == &m_primaryRun)
        {
            return;
        }
        for (core::usize i = 0; i < m_extraRuns.Size(); ++i)
        {
            if (m_extraRuns[i].Get() != instance)
            {
                continue;
            }
            if (m_scenes != nullptr)
            {
                m_scenes->UnregisterManager(&instance->Scenes());
            }
            instance->Scenes().Clear(); // destroy any remaining scenes (aware subsystems notified)
            instance->RunHost().Scripts().Teardown();
            m_extraRuns.RemoveAt(i); // frees the ApplicationRun: its run's end reaches every subsystem
            return;
        }
    }

    void DefaultApplication::ApplyLoadedSceneActivation(foundation::scene::Scene* scene)
    {
        if (scene == nullptr)
        {
            return;
        }
        scene->Start();
        scene->SetSimulationEnabled(true);
    }

    void DefaultApplication::InstallRunLoadFacade(ApplicationRun& gi, IApplicationHost& host)
    {
        DefaultApplication* self = this;
        ApplicationRun* instance = &gi;

        // The render and simulation policy PumpScriptLoads runs when a tracked load finishes
        // (SetScene is already done by then). Virtual, so the player seeds a camera; the base
        // starts the scene and enables simulation.
        gi.SetSceneActivationPolicy(core::Function<void(foundation::scene::Scene*)>{
            [self](foundation::scene::Scene* scene) { self->ApplyLoadedSceneActivation(scene); }});

        // run.loadSceneAsync(id): resolve the scene instance in the database scenes load from, kick
        // an async load into this instance, and register it under a ticket. 0 means it could not
        // start (bad id, no DB). The prefabs it places come from the app's resources, as a spawn's
        // do, so a level and a spawn of one prefab agree.
        gi.Binding().loadSceneAsync =
            core::Function<core::i32(const core::Guid&)>{[self, instance](const core::Guid& sceneId) -> core::i32
            {
                if (self->SceneDatabase() == nullptr || self->Resources() == nullptr)
                {
                    return 0;
                }
                foundation::content::Instance* sceneInst = self->SceneDatabase()->GetInstance(sceneId);
                if (sceneInst == nullptr)
                {
                    return 0;
                }
                engine::runtime::SceneLoadHandle handle = instance->LoadSceneAsync(*sceneInst, *self->Resources());
                return instance->TrackScriptLoad(core::Move(handle));
            }};

        gi.Binding().loadProgress = core::Function<core::f64(core::i32)>{
            [instance](core::i32 ticket) -> core::f64
            { return static_cast<core::f64>(instance->ScriptLoadProgress(ticket)); }};
        gi.Binding().loadComplete = core::Function<bool(core::i32)>{
            [instance](core::i32 ticket) -> bool { return instance->ScriptLoadComplete(ticket); }};
        gi.Binding().loadFailed = core::Function<bool(core::i32)>{
            [instance](core::i32 ticket) -> bool { return instance->ScriptLoadFailed(ticket); }};

        // run.loadScene(id): synchronous convenience for tiny scenes. Loads before the call
        // returns; PumpScriptLoads makes it the level (current, the activation policy, the old one
        // destroyed) at the next frame's top, where no script runs. false on a resolve or load
        // failure.
        gi.Binding().loadScene =
            core::Function<bool(const core::Guid&)>{[self, instance](const core::Guid& sceneId) -> bool
            {
                if (self->SceneDatabase() == nullptr || self->Resources() == nullptr)
                {
                    return false;
                }
                foundation::content::Instance* sceneInst = self->SceneDatabase()->GetInstance(sceneId);
                if (sceneInst == nullptr)
                {
                    return false;
                }
                return instance->LoadSceneForScript(*sceneInst, *self->Resources());
            }};

        gi.Binding().sceneReady =
            core::Function<bool()>{[instance]() -> bool { return instance->SceneReady(); }};
        gi.Binding().currentScene = core::Function<scene::Scene*()>{
            [instance]() -> scene::Scene* { return instance->GetScene(); }};

        // run.requestExit(code): end the run through the app host. Standalone (ApplicationHost)
        // stops the loop; the editor's EmbeddedApplicationHost routes to the exit handler the editor
        // set, which stops the Game tab's play session. The host outlives the binding (app or
        // session lifetime), so a borrowed pointer is safe.
        gi.Binding().requestExit = core::Function<void(core::i32)>{
            [hostPtr = &host](core::i32 code) { hostPtr->RequestExit(code); }};

        // run.setTimeScale(scale): scale the run's gameplay time by setting the instance's scene
        // group time scale (SceneManager). 0 pauses the scene (behaviors and physics freeze); the
        // Game script tier keeps ticking so it can resume. Scoped to the run's scenes; the context
        // and editor are unaffected. Clamped to >= 0 (SceneManager also clamps).
        gi.Binding().setTimeScale = core::Function<void(core::f32)>{
            [instance](core::f32 scale) { instance->Scenes().SetTimeScale(scale < 0.0f ? 0.0f : scale); }};
        gi.Binding().timeScale =
            core::Function<core::f32()>{[instance]() -> core::f32 { return instance->Scenes().TimeScale(); }};

        // run.setProfilerOverlay / run.profilerAvailable: this app's overlay, the one F3 toggles. In
        // Shipping the host shows nothing and the profiler is unavailable; the call stays valid.
        gi.Binding().setProfilerOverlay = core::Function<void(bool)>{[this](bool shown)
        {
            if (m_gui == nullptr)
            {
                return;
            }
            if (shown)
            {
                ProfilerOverlay().Show(*m_gui);
            }
            else if (m_profilerOverlay.Get() != nullptr)
            {
                m_profilerOverlay->Hide();
            }
        }};
        gi.Binding().profilerAvailable =
            core::Function<bool()>{[this]() -> bool { return BUILD_PROFILING != 0 && m_gui != nullptr; }};
    }

    void
    DefaultApplication::SetResourceManager(foundation::resource::ResourceManager* borrowed) noexcept
    {
        m_borrowedResources = borrowed;
        if (m_gui != nullptr)
        {
            m_gui->SetResourceManager(Resources()); // the GUI's documents, sheets and images by guid
        }
    }

    void
    DefaultApplication::SetContentDatabase(foundation::content::IContentDatabase* database) noexcept
    {
        m_contentDatabase = database;
        m_layeredContent = nullptr;
    }

    void DefaultApplication::SetContentDatabase(foundation::content::LayeredContentDatabase& view) noexcept
    {
        SetContentDatabase(static_cast<foundation::content::IContentDatabase*>(&view));
        m_layeredContent = &view;
    }

    void
    DefaultApplication::SetSceneDatabase(foundation::content::IContentDatabase* database) noexcept
    {
        m_sceneDatabase = database;
    }

    foundation::content::IContentDatabase* DefaultApplication::SceneDatabase() const noexcept
    {
        return m_sceneDatabase != nullptr ? m_sceneDatabase : m_contentDatabase;
    }

    // Every composed scene's spawn system loads its prefabs through the app's resources.
    void DefaultApplication::OnSystemsReady(foundation::scene::Scene& scene)
    {
        if (auto* spawner = scene.GetSystem<foundation::scene::PrefabSpawnSystem>())
        {
            spawner->SetSource(Resources());
        }
    }

    void DefaultApplication::PointSpawnersAtScenes()
    {
        ForEachRun([this](ApplicationRun& gi)
                        { gi.Scenes().ForEachScene([this](foundation::scene::Scene& scene) { OnSystemsReady(scene); }); });
    }

    foundation::resource::ResourceManager* DefaultApplication::Resources() const noexcept
    {
        return m_borrowedResources != nullptr ? m_borrowedResources : m_ownedResources.Get();
    }

    void DefaultApplication::OnStartup(IApplicationHost& host)
    {
        // Product and runtime types: factories construct cooked products by type name, every
        // domain's, from the composition (the scene and prefab documents included).
        engine::RegisterAllResourceTypes();
        if (GraphicsDevice* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr && m_gui != nullptr)
        {
            m_gui->EnsureRenderReady(*gfx->Raw(), static_cast<core::i32>(gfx->FramesInFlight()));
        }

        if (m_borrowedResources == nullptr && m_contentDatabase != nullptr)
        {
            // The host's task pool, so factories that support async loading decode off the main
            // thread without holding the frame's workers.
            m_ownedResources = core::MakeUnique<foundation::resource::ResourceManager>(
                core::DefaultAllocator(), core::DefaultAllocator(), *m_contentDatabase, &host.Tasks());
            if (m_layeredContent != nullptr)
            {
                foundation::resource::ResourceManager* resources = m_ownedResources.Get();
                m_layeredContent->SetFallthrough([resources](core::StringView ns, core::StringView name)
                                                 { return resources->ReadsAuthoredRecord(ns, name); });
            }
        }
        foundation::resource::ResourceManager* resources = Resources();
        PointSpawnersAtScenes(); // the manager exists now; scenes composed earlier learn of it
        if (m_gui != nullptr && m_profilerOverlayAtStart)
        {
            ProfilerOverlay().Show(*m_gui);
        }
        if (m_gui != nullptr)
        {
            m_gui->SetResourceManager(resources); // the GUI's documents, sheets and images by guid
        }
        if (resources == nullptr)
        {
            return;
        } // headless/no-content apps (a project-manager editor attaches one later)
        RegisterStandardFactories(*resources, host);
    }

    void DefaultApplication::RegisterStandardFactories(foundation::resource::ResourceManager& resources,
                                                       IApplicationHost& host)
    {
        // What this host can offer a factory beyond an allocator: the graphics device (the
        // texture factory) and the render subsystem's shader system (the shader factory). A
        // headless host offers neither and the composition skips those two; a later attach with
        // a device fills them (the set creates nothing twice).
        foundation::resource::ResourceServiceTable services;
        AddFactoryServices(services, host);
        engine::FullComposition().CreateFactories(m_factories, host.Subsystems().Allocator(), services);
        m_factories.Register(resources);
    }

    void DefaultApplication::AddFactoryServices(foundation::resource::ResourceServiceTable& services,
                                                IApplicationHost& host)
    {
        if (GraphicsDevice* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr)
        {
            services.Add<rhi::Device>(gfx->Raw());
        }
        if (m_render != nullptr)
        {
            services.Add<foundation::shaders::ShaderSystem>(m_render->Shaders());
        }
        services.Add<foundation::scene::SceneComposer>(&m_sceneComposer); // a text prefab loads as binary
    }

    void DefaultApplication::OnDomainAdded(const engine::DomainModule& module)
    {
        // No manager yet: the domain is in the composition when one is attached, and its factories
        // come with the rest.
        foundation::resource::ResourceManager* resources = Resources();
        if (resources == nullptr || m_host == nullptr)
        {
            return;
        }
        foundation::resource::ResourceServiceTable services;
        AddFactoryServices(services, *m_host);
        m_factories.Create(module.resources, m_host->Subsystems().Allocator(), services);
        m_factories.Register(*resources); // the set's others are there already: AddFactory replaces by product
    }

    void DefaultApplication::OnDomainRemoved(const engine::DomainModule& module)
    {
        foundation::resource::ResourceManager* resources = Resources();
        for (const foundation::resource::ResourceModule* resourceModule : module.resources)
        {
            if (resources != nullptr)
            {
                for (const foundation::resource::ResourceFactoryDesc& desc : resourceModule->Factories())
                {
                    if (const core::TypeInfo* product = desc.product != nullptr ? desc.product() : nullptr)
                    {
                        resources->RemoveFactory(*product);
                    }
                }
            }
            m_factories.Remove(*resourceModule);
        }
    }

    void DefaultApplication::AttachResourceManager(foundation::resource::ResourceManager* borrowed,
                                                   IApplicationHost& host)
    {
        m_borrowedResources = borrowed;
        if (m_gui != nullptr)
        {
            m_gui->SetResourceManager(Resources());
        }
        if (borrowed != nullptr)
        {
            RegisterStandardFactories(*borrowed, host);
        }
        PointSpawnersAtScenes(); // a scene left pointing at a closed project's manager would spawn from freed memory
    }

    foundation::runtime::PluginHost* DefaultApplication::CreatePluginHost(foundation::runtime::HostRole role)
    {
        if (m_host == nullptr)
        {
            return nullptr; // not configured yet: there is no host or data mount to offer
        }
        DestroyPluginHost(); // one per process
        core::IAllocator& allocator = m_host->Subsystems().Allocator();
        core::UniquePtr<foundation::runtime::PluginHost> plugins = core::MakeUnique<foundation::runtime::PluginHost>(
            allocator, allocator, m_host->Subsystems(), role, engine::project::kEngineVersionString);
        m_clientServices.host = m_host;
        m_clientServices.data = m_dataLayers;
        if (!m_enginePluginServices)
        {
            m_enginePluginServices = core::MakeUnique<engine::EnginePluginServices>(allocator, allocator);
            m_enginePluginServices->SetObserver(this); // the plugins' factories follow their domains
        }
        (void)plugins->Provide(m_clientServices); // a new host has loaded nothing: both are accepted
        (void)m_enginePluginServices->Attach(*plugins);
        m_plugins = core::Move(plugins);
        return m_plugins.Get();
    }

    void DefaultApplication::DestroyPluginHost(bool closeLibraries)
    {
        if (m_plugins)
        {
            m_plugins->Unload(closeLibraries);
            m_plugins.Reset();
        }
        for (const core::String& id : m_projectDataLayers)
            if (m_dataLayers != nullptr)
                (void)m_dataLayers->RemoveLayer(id.AsView());
        m_projectDataLayers.Clear();
    }

    void DefaultApplication::TearDownRuns()
    {
        ForEachRun(
            [](ApplicationRun& gi)
            {
                gi.StopNetworking();
                gi.Scenes().Clear();
                gi.RunHost().Scripts().Teardown();
            });
    }

    void DefaultApplication::OnExit(IApplicationHost& host)
    {
        (void)host;
        // The player's host calls this before it shuts the subsystems down and OnShutdown after,
        // so the scenes go here, while physics, audio and the rest they live in still hear it.
        TearDownRuns();
    }

    void DefaultApplication::OnShutdown(IApplicationHost& host)
    {
        // The plugins first, before anything they added to goes: the reverse of their load, which
        // came between Configure and the start.
        DestroyPluginHost();
        // Nothing reaches the runs through the subsystem manager after this. The runs themselves go
        // with the app.
        host.Subsystems().UnregisterService<foundation::resource::ApplicationResources>();
        host.Subsystems().SetRunManager(nullptr);
        if (m_profilerOverlay.Get() != nullptr)
        {
            m_profilerOverlay->Hide();   // off the GUI's overlay layer while the GUI is alive
            m_profilerOverlay.Reset();   // and gone with it: its widgets hold that GUI's element
                                         // tables, and the host is a member of this app, so left
                                         // to the app's own destructor its nodes released tables
                                         // the GUI had already freed
        }
        m_scenes->UnregisterObserver(this); // the observer is this app; scenes may still compose below
        // The runs' scenes: gone already in the player (OnExit). The editor calls this before it
        // shuts its runtime's subsystems down and never calls OnExit, so for it they go here.
        TearDownRuns();
        if (auto* gfx = host.Graphics(); gfx != nullptr && gfx->Raw() != nullptr)
        {
            m_screenshot.Release(*gfx->Raw());
        }
        if (m_ownedResources && m_layeredContent != nullptr)
        {
            m_layeredContent->SetFallthrough({}); // the view's predicate asks the manager, which goes next
        }
        m_ownedResources = nullptr; // release products while the device is alive
        m_factories.Clear();        // and the factories (the texture factory holds the device)
    }

    void DefaultApplication::SetPrimaryScene(foundation::scene::Scene* scene) noexcept
    {
        m_primaryRun.SetScene(scene); // also repoints the instance's replicated scene when online
    }

    foundation::scene::Scene* DefaultApplication::PrimaryScene() const noexcept
    {
        return m_primaryRun.GetScene();
    }

    void DefaultApplication::SetRunBehaviorErrorHandler(
        foundation::script::IScriptErrorHandler* handler) noexcept
    {
        m_primaryRun.SetRunBehaviorErrorHandler(handler);
    }

    bool DefaultApplication::StartRunBehavior(foundation::script::BehaviorClass& scriptClass)
    {
        return m_primaryRun.StartRunBehavior(scriptClass);
    }

    void DefaultApplication::OnRenderWindow(IApplicationHost& host, FrameContext& frame)
    {
        RenderFrame(host, frame);
        FinishFrame(host, frame);
    }

    ProfilerOverlayHost& DefaultApplication::ProfilerOverlay()
    {
        if (m_profilerOverlay.Get() == nullptr)
        {
            m_profilerOverlay = core::MakeUnique<ProfilerOverlayHost>(core::DefaultAllocator(), core::DefaultAllocator());
        }
        return *m_profilerOverlay;
    }

    void DefaultApplication::OnCommandLine(int argc, char** argv)
    {
        SetScreenshotOptions(rhi::ScreenshotOptionsFromArguments(argc, argv));
        for (int i = 1; i < argc; ++i)
        {
            const core::StringView arg(reinterpret_cast<const core::utf8char*>(argv[i]));
            if (arg == core::StringView(u8"--profile-overlay"))
            {
                m_profilerOverlayAtStart = true; // shown once the GUI is up (OnStartup)
            }
            else if (arg == core::StringView(u8"--measure") && i + 1 < argc)
            {
                const core::Optional<core::i64> frames =
                    core::ParseInt(core::StringView(reinterpret_cast<const core::utf8char*>(argv[++i])));
                m_measureFrames = frames.HasValue() && frames.Value() > 0 ? static_cast<core::u64>(frames.Value()) : 0;
            }
            else if (arg == core::StringView(u8"--mesh-scene"))
            {
                m_meshScenesAtStart = true; // the default, named for runs compared under --measure
            }
            else if (arg == core::StringView(u8"--no-mesh-scene"))
            {
                m_meshScenesAtStart = false; // plain meshes extracted every frame, as before mesh scenes
            }
            else if (arg == core::StringView(u8"--measure-out") && i + 1 < argc)
            {
                m_measureOut = core::String(reinterpret_cast<const core::utf8char*>(argv[++i]));
            }
        }
    }

    namespace
    {
        void AddMeasuredMs(core::HashMap<core::u32, core::f64>& sums, core::u32 name, core::f64 ms)
        {
            if (core::f64* sum = sums.Find(name))
            {
                *sum += ms;
            }
            else
            {
                sums.InsertOrAssign(name, ms);
            }
        }

        // Milliseconds to the microsecond, for a report that reads and compares.
        [[nodiscard]] core::f64 Micro(core::f64 ms) { return core::Round(ms * 1000.0) / 1000.0; }

        void AppendMeasuredSums(core::String& out, const foundation::profiler::Profiler& profiler,
                                const core::HashMap<core::u32, core::f64>& sums, core::u64 frames)
        {
            struct Row
            {
                core::u32 name;
                core::f64 ms;
            };
            core::Array<Row> rows;
            for (const auto& kv : sums)
            {
                rows.PushBack(Row{kv.key, kv.value / static_cast<core::f64>(frames)});
            }
            rows.Sort([](const Row& a, const Row& b) { return a.ms > b.ms; });
            for (const Row& row : rows)
            {
                core::AppendFormat(out, u8"  {} ms  {}\n", Micro(row.ms), profiler.NameOf(row.name));
            }
        }
    }

    // After the warm-up, one profiler frame per update, read once its GPU passes are in.
    void DefaultApplication::MeasureStep(IApplicationHost& host)
    {
        foundation::profiler::Profiler& profiler = foundation::profiler::Profiler::Get();
        if (++m_measureUpdates == 1)
        {
            profiler.Arm();
            return;
        }
        if (m_measureUpdates < kMeasureWarmupFrames || profiler.LatestRecordedFrame() < kMeasureGpuLagFrames)
        {
            return;
        }
        const core::u64 number = profiler.LatestRecordedFrame() - kMeasureGpuLagFrames;
        if (m_measureFirst == 0)
        {
            m_measureFirst = number;
        }
        if (number < m_measureFirst + m_measured)
        {
            return; // read already
        }
        const foundation::profiler::FrameRecord* frame = profiler.Frame(m_measureFirst + m_measured);
        ++m_measured;
        if (frame != nullptr)
        {
            m_measureFrameMs += frame->Ms();
            for (const foundation::profiler::ThreadFrame& thread : frame->threads)
            {
                for (const foundation::profiler::ScopeEvent& scope : thread.scopes)
                {
                    AddMeasuredMs(m_measureCpuMs, scope.name, core::TicksToMilliseconds(scope.endTick - scope.beginTick));
                }
            }
            if (frame->gpuValid && !frame->gpu.IsEmpty())
            {
                core::u64 begin = ~0ull;
                core::u64 end = 0;
                for (const foundation::profiler::GpuPassEvent& pass : frame->gpu)
                {
                    AddMeasuredMs(m_measureGpuMs, pass.name, core::TicksToMilliseconds(pass.endTick - pass.beginTick));
                    if (pass.hasCounts)
                    {
                        MeasuredPassCounts* counts = m_measurePassCounts.Find(pass.name);
                        if (counts == nullptr)
                        {
                            counts = &m_measurePassCounts.InsertOrAssign(pass.name, MeasuredPassCounts{});
                        }
                        counts->primitives += static_cast<core::f64>(pass.counts.inputPrimitives);
                        counts->vertices += static_cast<core::f64>(pass.counts.vertexInvocations);
                        counts->fragments += static_cast<core::f64>(pass.counts.fragmentInvocations);
                        ++counts->frames;
                    }
                    begin = pass.beginTick < begin ? pass.beginTick : begin;
                    end = pass.endTick > end ? pass.endTick : end;
                }
                m_measureGpuFrameMs += core::TicksToMilliseconds(end - begin);
                ++m_measureGpuFrames;
            }
            for (const foundation::profiler::CounterValue& counter : frame->counters)
            {
                AddMeasuredMs(m_measureCounters, counter.counter, counter.value);
            }
        }
        if (m_measured >= m_measureFrames)
        {
            ReportMeasurement(profiler);
            host.RequestExit(0);
            m_measureFrames = 0;
        }
    }

    void DefaultApplication::ReportMeasurement(const foundation::profiler::Profiler& profiler)
    {
        core::String out;
        core::AppendFormat(out, u8"=== measure: {}, {} frames after {} warm-up ===\n"
                                u8"frame {} ms  gpu frame {} ms ({} frames with GPU passes)\n",
                           m_measureLabel.IsEmpty() ? core::StringView(u8"(unlabelled)") : m_measureLabel.AsView(),
                           m_measured, kMeasureWarmupFrames,
                           Micro(m_measureFrameMs / static_cast<core::f64>(m_measured)),
                           Micro(m_measureGpuFrames > 0 ? m_measureGpuFrameMs / static_cast<core::f64>(m_measureGpuFrames) : 0.0),
                           m_measureGpuFrames);
        out.Append(u8"cpu scopes, per frame (summed over threads and calls):\n");
        AppendMeasuredSums(out, profiler, m_measureCpuMs, m_measured);
        out.Append(u8"gpu passes, per frame:\n");
        AppendMeasuredSums(out, profiler, m_measureGpuMs, m_measured);
        if (!m_measurePassCounts.IsEmpty())
        {
            out.Append(u8"gpu pass counts, per frame (pipeline statistics):\n");
            struct PassRow
            {
                core::StringView name;
                const MeasuredPassCounts* counts;
            };
            core::Array<PassRow> passes;
            for (const auto& kv : m_measurePassCounts)
            {
                passes.PushBack(PassRow{profiler.NameOf(kv.key), &kv.value});
            }
            passes.Sort([](const PassRow& a, const PassRow& b) { return a.name.Compare(b.name) < 0; });
            for (const PassRow& pass : passes)
            {
                const core::f64 frames = static_cast<core::f64>(pass.counts->frames);
                core::AppendFormat(out, u8"  {}: {} primitives, {} vertex invocations, {} fragment invocations\n",
                                   pass.name, core::Round(pass.counts->primitives / frames),
                                   core::Round(pass.counts->vertices / frames), core::Round(pass.counts->fragments / frames));
            }
        }
        if (!m_measureCounters.IsEmpty())
        {
            // The engine's counters (the device's draws and binds, memory, the renderer's bytes), by
            // name, so two reports read line against line.
            out.Append(u8"counters, per frame:\n");
            const core::Span<const foundation::profiler::CounterInfo> infos = profiler.Counters();
            struct Row
            {
                core::StringView name;
                core::f64 value;
            };
            core::Array<Row> rows;
            for (const auto& kv : m_measureCounters)
            {
                rows.PushBack(Row{kv.key < infos.Size() ? infos[kv.key].name.AsView() : core::StringView(u8"?"),
                                  kv.value / static_cast<core::f64>(m_measured)});
            }
            rows.Sort([](const Row& a, const Row& b) { return a.name.Compare(b.name) < 0; });
            for (const Row& row : rows)
            {
                core::AppendFormat(out, u8"  {}: {}\n", row.name, Micro(row.value));
            }
        }
        core::ConsoleWrite(out.AsView());
        if (!m_measureOut.IsEmpty())
        {
            const core::StringView text = out.AsView();
            (void)core::WriteFile(m_measureOut.AsView(),
                                  core::Span<const core::byte>(reinterpret_cast<const core::byte*>(text.Data()), text.Size()));
        }
    }

    void DefaultApplication::RenderFrame(IApplicationHost& host, FrameContext& frame)
    {
        auto* render = host.Subsystems().GetSubsystem<engine::render::RenderSubsystem>();
        auto* scenes = host.Subsystems().GetSubsystem<engine::scene::SceneSubsystem>();
        if (render == nullptr || !render->IsReady() || scenes == nullptr ||
            frame.encoder == nullptr || !frame.backbufferView.IsValid() || frame.window == nullptr)
        {
            frame.Clear(0.08f, 0.09f, 0.12f, 1.0f); // no renderer - present a clear
            return;
        }

        const rhi::TextureFormat colorFormat = frame.window->Swap()->Format();
        // RenderTexture canvases draw before the scene so materials sampling them see this
        // frame's UI.
        if (m_gui != nullptr)
        {
            m_gui->RenderTextures(*frame.encoder, frame.frameIndex); // its canvases' and panels' textures, its bakes
        }
        render->BeginRendering(*frame.encoder, frame.frameIndex);
        // The part of the window nothing of the system covers (a phone's status bar, its camera's
        // cutout): the game's frame, its screens and its pointer keep inside it. All of it is in the
        // window's space, where the pointer is; a frame drawn pre-rotated (a phone's display that
        // presents turned) takes the window's picture turned into the backbuffer.
        const core::ContentRotation preRotation = frame.preRotation;
        const core::f32 frameW = static_cast<core::f32>(frame.windowWidth != 0 ? frame.windowWidth : frame.width);
        const core::f32 frameH = static_cast<core::f32>(frame.windowHeight != 0 ? frame.windowHeight : frame.height);
        const core::Float2 window{frameW, frameH};
        if (m_input != nullptr)
        {
            m_input->ShellSource().SetPointerArea(window); // the unfitted pointer reads 0 to 1 over the window
        }
        core::Rectangle safe = frame.window->Window().SafeArea();
        safe.x = core::Clamp(safe.x, 0.0f, frameW);
        safe.y = core::Clamp(safe.y, 0.0f, frameH);
        safe.width = core::Clamp(safe.width, 1.0f, frameW - safe.x);
        safe.height = core::Clamp(safe.height, 1.0f, frameH - safe.y);
        const bool inset = safe.x > 0.0f || safe.y > 0.0f || safe.width < frameW || safe.height < frameH;
        if (inset != m_inset)
        {
            m_inset = inset;
            UpdateFittedInput(); // the pointer goes through the fit from now on, or no longer
        }
        const auto& os = frame.window->Window();
        const core::Float2 pixelsPerUnit{os.Width() > 0 ? static_cast<core::f32>(os.PixelWidth()) / static_cast<core::f32>(os.Width()) : 1.0f,
                                         os.Height() > 0 ? static_cast<core::f32>(os.PixelHeight()) / static_cast<core::f32>(os.Height()) : 1.0f};
        const bool scaledPointer = pixelsPerUnit.x != 1.0f || pixelsPerUnit.y != 1.0f;
        if (scaledPointer != m_scaledPointer)
        {
            m_scaledPointer = scaledPointer;
            UpdateFittedInput();
        }
        if (m_fittedInput)
        {
            m_fittedInput->pixelsPerUnit = pixelsPerUnit;
        }
        // Render every non-headless instance's scenes (a headless dedicated server simulates but
        // is not drawn) and the default group's loose scenes. Clear comes from the scene's camera.
        ForEachRun(
            [&](ApplicationRun& gi)
            {
                if (gi.IsHeadless())
                {
                    return;
                }
                for (foundation::scene::Scene* scene : gi.Scenes().ActiveScenes())
                {
                    // The game's frame on this window's safe area: its render resolution fitted in,
                    // and turned a quarter when the game's orientation is not the area's shape (a
                    // landscape game on a phone held upright: the game draws at the area's pixels
                    // turned).
                    const core::ContentRotation turn = core::TurnFor(m_orientation, safe.width, safe.height);
                    const bool turned = turn != core::ContentRotation::None;
                    const core::Float2 content =
                        HasRenderResolution()
                            ? core::Float2{static_cast<core::f32>(m_renderWidth), static_cast<core::f32>(m_renderHeight)}
                            : (turned ? core::Float2{safe.height, safe.width} : core::Float2{safe.width, safe.height});
                    const core::ContentFit fit{safe, content, HasRenderResolution() ? m_renderFit : core::FitMode::Stretch, turn};
                    // The pointer's fit follows the window as it resizes and turns.
                    if (m_fittedInput)
                    {
                        m_fittedInput->fit = fit;
                    }
                    // The backbuffer is the host's to transition; its UNORM view is what a camera
                    // that blends encoded draws through.
                    foundation::render::TargetState state;
                    state.alternateView = frame.backbufferAlternateView;
                    if (!HasRenderResolution() && !turned && !inset && preRotation == core::ContentRotation::None)
                    {
                        render->RenderScene(*scene, frame.backbufferView, colorFormat, frame.width,
                                            frame.height, {}, nullptr, state);
                        continue;
                    }
                    // Drawn into the backbuffer: the window's fit, turned with the window when the
                    // frame is pre-rotated (its region turned onto the backbuffer, its turn added to).
                    const core::ContentFit drawn{core::TurnRectangle(fit.region, preRotation, window), fit.contentSize, fit.mode,
                                                 core::AddTurns(fit.rotation, preRotation)};
                    const core::Rectangle dst = drawn.DstRect();
                    const foundation::render::ViewportRect viewport{static_cast<core::i32>(dst.x), static_cast<core::i32>(dst.y),
                                                        static_cast<core::u32>(core::Max(dst.width, 1.0f)),
                                                        static_cast<core::u32>(core::Max(dst.height, 1.0f))};
                    render->RenderScene(*scene, frame.backbufferView, colorFormat, frame.width, frame.height,
                                        viewport, nullptr, state, nullptr, nullptr, nullptr,
                                        foundation::render::SceneSize::FromFit(drawn));
                }
            });
        render->EndRendering(); // scene-tier overlays (HUD/billboards) draw inside the compose

        // Window-space overlays (screen-tier UI, diagnostics, ...) composite over the finished
        // frame through the generic registry; the host names no source. They draw through the
        // backbuffer's UNORM view when the window has one: the screen UI blends encoded values,
        // as browsers do (VG's Encoded blend space).
        // The overlays load the backbuffer the scene's last pass wrote, and nothing between them
        // orders the two: the render graph leaves the backbuffer as it found it (RenderTarget) and
        // adds no barrier, and a pass begins without one. A tiled GPU can then run them overlapped and
        // the scene's write can land after the overlays', dropping the UI from a frame.
        frame.encoder->TransitionTexture(frame.backbuffer, rhi::ResourceState::RenderTarget,
                                         rhi::ResourceState::RenderTarget);
        render->RenderOverlays(*frame.encoder, frame.backbufferView, colorFormat, frame.width,
                               frame.height, frame.frameIndex, frame.backbufferAlternateView, safe, preRotation);
    }

    void DefaultApplication::CaptureScreenshot(core::StringView path)
    {
        m_screenshot.Request(path);
    }

    void DefaultApplication::OnEnterBackground(IApplicationHost&)
    {
        ForEachRun([](ApplicationRun& instance) { (void)instance.Saves().Flush(); });
    }

    void DefaultApplication::FinishFrame(IApplicationHost& host, FrameContext& frame)
    {
        ++m_renderedFrames;
        // The --screenshot run: from the due frame, one file a frame until --screenshot-count are
        // taken (each recorded here and written by the next frame's OnUpdate, before this records
        // the next), and --screenshot-exit only after the last.
        if (m_screenshotOptions.Requested() && m_screenshotsTaken < m_screenshotOptions.count &&
            (m_screenshotsTaken > 0 || m_screenshotOptions.Due(m_renderedFrames, m_runSeconds)))
        {
            m_screenshot.Request(m_screenshotOptions.PathFor(m_screenshotsTaken).AsView());
            ++m_screenshotsTaken;
            m_screenshotExitPending =
                m_screenshotOptions.exitAfter && m_screenshotsTaken == m_screenshotOptions.count;
        }
        if (!m_screenshot.Armed())
        {
            return;
        }
        auto* gfx = host.Graphics();
        if (gfx == nullptr || gfx->Raw() == nullptr || frame.encoder == nullptr ||
            frame.window == nullptr)
        {
            return; // stays armed for a frame that has a backbuffer
        }
        const bool recorded =
            m_screenshot.Record(*gfx->Raw(), *frame.encoder, frame.backbuffer,
                                frame.window->Swap()->Format(), frame.width, frame.height,
                                rhi::ResourceState::RenderTarget, 0, 0, frame.preRotation);
        if (!recorded && m_screenshotExitPending)
        {
            host.RequestExit(1); // asked for a file that cannot be produced: say so by exit code
        }
    }

    foundation::scene::EntityHandle DefaultApplication::ResolveNetworkPrefab(
        foundation::resource::ResourceManager* resources, foundation::scene::Scene& scene, const core::Guid& prefabId)
    {
        return foundation::scene::PrefabSpawnSystem::SpawnInto(scene, resources, prefabId);
    }

    net::StateReplication::SpawnHandler DefaultApplication::MakeSpawnResolver()
    {
        DefaultApplication* self = this;
        // The resolver (a prefab id to a live prefab, loaded through the app's resources); the
        // NetworkController applies it to each endpoint. The manager is read when invoked, not when
        // wired, since it is made or handed over after construction.
        return net::StateReplication::SpawnHandler{
            [self](foundation::scene::Scene& scene, const core::Guid& prefabId,
                   net::NetworkId) -> foundation::scene::EntityHandle
            { return ResolveNetworkPrefab(self->Resources(), scene, prefabId); }};
    }

    void DefaultApplication::ApplyNetworkStartup(ApplicationRun& instance)
    {
        switch (m_netStartup.role)
        {
        case net::NetworkRole::Server:
            (void)instance.StartServer(m_netStartup.listenPort, m_netStartup.dedicated);
            break;
        case net::NetworkRole::Client:
            (void)instance.Connect(m_netStartup.serverHost.AsView(), m_netStartup.serverPort);
            break;
        case net::NetworkRole::None:
        default:
            break;
        }
    }
}
