// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

#include <doctest/doctest.h>

#include "Core/Prelude.h"

#include <cstdlib> // setenv
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h> // synthetic events + window id (tests exercise the close path)

import foundation.core;
import foundation.runtime;
import foundation.shell;
import foundation.runtime.client;
import foundation.runtime.desktop; // RunApplication (the desktop runner)
import foundation.shell.sdl3;

using namespace foundation::core;
using namespace foundation::runtime;
using namespace foundation::shell;

namespace
{
    // Force SDL's headless "dummy" video driver so these run in CI without a
    // display and never flash a real window. Set before any SDL_Init.
    struct ForceDummyDriver
    {
        ForceDummyDriver()
        {
#ifdef _WIN32
            _putenv_s("SDL_VIDEODRIVER", "dummy");
#else
            ::setenv("SDL_VIDEODRIVER", "dummy", 1);
#endif
        }
    };
    const ForceDummyDriver g_forceDummy;

    // Exits the run loop after a fixed number of frames.
    class FrameCountApp final : public IApplication
    {
    public:
        int frames = 0;
        void OnUpdate(IApplicationHost& host, f32) override
        {
            if (++frames == 5)
            {
                host.RequestExit(3);
            }
        }
    };
}

TEST_CASE("shell.sdl3: SDL3 shell creates a window and reports state")
{
    WindowSettings settings;
    settings.title = u8"Shell Test";
    settings.width = 640;
    settings.height = 480;

    SDL3Shell shell(DefaultAllocator(), settings);
    if (shell.MainWindow() == nullptr)
    {
        MESSAGE("SDL video init/window creation unavailable; skipping");
        CHECK_FALSE(shell.IsRunning());
        return;
    }

    CHECK(shell.MainWindow()->Width() == 640u);
    CHECK(shell.MainWindow()->Height() == 480u);
    CHECK(shell.IsRunning());

    // Under the dummy driver the reported window system is shell-dependent:
    // Linux reports Unknown (no real display), Windows still reports Win32.
    // Native() must be callable and self-consistent either way.
    const NativeWindow native = shell.MainWindow()->Native();
#if PLATFORM_WINDOWS
    CHECK(native.system == WindowSystem::Win32);
#else
    CHECK(native.system == WindowSystem::Unknown);
#endif

    shell.ProcessEvents(); // pump (no pending events): must not change state
    CHECK(shell.IsRunning());
}

TEST_CASE("shell.sdl3: a window-close event stops the shell")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    auto* window = static_cast<SDL3Window*>(shell.MainWindow())->Handle();
    REQUIRE(window != nullptr);

    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    event.window.windowID = SDL_GetWindowID(window);
    SDL_PushEvent(&event);

    shell.ProcessEvents();
    CHECK_FALSE(shell.IsRunning());
    CHECK_FALSE(shell.MainWindow()->IsOpen());
}

// On Wayland a window's new state takes effect only with the app's next frame; an app that skips
// idle frames hears that one is wanted (otherwise a window left idle takes no pointer until resized).
TEST_CASE("shell.sdl3: an exposed window asks for a frame")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_EXPOSED;
    event.window.windowID = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());
    SDL_PushEvent(&event);

    shell.ProcessEvents();
    bool exposed = false;
    for (const WindowEvent& e : shell.WindowManager()->Events())
    {
        exposed = exposed || (e.type == WindowEventType::Exposed && e.windowId == shell.MainWindow()->Id());
    }
    CHECK(exposed);
}

