// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::Input - the `engine.input` module.
//
// The runtime hookup: owns the ActionRuntime and the device provider and evaluates once per frame
// in Update (before scenes tick: subsystem registration order puts input ahead of the scene
// subsystem in every assembly that adds it first). The provider is what makes play in editor work:
// the player passes the shell's devices, and the editor's Game tab passes its viewport's gated
// input facades.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module engine.input;

export import :fitted_input; // FittedInputSource: a game's pointer in its render pixels

import foundation.core;
import engine.domain;
import foundation.shell;
import foundation.runtime;
import foundation.run; // the runs whose action runtimes the UI reaches
import foundation.script;
import foundation.input;

using namespace foundation::core;
using namespace foundation::input;

export namespace engine::input
{
    /// How game-UI input routing treats the active source when it carries no scene binding (see
    /// SetSourceProvider). The player's shell source owns the whole window, so unbound input
    /// reaches every scene's UI (AllScenes, the default). An editor-embedded runtime sets
    /// ScreenTierOnly: unbound input (raw shell keystrokes before the Game tab exists, or the Game
    /// viewport's source while not playing) must never reach scene-tier game canvases in open
    /// editing pages, whose HUDs stay visible but not interactive.
    enum class UnboundInputScenePolicy : u8
    {
        AllScenes = 0,  // un-bound input reaches every scene's UI (player default)
        ScreenTierOnly, // un-bound input reaches only the scene-less screen tier (editor)
    };

    class InputSubsystem final : public foundation::runtime::Subsystem
    {
    public:
        /// `input` is the shell's device hub (null is tolerated: headless runs read released).
        explicit InputSubsystem(foundation::shell::IInputManager* input) : m_shellSource(input) {}

        [[nodiscard]] ActionRuntime& Runtime() noexcept { return m_runtime; }
        /// The kind of input in use (the pointer, the keyboard or a pad), from the active source's
        /// devices each frame: the one the GUI's prompts and a script's `Input.describe` follow.
        [[nodiscard]] InputKindTracker& InputKinds() noexcept { return m_inputKinds; }

        /// This subsystem's runtime, then each run's (the player's, the editor's Game tabs': the
        /// ActionRuntime a run holds as a service): the UI marks what it takes on every one, so a
        /// tap on a menu does not also reach the game's actions, and shows their touch controls.
        /// With no runs, only this subsystem's runtime.
        using ActionRuntimeVisitor = Function<void(ActionRuntime&)>;
        void ForEachActionRuntime(const ActionRuntimeVisitor& visit)
        {
            visit(m_runtime);
            foundation::run::IRunManager* runs = Manager() != nullptr ? Manager()->RunManager() : nullptr;
            if (runs != nullptr)
            {
                runs->ForEachRun(
                    [&visit](foundation::run::IRun& run)
                    {
                        if (ActionRuntime* runtime = run.Get<ActionRuntime>())
                        {
                            visit(*runtime);
                        }
                    });
            }
        }

        /// The raw shell devices as an input source. A host points an ApplicationRun's per-instance
        /// input runtime here when there is no gated viewport (the standalone player reads the
        /// window directly).
        [[nodiscard]] ShellInputSource& ShellSource() noexcept { return m_shellSource; }

        /// Installs (copies) a map: from the cooked resource, a test, or hand-authored.
        void SetMap(const InputMap& map) { m_runtime.SetMap(map); }

        // The runtime is the application's input service for scripts (the Input facade finds it
        // by type); a run with its own runtime offers that one first to the run's scripts.
        void OnRegister(foundation::runtime::SubsystemManager* manager) override
        {
            Subsystem::OnRegister(manager);
            manager->RegisterService(m_runtime);
            manager->RegisterService(m_inputKinds);
        }
        void OnUnregister() override
        {
            if (foundation::runtime::SubsystemManager* manager = Manager())
            {
                manager->UnregisterService<ActionRuntime>();
                manager->UnregisterService<InputKindTracker>();
            }
            Subsystem::OnUnregister();
        }