TEST_CASE("shell.sdl3: a finger the platform takes back, and a trackpad's pinch, reach the input events")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    const SDL_WindowID window = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());

    SDL_Event down{};
    down.type = SDL_EVENT_FINGER_DOWN;
    down.tfinger.windowID = window;
    down.tfinger.fingerID = 7;
    down.tfinger.x = 0.5f;
    down.tfinger.y = 0.5f;
    SDL_PushEvent(&down);
    SDL_Event cancel = down;
    cancel.type = SDL_EVENT_FINGER_CANCELED;
    SDL_PushEvent(&cancel);
    const SDL_EventType pinches[] = {SDL_EVENT_PINCH_BEGIN, SDL_EVENT_PINCH_UPDATE, SDL_EVENT_PINCH_END};
    for (const SDL_EventType type : pinches)
    {
        SDL_Event pinch{};
        pinch.type = type;
        pinch.pinch.windowID = window;
        pinch.pinch.scale = 1.25f;
        SDL_PushEvent(&pinch);
    }

    shell.ProcessEvents();
    bool cancelled = false;
    int pinchKinds = 0;
    float scale = 0.0f;
    for (const InputEvent& e : shell.Input()->Events())
    {
        cancelled = cancelled || (e.kind == InputEventKind::TouchCancel && e.touchId == 7);
        if (e.kind == InputEventKind::PinchBegin || e.kind == InputEventKind::PinchEnd)
        {
            ++pinchKinds;
        }
        if (e.kind == InputEventKind::PinchUpdate)
        {
            ++pinchKinds;
            scale = e.value;
        }
    }
    CHECK(cancelled);
    CHECK(pinchKinds == 3);
    CHECK(scale == doctest::Approx(1.25f));
    CHECK(shell.Input()->Touch()->TouchCount() == 0); // the cancelled finger is gone
}

TEST_CASE("shell.sdl3: keyboard events drive double-buffered key state")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    IInputManager* input = shell.Input();
    REQUIRE(input != nullptr);
    REQUIRE(input->Keyboard() != nullptr);
    IKeyboard* kb = input->Keyboard();

    const SDL_WindowID winId =
        SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());

    auto pushKey = [winId](bool down)
    {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        e.key.windowID = winId;
        e.key.scancode = SDL_SCANCODE_A;
        e.key.down = down;
        e.key.mod = SDL_KMOD_LSHIFT;
        SDL_PushEvent(&e);
    };

    // Frame 1: the key goes down, so Down and Pressed this frame.
    pushKey(true);
    shell.ProcessEvents();
    CHECK(kb->IsKeyDown(KeyCode::A));
    CHECK(kb->IsKeyPressed(KeyCode::A));
    CHECK(HasFlag(kb->Modifiers(), KeyModifiers::LeftShift));

    // Frame 2: still held, no longer "pressed this frame".
    shell.ProcessEvents();
    CHECK(kb->IsKeyDown(KeyCode::A));
    CHECK_FALSE(kb->IsKeyPressed(KeyCode::A));

    // Frame 3: the key goes up, so Released this frame and no longer down.
    pushKey(false);
    shell.ProcessEvents();
    CHECK_FALSE(kb->IsKeyDown(KeyCode::A));
    CHECK(kb->IsKeyReleased(KeyCode::A));
}

TEST_CASE("shell.sdl3: a window nothing covers is all safe area, in its pixels")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    const IWindow& window = *shell.MainWindow();
    const Rectangle safe = window.SafeArea();
    CHECK(safe.x == 0.0f);
    CHECK(safe.y == 0.0f);
    CHECK(safe.width == static_cast<f32>(window.PixelWidth()));
    CHECK(safe.height == static_cast<f32>(window.PixelHeight()));
}

TEST_CASE("shell.sdl3: a phone's back button is the Back key")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    SDL_Event e{};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.windowID = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());
    e.key.scancode = SDL_SCANCODE_AC_BACK; // what SDL reports for Android's back button
    e.key.down = true;
    SDL_PushEvent(&e);
    shell.ProcessEvents();
    CHECK(shell.Input()->Keyboard()->IsKeyDown(KeyCode::Back));
}

TEST_CASE("shell.sdl3: mouse motion and buttons are tracked")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    IInputManager* input = shell.Input();
    REQUIRE(input != nullptr);
    IMouse* mouse = input->Mouse();
    REQUIRE(mouse != nullptr);

    const SDL_WindowID winId =
        SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());

    SDL_Event motion{};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.windowID = winId;
    motion.motion.x = 12.0f;
    motion.motion.y = 34.0f;
    motion.motion.xrel = 12.0f;
    motion.motion.yrel = 34.0f;
    SDL_PushEvent(&motion);

    SDL_Event button{};
    button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    button.button.windowID = winId;
    button.button.button = SDL_BUTTON_LEFT; // 1-based; maps to MouseButton::Left
    button.button.down = true;
    SDL_PushEvent(&button);

    shell.ProcessEvents();
    CHECK(mouse->X() == 12.0f);
    CHECK(mouse->Y() == 34.0f);
    CHECK(mouse->DeltaX() == 12.0f);
    CHECK(mouse->IsButtonDown(MouseButton::Left));
    CHECK(mouse->IsButtonPressed(MouseButton::Left));

    // Next frame with no events: deltas reset, button still held.
    shell.ProcessEvents();
    CHECK(mouse->DeltaX() == 0.0f);
    CHECK(mouse->IsButtonDown(MouseButton::Left));
    CHECK_FALSE(mouse->IsButtonPressed(MouseButton::Left));
}

TEST_CASE("shell.sdl3: a click or a tap whose press and release share a frame reads as both")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    IInputManager* input = shell.Input();
    REQUIRE(input != nullptr);
    IMouse* mouse = input->Mouse();
    IKeyboard* kb = input->Keyboard();
    REQUIRE(mouse != nullptr);
    REQUIRE(kb != nullptr);
    const SDL_WindowID winId = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());

    constexpr bool kDownThenUp[2] = {true, false};
    // A quick click: down and up before the frame reads them (a slow frame, a fast finger).
    for (const bool down : kDownThenUp)
    {
        SDL_Event button{};
        button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        button.button.windowID = winId;
        button.button.button = SDL_BUTTON_LEFT;
        button.button.down = down;
        SDL_PushEvent(&button);
    }
    // And a quick tap of a key.
    for (const bool down : kDownThenUp)
    {
        SDL_Event key{};
        key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        key.key.windowID = winId;
        key.key.scancode = SDL_SCANCODE_A;
        key.key.down = down;
        SDL_PushEvent(&key);
    }
    shell.ProcessEvents();
    CHECK_FALSE(mouse->IsButtonDown(MouseButton::Left));
    CHECK(mouse->IsButtonPressed(MouseButton::Left)); // not lost between the frame's two ends
    CHECK(mouse->IsButtonReleased(MouseButton::Left));
    CHECK_FALSE(kb->IsKeyDown(KeyCode::A));
    CHECK(kb->IsKeyPressed(KeyCode::A));
    CHECK(kb->IsKeyReleased(KeyCode::A));

    // The next frame, nothing new.
    shell.ProcessEvents();
    CHECK_FALSE(mouse->IsButtonPressed(MouseButton::Left));
    CHECK_FALSE(mouse->IsButtonReleased(MouseButton::Left));
    CHECK_FALSE(kb->IsKeyPressed(KeyCode::A));
}

TEST_CASE("shell.sdl3: the mouse keeps the frame's moves and button changes in order, each where it happened")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    IMouse* mouse = shell.Input()->Mouse();
    REQUIRE(mouse != nullptr);
    const SDL_WindowID winId = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());
    const auto move = [winId](float x)
    {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = winId;
        e.motion.x = x;
        e.motion.y = x;
        SDL_PushEvent(&e);
    };
    const auto button = [winId](bool down, float x)
    {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = winId;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = down;
        e.button.x = x;
        e.button.y = x;
        SDL_PushEvent(&e);
    };
    // One slow frame: a drag from 20 to 50, then a second click at 60, then the pointer moves on.
    move(10.0f);
    button(true, 20.0f);
    move(30.0f);
    move(40.0f);
    button(false, 50.0f);
    button(true, 60.0f);
    button(false, 60.0f);
    move(70.0f);
    move(80.0f);
    shell.ProcessEvents();

    struct Expected
    {
        MouseStepKind kind;
        float at;
    };
    // A drag keeps every move; moves with no button held are kept as the last.
    const Expected expected[] = {
        {MouseStepKind::Move, 10.0f}, {MouseStepKind::Down, 20.0f}, {MouseStepKind::Move, 30.0f}, {MouseStepKind::Move, 40.0f},
        {MouseStepKind::Up, 50.0f},   {MouseStepKind::Down, 60.0f}, {MouseStepKind::Up, 60.0f},   {MouseStepKind::Move, 80.0f},
    };
    const Span<const MouseStep> steps = mouse->Steps();
    REQUIRE(steps.Size() == sizeof(expected) / sizeof(expected[0]));
    for (usize i = 0; i < steps.Size(); ++i)
    {
        CAPTURE(i);
        CHECK(steps[i].kind == expected[i].kind);
        CHECK(steps[i].at.x == expected[i].at);
        CHECK(steps[i].at.y == expected[i].at);
        CHECK(steps[i].window == static_cast<u32>(winId));
        if (steps[i].kind != MouseStepKind::Move)
            CHECK(steps[i].button == MouseButton::Left);
    }
    CHECK(mouse->X() == 80.0f); // the polled place is where the frame ended

    // The next frame starts with none.
    shell.ProcessEvents();
    CHECK(mouse->Steps().Size() == 0u);
}