        /// Overrides the device source (play in editor: the Game viewport's gated facades). Null
        /// restores the shell devices.
        ///
        /// `boundSceneKey` is the per-surface scene binding: the key of the scene this source
        /// represents, compared and never reached through (the render layer's
        /// SceneOverlayView::sceneKey convention). When bound, the UI pump routes pointer probing, keyboard and text, and gamepad navigation
        /// only to that scene's UI root (plus the scene-less screen tier, which is modal while
        /// occupied) and publishes the consumption mask from that root alone, so two interactive
        /// scenes visible at once cannot cross-route on overlapping coordinates. The zero key
        /// means unbound, and UnboundScenePolicy() decides. The binding rides the override: clearing the
        /// provider clears it.
        void SetSourceProvider(IInputSourceProvider* provider,
                               foundation::scene::SceneKey boundSceneKey = {}) noexcept
        {
            m_override = provider;
            m_boundSceneKey = (provider != nullptr) ? boundSceneKey : foundation::scene::SceneKey{};
        }

        /// Clear the override if and only if it points at `source`, so a source about to be
        /// destroyed (a closing editor Game tab's viewport source) cannot leave `m_override`
        /// dangling for the next PumpInput/Update. Guarded so it never clears a different
        /// still-open tab's active source.
        void ClearSourceProviderIf(const IInputSourceProvider* source) noexcept
        {
            if (m_override == source)
            {
                m_override = nullptr;
                m_boundSceneKey = {};
            }
        }

        /// The active source's scene binding (the zero key when unbound; see SetSourceProvider).
        [[nodiscard]] foundation::scene::SceneKey BoundSceneKey() const noexcept { return m_boundSceneKey; }

        /// Routing for unbound sources (see UnboundInputScenePolicy). The editor's embedded runtime
        /// sets ScreenTierOnly once at startup; the player keeps the AllScenes default.
        void SetUnboundScenePolicy(UnboundInputScenePolicy policy) noexcept
        {
            m_unboundScenePolicy = policy;
        }
        [[nodiscard]] UnboundInputScenePolicy UnboundScenePolicy() const noexcept
        {
            return m_unboundScenePolicy;
        }

        /// The device source actions currently evaluate against. The UI subsystem reads the same
        /// facades, so game UI sees viewport-transformed coordinates in the Game tab and window
        /// coordinates in the player.
        [[nodiscard]] IInputSourceProvider& ActiveSource() noexcept
        {
            return (m_override != nullptr) ? *m_override
                                           : static_cast<IInputSourceProvider&>(m_shellSource);
        }

        // After the GUI (-640), which marks what it takes on every runtime, and before physics
        // (-600) and the scenes (-500), whose fixed steps run in their BeginFrame.
        [[nodiscard]] i32 UpdateOrder() const noexcept override { return -620; }

        // Actions are evaluated as the frame begins, this subsystem's and every run's, so what a
        // scene reads in its fixed steps and its update is this frame's input, not the last.
        void BeginFrame(f32 deltaTime) override
        {
            foundation::runtime::SubsystemManager* context = Manager();
            const f32 timeScale = context != nullptr ? context->TimeScale() : 1.0f;
            m_runtime.SetTimeScale(timeScale);
            IInputSourceProvider& devices = ActiveSource();
            m_inputKinds.Update(devices);
            m_runtime.Update(devices, deltaTime);
            foundation::run::IRunManager* runs = context != nullptr ? context->RunManager() : nullptr;
            if (runs != nullptr)
            {
                runs->ForEachRun(
                    [deltaTime, timeScale](foundation::run::IRun& run)
                    {
                        if (IRunInput* input = run.Get<IRunInput>())
                        {
                            input->DriveInput(deltaTime, timeScale);
                        }
                    });
            }
        }

    private:
        ShellInputSource m_shellSource;
        IInputSourceProvider* m_override = nullptr; // borrowed
        foundation::scene::SceneKey m_boundSceneKey{}; // the override's scene binding (comparison only)
        UnboundInputScenePolicy m_unboundScenePolicy = UnboundInputScenePolicy::AllScenes;
        ActionRuntime m_runtime;
        InputKindTracker m_inputKinds;
    };