TEST_CASE("shell.sdl3: cursor state is settable")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    IMouse* mouse = shell.Input()->Mouse();
    REQUIRE(mouse != nullptr);

    CHECK(mouse->CursorVisible());
    mouse->SetCursorVisible(false);
    CHECK_FALSE(mouse->CursorVisible());
    mouse->SetCursorVisible(true);
    CHECK(mouse->CursorVisible());

    // Exercises the system-cursor cache/mapping across a range of types; under
    // the dummy driver creation may fail, but the calls must be safe either way.
    mouse->SetCursor(CursorType::Pointer);
    mouse->SetCursor(CursorType::Text);
    mouse->SetCursor(CursorType::ResizeNWSE);
    mouse->SetCursor(CursorType::Pointer); // cached on second use
    mouse->SetCursor(CursorType::Default);
}

TEST_CASE("shell.sdl3: input exposes a gamepad list")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    IInputManager* input = shell.Input();
    REQUIRE(input != nullptr);
    // No physical gamepads under the dummy driver; the list is simply empty.
    CHECK(input->GamepadCount() == 0);
    CHECK(input->GetGamepad(0) == nullptr);
}

TEST_CASE("shell.sdl3: RequestExit stops the shell")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    CHECK(shell.IsRunning());
    shell.RequestExit();
    CHECK_FALSE(shell.IsRunning());
}

// A phone takes the app out of view and gives it back: the shell answers as SDL raises the events
// (its event watch), before the next pump, and says where the app is between them.
TEST_CASE("shell.sdl3: going to the background and back is answered as SDL raises it")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    int background = 0;
    int foreground = 0;
    shell.OnEnterBackground = [&]() { ++background; };
    shell.OnEnterForeground = [&]() { ++foreground; };
    CHECK_FALSE(shell.InBackground());

    SDL_Event event{};
    event.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
    SDL_PushEvent(&event);
    CHECK(background == 1); // during the push, before any pump
    CHECK(shell.InBackground());
    event.type = SDL_EVENT_DID_ENTER_BACKGROUND;
    SDL_PushEvent(&event);
    shell.ProcessEvents();
    CHECK(background == 1); // once for the going, whichever of SDL's events say it
    CHECK(shell.InBackground());

    event.type = SDL_EVENT_WILL_ENTER_FOREGROUND;
    SDL_PushEvent(&event);
    CHECK(foreground == 0); // the window's new surface comes with the last word, not the first
    event.type = SDL_EVENT_DID_ENTER_FOREGROUND;
    SDL_PushEvent(&event);
    CHECK(foreground == 1);
    CHECK_FALSE(shell.InBackground());
    shell.ProcessEvents();
    CHECK(shell.IsRunning());
}

TEST_CASE("shell.sdl3: RunApplication drives the app until it exits")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }

    FrameCountApp app;
    const int code = RunApplication(app, shell); // the desktop runner (foundation.runtime.desktop)

    CHECK(code == 3);
    CHECK(app.frames == 5); // RequestExit(3) ended the loop
}

TEST_CASE("shell.sdl3: window geometry accessors + global mouse are callable")
{
    WindowSettings settings;
    settings.width = 500;
    settings.height = 400;
    settings.positioned = true;
    settings.x = 64;
    settings.y = 48;
    settings.borderless = true; // exercise the borderless-flag creation path

    SDL3Shell shell(DefaultAllocator(), settings);
    if (shell.MainWindow() == nullptr)
    {
        MESSAGE("SDL video init/window creation unavailable; skipping");
        return;
    }
    IWindow* w = shell.MainWindow();

    // Under the dummy driver the manager may not honor an exact OS position, so we don't assert
    // coordinates, only that the accessors are safe and content scale is positive (our impl floors
    // SDL's pre-show 0 to 1.0).
    (void)w->X();
    (void)w->Y();
    CHECK(w->ContentScale() > 0.0f);

    // Atomic move and resize must not crash; SetSize updates the locally-cached reported size.
    w->SetPosition(100, 120);
    w->SetSize(320u, 240u);
    CHECK(w->Width() == 320u);
    CHECK(w->Height() == 240u);

    // Global cursor position query is callable (value is device/driver-dependent).
    IMouse* mouse = shell.Input()->Mouse();
    REQUIRE(mouse != nullptr);
    (void)mouse->GlobalX();
    (void)mouse->GlobalY();
}

TEST_CASE("shell.sdl3: keypad and function scancodes map (KP_ENTER was silently Unknown)")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    IKeyboard* kb = shell.Input()->Keyboard();
    const SDL_WindowID winId =
        SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());

    auto push = [winId](SDL_Scancode sc, bool down)
    {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        e.key.windowID = winId;
        e.key.scancode = sc;
        e.key.down = down;
        SDL_PushEvent(&e);
    };

    struct Expect
    {
        SDL_Scancode sc;
        KeyCode key;
    };
    const Expect cases[] = {
        {SDL_SCANCODE_KP_ENTER, KeyCode::KeypadEnter},
        {SDL_SCANCODE_KP_0, KeyCode::Keypad0},
        {SDL_SCANCODE_KP_5, KeyCode::Keypad5},
        {SDL_SCANCODE_KP_PLUS, KeyCode::KeypadPlus},
        {SDL_SCANCODE_F13, KeyCode::F13},
        {SDL_SCANCODE_GRAVE, KeyCode::Grave},
        {SDL_SCANCODE_PRINTSCREEN, KeyCode::PrintScreen},
    };
    for (const Expect& c : cases)
    {
        push(c.sc, true);
        shell.ProcessEvents();
        CHECK(kb->IsKeyDown(c.key));
        push(c.sc, false);
        shell.ProcessEvents();
        CHECK_FALSE(kb->IsKeyDown(c.key));
    }
}

TEST_CASE("shell.sdl3: the screens are read, one of them primary; a moved window is reported; a raise is safe; a title is set")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        MESSAGE("SDL video init/window creation unavailable; skipping");
        return;
    }
    const Span<const Screen> screens = shell.WindowManager()->Screens();
    REQUIRE(screens.Size() > 0u); // the dummy driver has a display of its own
    usize primaries = 0;
    for (const Screen& screen : screens)
    {
        CHECK(screen.id != 0u);
        CHECK(screen.width > 0u);
        CHECK(screen.height > 0u);
        CHECK(screen.scale > 0.0f);
        // The usable room lies within the bounds.
        CHECK(screen.usableX >= screen.x);
        CHECK(screen.usableY >= screen.y);
        CHECK(screen.usableWidth <= screen.width);
        CHECK(screen.usableHeight <= screen.height);
        primaries += screen.primary ? 1u : 0u;
    }
    CHECK(primaries == 1u);

    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_MOVED;
    event.window.windowID = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());
    event.window.data1 = 210;
    event.window.data2 = 140;
    SDL_PushEvent(&event);
    shell.ProcessEvents();
    bool moved = false;
    for (const WindowEvent& e : shell.WindowManager()->Events())
        if (e.type == WindowEventType::Moved && e.windowId == shell.MainWindow()->Id())
        {
            moved = true;
            CHECK(e.x == 210);
            CHECK(e.y == 140);
        }
    CHECK(moved);

    shell.MainWindow()->Raise();
    // Any number of windows, placed by the application but on Wayland (the dummy driver here).
    const WindowCapabilities can = shell.WindowManager()->Capabilities();
    CHECK(can.multipleWindows);
    CHECK(can.placesWindows == (StringView(reinterpret_cast<const utf8char*>(SDL_GetCurrentVideoDriver())) != StringView(u8"wayland")));
    shell.MainWindow()->SetTitle(u8"Profiler + 2");
    CHECK(StringView(reinterpret_cast<const utf8char*>(SDL_GetWindowTitle(static_cast<SDL3Window*>(shell.MainWindow())->Handle()))) ==
          StringView(u8"Profiler + 2"));
}