    // The scripting facade: a foreign class named `Input` whose static methods resolve the calling
    // script's runtime (foundation.script's CurrentService, through the context the backend pushes
    // around every reflected dispatch). There are no process globals: a script with no runtime, or
    // a call from outside any script, reads released. Some backends cannot inject host
    // objects as module globals, which is why the API is static methods on a foreign class rather
    // than a passed object.
    class InputFacade final : public Object
    {
        RTTI_OBJECT(InputFacade, Object)
    public:
        /// The calling script's runtime: its run's, else the application's.
        [[nodiscard]] static ActionRuntime* Resolve() { return foundation::script::CurrentService<ActionRuntime>(); }

        [[nodiscard]] static bool isDown(String name)
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr && rt->IsDown(rt->Resolve(name.AsView()));
        }
        [[nodiscard]] static bool wasPressed(String name)
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr && rt->WasPressed(rt->Resolve(name.AsView()));
        }
        [[nodiscard]] static bool wasReleased(String name)
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr && rt->WasReleased(rt->Resolve(name.AsView()));
        }
        [[nodiscard]] static f32 value(String name)
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr ? rt->Value(rt->Resolve(name.AsView())) : 0.0f;
        }
        [[nodiscard]] static f32 valueX(String name) { return value(static_cast<String&&>(name)); }
        [[nodiscard]] static f32 valueY(String name)
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr ? rt->Value2D(rt->Resolve(name.AsView())).y : 0.0f;
        }
        /// A 2D action's value as one Float2: valueX and valueY together.
        [[nodiscard]] static Float2 value2D(String name)
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr ? rt->Value2D(rt->Resolve(name.AsView())) : Float2{0.0f, 0.0f};
        }
        static void pushSet(String name)
        {
            if (ActionRuntime* rt = Resolve())
            {
                rt->PushExclusiveSet(name.AsView());
            }
        }
        static void popSet()
        {
            if (ActionRuntime* rt = Resolve())
            {
                rt->PopExclusiveSet();
            }
        }
        /// Runs gamepad 0's motors for `seconds`: `low` the heavy, low-frequency motor and `high`
        /// the light, high-frequency one, each 0 to 1 (a crash 0.8, 0.4, 0.25; a footstep 0, 0.2,
        /// 0.05). It reaches the calling run's own pad (an editor Game tab's, the player's).
        static void rumble(f32 low, f32 high, f32 seconds) { rumble(0, low, high, seconds); }
        /// The same, for pad `gamepad` (0 first).
        static void rumble(i32 gamepad, f32 low, f32 high, f32 seconds)
        {
            if (ActionRuntime* rt = Resolve())
            {
                rt->Rumble(gamepad, low, high, seconds);
            }
        }
        /// Locks the pointer for mouse look (hidden, held in place, only its movement read: bind
        /// MouseDelta to a look action), or frees it with false. A browser grants a lock only on a
        /// click, so on the web it takes effect at the player's next click in the game. A run's end
        /// frees it.
        static void lockPointer(bool locked)
        {
            if (ActionRuntime* rt = Resolve())
            {
                rt->SetPointerLock(locked);
            }
        }
        /// Whether the pointer is locked: asked and granted. False after a browser's Escape freed it
        /// (a game shows its pause then).
        [[nodiscard]] static bool pointerLocked()
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr && rt->PointerLocked();
        }
        /// Where the pointer is over the game's view: 0 to 1 across and down from its top left,
        /// through the same fit the game's screens read, so it is right in a letterboxed or turned
        /// view (outside 0 to 1 over a bar). On a touch screen, the first finger. Pass it to
        /// scene.render.viewRay or scene.render.pick. Read it while hasPointer().
        [[nodiscard]] static Float2 pointer()
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr ? rt->Pointer() : Float2{0.0f, 0.0f};
        }
        /// Whether there is a pointer to read: a finger down, or a mouse that is not locked for
        /// mouse look (lockPointer).
        [[nodiscard]] static bool hasPointer()
        {
            ActionRuntime* rt = Resolve();
            return rt != nullptr && rt->HasPointer();
        }
        /// Stops every pad's rumble (a run's end stops it too).
        static void stopRumble()
        {
            if (ActionRuntime* rt = Resolve())
            {
                rt->StopRumble();
            }
        }
        static void enableSet(String name, bool enabled)
        {
            if (ActionRuntime* rt = Resolve())
            {
                rt->EnableSet(name.AsView(), enabled);
            }
        }
        /// What the player presses for `action` on the device in hand ("Space", "Pad South"): the
        /// control a GUI prompt for it shows, for a sentence that names it. Read from the
        /// highest-priority enabled set with the action, after the player's rebinding (rebind,
        /// setBinding); "" when it has no binding (or there is no runtime).
        [[nodiscard]] static String describe(String action) { return describe(static_cast<String&&>(action), String{}); }
        /// The same, for the action in `set`.
        [[nodiscard]] static String describe(String action, String set)
        {
            ActionRuntime* rt = Resolve();
            if (rt == nullptr)
            {
                return String{};
            }
            const InputKindTracker* kinds = foundation::script::CurrentService<InputKindTracker>();
            const InputKind kind = kinds != nullptr ? kinds->Kind() : InputKind::Pointer;
            const Optional<Binding> binding = ShownBinding::For(*rt, action.AsView(), set.AsView(), kind);
            return binding.HasValue() ? DescribeBinding(binding.Value()) : String{};
        }

        // ---- the player's rebinding, kept in the game's save ----

        /// The calling script's run's bindings; null outside a run.
        [[nodiscard]] static PlayerBindings* Bindings() { return foundation::script::CurrentService<PlayerBindings>(); }
        /// Takes the player's next press on the device in hand (the keyboard and mouse, or a pad)
        /// as `action`'s binding for that device, in place of its old one; every action reads
        /// released until then. Escape, or the pad's Back, cancels. False when the action is not a
        /// button of the game's controls.
        static bool rebind(String action) { return rebind(static_cast<String&&>(action), String{}); }
        /// The same, for the action in `set`.
        static bool rebind(String action, String set)
        {
            PlayerBindings* bindings = Bindings();
            const InputKindTracker* kinds = foundation::script::CurrentService<InputKindTracker>();
            return bindings != nullptr &&
                   bindings->BeginCapture(set.AsView(), action.AsView(), kinds != nullptr ? kinds->Kind() : InputKind::Keyboard);
        }
        /// Whether a rebind is waiting for the player's press.
        [[nodiscard]] static bool isRebinding()
        {
            const PlayerBindings* bindings = Bindings();
            return bindings != nullptr && bindings->IsCapturing();
        }
        /// Stops waiting; the action keeps its binding.
        static void cancelRebind()
        {
            if (PlayerBindings* bindings = Bindings())
                bindings->CancelCapture();
        }
        /// Binds `action` to a control by name ("Key.Space", "Mouse.Left", "Pad.South",
        /// "PadAxis.RightTrigger"), in place of its binding for that device. False for an unknown
        /// control or action, or a two-dimensional action.
        static bool setBinding(String action, String control)
        {
            return setBinding(static_cast<String&&>(action), static_cast<String&&>(control), String{});
        }
        /// The same, for the action in `set`.
        static bool setBinding(String action, String control, String set)
        {
            PlayerBindings* bindings = Bindings();
            const Optional<Binding> binding = ParseControl(control.AsView());
            return bindings != nullptr && binding.HasValue() && bindings->Set(set.AsView(), action.AsView(), binding.Value());
        }
        /// Gives `action` the game's own bindings again. False for an unknown action.
        static bool resetBinding(String action) { return resetBinding(static_cast<String&&>(action), String{}); }
        /// The same, for the action in `set`.
        static bool resetBinding(String action, String set)
        {
            PlayerBindings* bindings = Bindings();
            return bindings != nullptr && bindings->Reset(set.AsView(), action.AsView());
        }
        /// Every action back to the game's own bindings.
        static void resetAllBindings()
        {
            if (PlayerBindings* bindings = Bindings())
                bindings->ResetAll();
        }
    };

    /// Registers the facade into the global type registry (RegisterReflectedTypes then
    /// sweeps it into any script manager).
    void RegisterInputScriptFacade();
}

// Input::StaticType()'s reflection body and RegisterInputScriptFacade() live in
// InputSubsystemImpl.cpp, kept out of this interface for GCC's module handling.

export namespace engine::input
{
    /// This domain's declaration: what it brings to a scene, to reflection and to the script
    /// surface, and which resource modules come with it. Defined in the implementation unit (one
    /// instance per process); Engine.Composition lists it once.
    [[nodiscard]] const engine::DomainModule& InputDomain() noexcept;
}