// SDL's mouse events carry no modifiers: the shell gives each the ones held, so a Shift+click, a
// Shift drag and a Ctrl+wheel reach a GUI as such.
TEST_CASE("shell.sdl3: a mouse event carries the modifiers held")
{
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    const SDL_WindowID window = SDL_GetWindowID(static_cast<SDL3Window*>(shell.MainWindow())->Handle());
    SDL_SetModState(static_cast<SDL_Keymod>(SDL_KMOD_LSHIFT | SDL_KMOD_LCTRL));
    SDL_Event press{};
    press.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    press.button.windowID = window;
    press.button.button = SDL_BUTTON_LEFT;
    press.button.down = true;
    SDL_PushEvent(&press);
    SDL_Event motion{};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.windowID = window;
    SDL_PushEvent(&motion);
    SDL_Event wheel{};
    wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.windowID = window;
    wheel.wheel.y = 1.0f;
    SDL_PushEvent(&wheel);

    shell.ProcessEvents();
    SDL_SetModState(SDL_KMOD_NONE);
    int carried = 0;
    for (const InputEvent& e : shell.Input()->Events())
    {
        const bool mouse = e.kind == InputEventKind::MouseButtonDown || e.kind == InputEventKind::MouseMove || e.kind == InputEventKind::MouseWheel;
        if (mouse && HasFlag(e.modifiers, KeyModifiers::LeftShift) && HasFlag(e.modifiers, KeyModifiers::LeftCtrl))
            ++carried;
    }
    CHECK(carried == 3);
}

// What windows can do by SDL's video driver: as many as wanted, placed by the application, on a
// desktop's X11 or Windows; none placed on Wayland, where the compositor places them; one, placed
// by the system, on Android, where an app has the activity's window alone.
TEST_CASE("sdl3 shell: window capabilities by video driver")
{
    const WindowCapabilities x11 = SDL3WindowManager::CapabilitiesFor("x11");
    CHECK(x11.multipleWindows);
    CHECK(x11.placesWindows);
    const WindowCapabilities windows = SDL3WindowManager::CapabilitiesFor("windows");
    CHECK(windows.multipleWindows);
    CHECK(windows.placesWindows);
    const WindowCapabilities wayland = SDL3WindowManager::CapabilitiesFor("wayland");
    CHECK(wayland.multipleWindows);
    CHECK_FALSE(wayland.placesWindows);
    const WindowCapabilities android = SDL3WindowManager::CapabilitiesFor("android");
    CHECK_FALSE(android.multipleWindows);
    CHECK_FALSE(android.placesWindows);
    const WindowCapabilities none = SDL3WindowManager::CapabilitiesFor(nullptr);
    CHECK(none.multipleWindows);
    CHECK(none.placesWindows);
}

TEST_CASE("shell.sdl3: unplugging a pad leaves the others their numbers")
{
    // Removing a pad shifted the ones after it down a number, so player 2's pad became player 1's
    // (bindings and pad events name a pad by number).
    SDL3Shell shell(DefaultAllocator());
    if (shell.MainWindow() == nullptr)
    {
        return;
    }
    IInputManager* input = shell.Input();
    REQUIRE(input != nullptr);
    // Pads already connected to the machine hold the first numbers; the test's own come after them.
    shell.ProcessEvents();
    const i32 existing = input->GamepadCount();
    auto attach = []()
    {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        return SDL_AttachVirtualJoystick(&desc);
    };
    const SDL_JoystickID first = attach();
    const SDL_JoystickID second = attach();
    if (first == 0 || second == 0)
    {
        return; // no virtual joysticks in this SDL
    }
    shell.ProcessEvents();
    REQUIRE(input->GamepadCount() == existing + 2);
    IGamepad* secondPad = input->GetGamepad(existing + 1);
    REQUIRE(secondPad != nullptr);

    SDL_DetachVirtualJoystick(first);
    shell.ProcessEvents();
    CHECK(input->GetGamepad(existing) == nullptr); // its slot is empty
    CHECK(input->GetGamepad(existing + 1) == secondPad);
    CHECK(secondPad->Index() == existing + 1);

    const SDL_JoystickID third = attach(); // a pad plugged in takes the free slot
    shell.ProcessEvents();
    REQUIRE(input->GetGamepad(existing) != nullptr);
    CHECK(input->GetGamepad(existing)->Index() == existing);
    CHECK(input->GamepadCount() == existing + 2);

    SDL_DetachVirtualJoystick(second);
    shell.ProcessEvents();
    CHECK(input->GamepadCount() == existing + 1); // trailing empty slots go
    SDL_DetachVirtualJoystick(third);
    shell.ProcessEvents();
}
