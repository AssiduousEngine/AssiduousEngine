// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Shell.Web - `foundation.shell.web:input`.
//
// The web shell's input devices, wired to the browser through Emscripten's HTML5 API. Keyboard
// (window), mouse move, button and wheel (canvas) and touch start, move and end (canvas) are
// event-driven: the callbacks fire asynchronously between animation frames, so they enqueue raw
// events. WebInputManager::Update() (called once per frame from the shell's ProcessEvents) begins
// the frame and drains the queue: each key and button is a ButtonLatch, so IsKeyPressed/Released
// ("went down/up this frame") hold the frame's edges, both of them for a press and release that
// share a frame, the same model the SDL3 shell uses. Gamepads are poll-based (the browser Gamepad API): Update()
// samples every connected pad each frame.

module;
#include "Core/Prelude.h"
#include <emscripten/html5.h>

export module foundation.shell.web:input;

import foundation.core;
import foundation.shell;

namespace core = foundation::core;

export namespace foundation::shell
{
    // Map a DOM KeyboardEvent.code (the physical key, layout-independent: "KeyW", "ArrowUp",
    // "Space", "ShiftLeft", ...) to a native KeyCode.
    [[nodiscard]] inline KeyCode KeyCodeFromDom(const char* code) noexcept
    {
        if (code == nullptr || code[0] == '\0')
        {
            return KeyCode::Unknown;
        }
        const core::StringView c(reinterpret_cast<const core::utf8char*>(code));
        const auto eq = [&c](const char8_t* s) { return c == core::StringView(s); };

        // Letters: "KeyA".."KeyZ".
        if (c.Size() == 4 && code[0] == 'K' && code[1] == 'e' && code[2] == 'y')
        {
            const char ch = code[3];
            if (ch >= 'A' && ch <= 'Z')
            {
                return static_cast<KeyCode>(static_cast<core::u32>(KeyCode::A) + (ch - 'A'));
            }
        }
        // Digits: "Digit0".."Digit9".
        if (c.Size() == 6 && code[5] >= '0' && code[5] <= '9' &&
            core::StringView(reinterpret_cast<const core::utf8char*>("Digit")) == c.SubStr(0, 5))
        {
            return static_cast<KeyCode>(static_cast<core::u32>(KeyCode::Num0) + (code[5] - '0'));
        }
        // Numpad digits: "Numpad0".."Numpad9".
        if (c.Size() == 7 && core::StringView(reinterpret_cast<const core::utf8char*>("Numpad")) ==
                                 c.SubStr(0, 6) &&
            code[6] >= '0' && code[6] <= '9')
        {
            return static_cast<KeyCode>(static_cast<core::u32>(KeyCode::Keypad0) + (code[6] - '0'));
        }
        // Function keys "F1".."F24".
        if (code[0] == 'F' && code[1] >= '1' && code[1] <= '9')
        {
            core::i32 n = code[1] - '0';
            if (code[2] >= '0' && code[2] <= '9')
            {
                n = n * 10 + (code[2] - '0');
            }
            if (n >= 1 && n <= 24)
            {
                return static_cast<KeyCode>(static_cast<core::u32>(KeyCode::F1) + (n - 1));
            }
        }

        // Named keys.
        if (eq(u8"Space")) return KeyCode::Space;
        if (eq(u8"Enter")) return KeyCode::Return;
        if (eq(u8"Escape")) return KeyCode::Escape;
        if (eq(u8"Backspace")) return KeyCode::Backspace;
        if (eq(u8"Tab")) return KeyCode::Tab;
        if (eq(u8"Minus")) return KeyCode::Minus;
        if (eq(u8"Equal")) return KeyCode::Equals;
        if (eq(u8"BracketLeft")) return KeyCode::LeftBracket;
        if (eq(u8"BracketRight")) return KeyCode::RightBracket;
        if (eq(u8"Backslash")) return KeyCode::Backslash;
        if (eq(u8"Semicolon")) return KeyCode::Semicolon;
        if (eq(u8"Quote")) return KeyCode::Apostrophe;
        if (eq(u8"Backquote")) return KeyCode::Grave;
        if (eq(u8"Comma")) return KeyCode::Comma;
        if (eq(u8"Period")) return KeyCode::Period;
        if (eq(u8"Slash")) return KeyCode::Slash;
        if (eq(u8"CapsLock")) return KeyCode::CapsLock;
        if (eq(u8"ArrowRight")) return KeyCode::Right;
        if (eq(u8"ArrowLeft")) return KeyCode::Left;
        if (eq(u8"ArrowDown")) return KeyCode::Down;
        if (eq(u8"ArrowUp")) return KeyCode::Up;
        if (eq(u8"Insert")) return KeyCode::Insert;
        if (eq(u8"Home")) return KeyCode::Home;
        if (eq(u8"PageUp")) return KeyCode::PageUp;
        if (eq(u8"Delete")) return KeyCode::Delete;
        if (eq(u8"End")) return KeyCode::End;
        if (eq(u8"PageDown")) return KeyCode::PageDown;
        if (eq(u8"ControlLeft")) return KeyCode::LeftCtrl;
        if (eq(u8"ShiftLeft")) return KeyCode::LeftShift;
        if (eq(u8"AltLeft")) return KeyCode::LeftAlt;
        if (eq(u8"MetaLeft")) return KeyCode::LeftGui;
        if (eq(u8"ControlRight")) return KeyCode::RightCtrl;
        if (eq(u8"ShiftRight")) return KeyCode::RightShift;
        if (eq(u8"AltRight")) return KeyCode::RightAlt;
        if (eq(u8"MetaRight")) return KeyCode::RightGui;
        if (eq(u8"ContextMenu")) return KeyCode::Menu;
        if (eq(u8"BrowserBack")) return KeyCode::Back;
        if (eq(u8"NumpadEnter")) return KeyCode::KeypadEnter;
        if (eq(u8"NumpadAdd")) return KeyCode::KeypadPlus;
        if (eq(u8"NumpadSubtract")) return KeyCode::KeypadMinus;
        if (eq(u8"NumpadMultiply")) return KeyCode::KeypadMultiply;
        if (eq(u8"NumpadDivide")) return KeyCode::KeypadDivide;
        if (eq(u8"NumpadDecimal")) return KeyCode::KeypadDecimal;
        if (eq(u8"PrintScreen")) return KeyCode::PrintScreen;
        if (eq(u8"ScrollLock")) return KeyCode::ScrollLock;
        if (eq(u8"Pause")) return KeyCode::Pause;
        if (eq(u8"NumLock")) return KeyCode::NumLock;
        return KeyCode::Unknown;
    }

    class WebKeyboard final : public IKeyboard
    {
    public:
        [[nodiscard]] bool IsKeyDown(KeyCode k) const override { return m_keys[Index(k)].Down; }
        [[nodiscard]] bool IsKeyPressed(KeyCode k) const override { return m_keys[Index(k)].Pressed; }
        [[nodiscard]] bool IsKeyReleased(KeyCode k) const override { return m_keys[Index(k)].Released; }
        [[nodiscard]] KeyModifiers Modifiers() const override { return m_mods; }

        void SetKey(KeyCode k, bool down) { m_keys[Index(k)].Set(down); }
        void SetModifiers(KeyModifiers m) { m_mods = m; }
        void BeginFrame()
        {
            for (ButtonLatch& key : m_keys)
            {
                key.BeginFrame();
            }
        }

    private:
        static constexpr core::u32 kCount = static_cast<core::u32>(KeyCode::Count);
        static core::u32 Index(KeyCode k) noexcept
        {
            const core::u32 i = static_cast<core::u32>(k);
            return i < kCount ? i : 0;
        }
        ButtonLatch m_keys[kCount] = {};
        KeyModifiers m_mods = KeyModifiers::None;
    };

    class WebMouse final : public IMouse
    {
    public:
        [[nodiscard]] core::f32 X() const override { return m_x; }
        [[nodiscard]] core::f32 Y() const override { return m_y; }
        [[nodiscard]] core::f32 GlobalX() const override { return m_x; }
        [[nodiscard]] core::f32 GlobalY() const override { return m_y; }
        [[nodiscard]] core::f32 DeltaX() const override { return m_dx; }
        [[nodiscard]] core::f32 DeltaY() const override { return m_dy; }
        [[nodiscard]] core::f32 ScrollX() const override { return m_sx; }
        [[nodiscard]] core::f32 ScrollY() const override { return m_sy; }
        [[nodiscard]] bool IsButtonDown(MouseButton b) const override { return m_buttons[Index(b)].Down; }
        [[nodiscard]] bool IsButtonPressed(MouseButton b) const override { return m_buttons[Index(b)].Pressed; }
        [[nodiscard]] bool IsButtonReleased(MouseButton b) const override { return m_buttons[Index(b)].Released; }
        [[nodiscard]] core::Span<const MouseStep> Steps() const override { return m_steps.View(); }
        // Relative mode is the browser's pointer lock. A page may lock the pointer only from a
        // user action, so a lock asked outside one waits: the next press on the canvas asks the
        // browser (RequestLockOnPress). RelativeMode reads the lock the browser holds, which its
        // Escape ends; the ask stays, so a press locks it again until the game frees it.
        [[nodiscard]] bool RelativeMode() const override { return m_locked; }
        void SetRelativeMode(bool enabled) override
        {
            m_lockAsked = enabled;
            if (enabled && !m_locked)
            {
                (void)emscripten_request_pointerlock(m_canvas, EM_FALSE); // granted only in a user action
            }
            else if (!enabled && m_locked)
            {
                (void)emscripten_exit_pointerlock();
            }
        }
        [[nodiscard]] bool CursorVisible() const override { return m_cursorVisible; }
        void SetCursorVisible(bool v) override { m_cursorVisible = v; }
        void SetCursor(CursorType) override {}
        void SetGlobalCapture(bool) override {}

        // Each event goes to the frame's steps too; a button's at the pointer's place.
        void OnMotion(core::f32 x, core::f32 y, core::f32 dx, core::f32 dy, core::u32 window, KeyModifiers modifiers)
        {
            m_x = x;
            m_y = y;
            m_dx += dx;
            m_dy += dy;
            m_steps.Move(core::Float2{x, y}, window, modifiers);
        }
        void OnButton(core::u32 button, bool down, core::u32 window, KeyModifiers modifiers)
        {
            if (button < kCount)
            {
                m_buttons[button].Set(down);
                m_steps.Button(static_cast<MouseButton>(button), down, core::Float2{m_x, m_y}, window, modifiers);
            }
        }
        void OnWheel(core::f32 sx, core::f32 sy)
        {
            m_sx += sx;
            m_sy += sy;
        }
        // The canvas a lock is asked for (its selector, kept by the manager).
        void SetCanvas(const char* selector) noexcept { m_canvas = selector; }
        // From a press on the canvas, a user action: a lock still asked is asked of the browser now.
        void RequestLockOnPress()
        {
            if (m_lockAsked && !m_locked && m_canvas != nullptr)
            {
                (void)emscripten_request_pointerlock(m_canvas, EM_FALSE);
            }
        }
        // The browser's pointerlockchange: whether the canvas holds the lock now.
        void OnLockChanged(bool locked) noexcept { m_locked = locked; }
        void BeginFrame()
        {
            for (ButtonLatch& button : m_buttons)
            {
                button.BeginFrame();
            }
            m_steps.Clear();
            m_dx = m_dy = m_sx = m_sy = 0.0f;
        }

    private:
        static constexpr core::u32 kCount = static_cast<core::u32>(MouseButton::Count);
        static core::u32 Index(MouseButton b) noexcept
        {
            const core::u32 i = static_cast<core::u32>(b);
            return i < kCount ? i : 0;
        }
        core::f32 m_x = 0, m_y = 0, m_dx = 0, m_dy = 0, m_sx = 0, m_sy = 0;
        ButtonLatch m_buttons[kCount] = {};
        MouseStepLog m_steps; // this frame's
        const char* m_canvas = nullptr; // the manager's selector
        bool m_lockAsked = false;       // SetRelativeMode
        bool m_locked = false;          // the browser holds the lock for the canvas
        bool m_cursorVisible = true;
    };

    class WebTouch final : public ITouch
    {
    public:
        [[nodiscard]] core::i32 TouchCount() const override
        {
            return static_cast<core::i32>(m_points.Size());
        }
        [[nodiscard]] bool GetTouchPoint(core::i32 index, TouchPoint& out) const override
        {
            if (index < 0 || static_cast<core::usize>(index) >= m_points.Size())
            {
                return false;
            }
            out = m_points[static_cast<core::usize>(index)];
            return true;
        }
        [[nodiscard]] bool HasTouch() const override { return m_points.Size() > 0; }

        // Upsert a touch point (touchstart/touchmove): normalized over the canvas, and in the
        // mouse's backing pixels. Remove drops it (touchend/touchcancel).
        void Upsert(const TouchPoint& point)
        {
            for (TouchPoint& p : m_points)
            {
                if (p.id == point.id)
                {
                    p = point;
                    return;
                }
            }
            m_points.PushBack(point);
        }
        void Remove(core::u64 id)
        {
            for (core::usize i = 0; i < m_points.Size(); ++i)
            {
                if (m_points[i].id == id)
                {
                    m_points.RemoveAt(i);
                    return;
                }
            }
        }

    private:
        core::Array<TouchPoint> m_points;
    };

    // One connected browser gamepad, filled by polling emscripten_get_gamepad_status each frame.
    class WebGamepad final : public IGamepad
    {
    public:
        [[nodiscard]] core::i32 Index() const override { return m_index; }
        [[nodiscard]] core::StringView Name() const override { return m_name; }
        [[nodiscard]] bool Connected() const override { return m_connected; }

        [[nodiscard]] bool IsButtonDown(GamepadButton b) const override
        {
            const core::i32 i = BrowserButton(b);
            return i >= 0 && m_buttons[i];
        }
        [[nodiscard]] bool IsButtonPressed(GamepadButton b) const override
        {
            const core::i32 i = BrowserButton(b);
            return i >= 0 && m_buttons[i] && !m_prevButtons[i];
        }
        [[nodiscard]] bool IsButtonReleased(GamepadButton b) const override
        {
            const core::i32 i = BrowserButton(b);
            return i >= 0 && !m_buttons[i] && m_prevButtons[i];
        }
        [[nodiscard]] core::f32 Axis(GamepadAxis a) const override
        {
            switch (a)
            {
            case GamepadAxis::LeftX: return m_axes[0];
            case GamepadAxis::LeftY: return m_axes[1];
            case GamepadAxis::RightX: return m_axes[2];
            case GamepadAxis::RightY: return m_axes[3];
            case GamepadAxis::LeftTrigger: return m_analog[6];  // standard-mapping trigger buttons
            case GamepadAxis::RightTrigger: return m_analog[7];
            default: return 0.0f;
            }
        }
        void SetRumble(core::f32, core::f32, core::u32) override {} // no html5.h haptics binding yet

        // --- polling side (called by the manager) ---
        void BeginFrame()
        {
            for (core::i32 i = 0; i < kMaxButtons; ++i)
            {
                m_prevButtons[i] = m_buttons[i];
            }
        }
        void SetDisconnected() { m_connected = false; }
        void Ingest(const EmscriptenGamepadEvent& e)
        {
            m_connected = e.connected != 0;
            m_index = static_cast<core::i32>(e.index);
            if (m_name.Size() == 0)
            {
                m_name = core::String(reinterpret_cast<const core::utf8char*>(e.id));
            }
            const core::i32 nb = static_cast<core::i32>(e.numButtons);
            for (core::i32 i = 0; i < kMaxButtons; ++i)
            {
                m_buttons[i] = (i < nb) && (e.digitalButton[i] != 0);
                m_analog[i] = (i < nb) ? static_cast<core::f32>(e.analogButton[i]) : 0.0f;
            }
            const core::i32 na = static_cast<core::i32>(e.numAxes);
            for (core::i32 i = 0; i < kMaxAxes; ++i)
            {
                m_axes[i] = (i < na) ? static_cast<core::f32>(e.axis[i]) : 0.0f;
            }
        }

    private:
        static constexpr core::i32 kMaxButtons = 20; // W3C standard-mapping button count
        static constexpr core::i32 kMaxAxes = 8;
        // Native button -> browser standard-mapping index (-1 is unmapped).
        static core::i32 BrowserButton(GamepadButton b) noexcept
        {
            switch (b)
            {
            case GamepadButton::South: return 0;
            case GamepadButton::East: return 1;
            case GamepadButton::West: return 2;
            case GamepadButton::North: return 3;
            case GamepadButton::LeftShoulder: return 4;
            case GamepadButton::RightShoulder: return 5;
            case GamepadButton::Back: return 8;
            case GamepadButton::Start: return 9;
            case GamepadButton::LeftStick: return 10;
            case GamepadButton::RightStick: return 11;
            case GamepadButton::DPadUp: return 12;
            case GamepadButton::DPadDown: return 13;
            case GamepadButton::DPadLeft: return 14;
            case GamepadButton::DPadRight: return 15;
            case GamepadButton::Guide: return 16;
            default: return -1;
            }
        }

        core::i32 m_index = 0;
        core::String m_name;
        bool m_connected = false;
        bool m_buttons[kMaxButtons] = {};
        bool m_prevButtons[kMaxButtons] = {};
        core::f32 m_analog[kMaxButtons] = {};
        core::f32 m_axes[kMaxAxes] = {};
    };

    class WebInputManager final : public IInputManager
    {
    public:
        [[nodiscard]] IKeyboard* Keyboard() override { return &m_keyboard; }
        [[nodiscard]] IMouse* Mouse() override { return &m_mouse; }
        [[nodiscard]] ITouch* Touch() override { return &m_touch; }
        [[nodiscard]] core::i32 GamepadCount() const override
        {
            return static_cast<core::i32>(m_connectedPads.Size());
        }
        [[nodiscard]] IGamepad* GetGamepad(core::i32 index) override
        {
            if (index < 0 || static_cast<core::usize>(index) >= m_connectedPads.Size())
            {
                return nullptr;
            }
            return m_connectedPads[static_cast<core::usize>(index)];
        }
        [[nodiscard]] core::Span<const InputEvent> Events() const override
        {
            return core::Span<const InputEvent>(m_events.Data(), m_events.Size());
        }
        [[nodiscard]] core::u32 HoverWindow() const override { return m_mainWindow; }
        [[nodiscard]] core::u32 FocusedWindow() const override { return m_mainWindow; }

        // The window whose text input (StartTextInput) decides whether a key press types: the
        // canvas's.
        void SetTextWindow(IWindow* window) noexcept { m_textWindow = window; }

        // Register the HTML5 event callbacks (keyboard on the window, mouse on the canvas). Called
        // once by the shell after the canvas exists. The callbacks feed the async queue below.
        void RegisterCallbacks(core::StringView canvasSelector, core::u32 mainWindowId)
        {
            m_mainWindow = mainWindowId;
            m_selector = core::String(canvasSelector);
            const char* canvas = reinterpret_cast<const char*>(m_selector.CStr());
            emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_TRUE, &OnKey);
            emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_TRUE, &OnKey);
            emscripten_set_mousemove_callback(canvas, this, EM_TRUE, &OnMouseMove);
            emscripten_set_mousedown_callback(canvas, this, EM_TRUE, &OnMouseButton);
            m_mouse.SetCanvas(canvas);
            emscripten_set_pointerlockchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, this, EM_FALSE,
                                                      &OnPointerLockChange);
            // The release on the window: a drag that leaves the canvas lets go out there, and only
            // the window hears it (a button never released stays held in the game).
            emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &OnMouseButton);
            // Focus leaving the page, or the page hidden: the releases that follow go elsewhere,
            // so whatever is held is let go now (no key stuck down after an Alt+Tab).
            emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &OnBlur);
            emscripten_set_visibilitychange_callback(this, EM_FALSE, &OnVisibilityChange);
            emscripten_set_wheel_callback(canvas, this, EM_TRUE, &OnWheel);
            emscripten_set_touchstart_callback(canvas, this, EM_TRUE, &OnTouch);
            emscripten_set_touchmove_callback(canvas, this, EM_TRUE, &OnTouch);
            emscripten_set_touchend_callback(canvas, this, EM_TRUE, &OnTouch);
            emscripten_set_touchcancel_callback(canvas, this, EM_TRUE, &OnTouch);
            // Gamepads are polled in Update(); the browser only reveals a pad after a button press.
        }

        // Per frame (shell ProcessEvents): snapshot the previous frame, then apply the events that
        // arrived since the last Update, keeping pressed/released and per-frame deltas correct.
        void Update() override
        {
            RefreshPointerScale();
            m_keyboard.BeginFrame();
            m_mouse.BeginFrame();
            m_events.Clear();
            for (const RawEvent& r : m_queue)
            {
                Apply(r);
            }
            m_queue.Clear();
            PollGamepads();
        }

    private:
        // CSS-pixel to backing-pixel scale for pointer coordinates. HTML5 mouse and touch
        // events report CSS pixels, but the window reports the canvas backing size (the
        // shell sizes the backing store at min(devicePixelRatio, 2) times the CSS size), so
        // at dpr > 1 unscaled clicks land offset and half-scale for every hit-test consumer.
        // Derived from the two live sizes (not devicePixelRatio) so the shell's cap and
        // any CSS-vs-backing policy are honored automatically.
        void RefreshPointerScale()
        {
            m_pointerScaleX = 1.0f;
            m_pointerScaleY = 1.0f;
            if (m_selector.IsEmpty())
            {
                return;
            }
            const char* canvas = reinterpret_cast<const char*>(m_selector.CStr());
            double cssW = 0.0, cssH = 0.0;
            int backingW = 0, backingH = 0;
            if (emscripten_get_element_css_size(canvas, &cssW, &cssH) !=
                    EMSCRIPTEN_RESULT_SUCCESS ||
                emscripten_get_canvas_element_size(canvas, &backingW, &backingH) !=
                    EMSCRIPTEN_RESULT_SUCCESS)
            {
                return;
            }
            m_backingWidth = static_cast<core::f32>(backingW);
            m_backingHeight = static_cast<core::f32>(backingH);
            if (cssW > 0.0 && backingW > 0)
            {
                m_pointerScaleX = static_cast<core::f32>(backingW / cssW);
            }
            if (cssH > 0.0 && backingH > 0)
            {
                m_pointerScaleY = static_cast<core::f32>(backingH / cssH);
            }
        }

        struct RawEvent
        {
            enum class Type : core::u8
            {
                Key,
                MouseMove,
                MouseButton,
                Wheel,
                Touch,
                ReleaseAll, // focus or visibility lost
                Text        // a key press typed a character while the window takes text
            } type{};
            KeyCode key{};
            KeyModifiers mods{};
            core::u32 button = 0;
            bool down = false;
            core::f32 x = 0, y = 0, dx = 0, dy = 0, sx = 0, sy = 0;
            core::u64 touchId = 0;
            core::u8 touchPhase = 0; // 0 start, 1 move, 2 end or cancel
            char text[32] = {};      // Text: the character, UTF-8, null-terminated
        };

        void Apply(const RawEvent& r)
        {
            switch (r.type)
            {
            case RawEvent::Type::Key:
            {
                m_keyboard.SetKey(r.key, r.down);
                m_keyboard.SetModifiers(r.mods);
                InputEvent e;
                e.kind = r.down ? InputEventKind::KeyDown : InputEventKind::KeyUp;
                e.window = m_mainWindow;
                e.key = r.key;
                e.modifiers = r.mods;
                m_events.PushBack(e);
                break;
            }
            case RawEvent::Type::Text:
            {
                InputEvent e;
                e.kind = InputEventKind::TextInput;
                e.window = m_mainWindow;
                CopyEventText(e.text, r.text);
                m_events.PushBack(e);
                break;
            }
            case RawEvent::Type::MouseMove:
            {
                const core::f32 x = r.x * m_pointerScaleX;
                const core::f32 y = r.y * m_pointerScaleY;
                const core::f32 dx = r.dx * m_pointerScaleX;
                const core::f32 dy = r.dy * m_pointerScaleY;
                m_mouse.OnMotion(x, y, dx, dy, m_mainWindow, r.mods);
                InputEvent e;
                e.kind = InputEventKind::MouseMove;
                e.window = m_mainWindow;
                e.x = x;
                e.y = y;
                e.dx = dx;
                e.dy = dy;
                e.modifiers = r.mods;
                m_events.PushBack(e);
                break;
            }
            case RawEvent::Type::MouseButton:
            {
                // A release heard on the window for a button the canvas never pressed: a click
                // on the page around it, nothing of the game's.
                if (!r.down && !m_mouse.IsButtonDown(static_cast<MouseButton>(r.button)))
                {
                    break;
                }
                m_mouse.OnButton(r.button, r.down, m_mainWindow, r.mods);
                InputEvent e;
                e.kind = r.down ? InputEventKind::MouseButtonDown : InputEventKind::MouseButtonUp;
                e.window = m_mainWindow;
                e.button = static_cast<MouseButton>(r.button);
                e.modifiers = r.mods;
                m_events.PushBack(e);
                break;
            }
            case RawEvent::Type::Wheel:
            {
                m_mouse.OnWheel(r.sx, r.sy);
                InputEvent e;
                e.kind = InputEventKind::MouseWheel;
                e.window = m_mainWindow;
                e.x = r.sx;
                e.y = r.sy;
                e.modifiers = r.mods;
                m_events.PushBack(e);
                break;
            }
            case RawEvent::Type::Touch:
            {
                // Backing pixels, where the mouse reports; normalized over the canvas for the
                // touch bindings, whose regions are in normalized space.
                const core::f32 px = r.x * m_pointerScaleX;
                const core::f32 py = r.y * m_pointerScaleY;
                const core::f32 x = m_backingWidth > 0.0f ? px / m_backingWidth : 0.0f;
                const core::f32 y = m_backingHeight > 0.0f ? py / m_backingHeight : 0.0f;
                if (r.touchPhase == 2)
                {
                    m_touch.Remove(r.touchId);
                }
                else
                {
                    m_touch.Upsert(TouchPoint{r.touchId, x, y, 1.0f, px, py});
                }
                InputEvent e;
                e.kind = (r.touchPhase == 0)   ? InputEventKind::TouchDown
                         : (r.touchPhase == 1) ? InputEventKind::TouchMove
                                               : InputEventKind::TouchUp;
                e.window = m_mainWindow;
                e.touchId = r.touchId;
                e.x = x;
                e.y = y;
                m_events.PushBack(e);
                CopyFingerToMouse(r.touchId, r.touchPhase, px, py);
                break;
            }
            case RawEvent::Type::ReleaseAll:
                ReleaseAll();
                break;
            }
        }

        // Every held key, button and finger lets go, with the events a real release brings.
        void ReleaseAll()
        {
            TouchPoint point;
            while (m_touch.GetTouchPoint(0, point))
            {
                RawEvent up;
                up.type = RawEvent::Type::Touch;
                up.touchId = point.id;
                up.touchPhase = 2;
                up.x = m_pointerScaleX > 0.0f ? point.pointerX / m_pointerScaleX : 0.0f;
                up.y = m_pointerScaleY > 0.0f ? point.pointerY / m_pointerScaleY : 0.0f;
                Apply(up);
            }
            for (core::u32 b = 0; b < static_cast<core::u32>(MouseButton::Count); ++b)
            {
                if (m_mouse.IsButtonDown(static_cast<MouseButton>(b)))
                {
                    RawEvent up;
                    up.type = RawEvent::Type::MouseButton;
                    up.button = b;
                    Apply(up);
                }
            }
            for (core::u32 k = 0; k < static_cast<core::u32>(KeyCode::Count); ++k)
            {
                if (m_keyboard.IsKeyDown(static_cast<KeyCode>(k)))
                {
                    RawEvent up;
                    up.type = RawEvent::Type::Key;
                    up.key = static_cast<KeyCode>(k);
                    Apply(up);
                }
            }
            m_keyboard.SetModifiers(KeyModifiers::None);
        }

        // The first finger down is the mouse too, its left button held while it is: as SDL copies a
        // finger to the mouse, so a GUI that takes the pointer from the mouse (a screen fitted to its
        // own resolution) is tapped on the web as on a phone's native app. Its events come after the
        // finger's, and a GUI that also reads the fingers knows them for the copy and drops them.
        void CopyFingerToMouse(core::u64 finger, core::u8 phase, core::f32 px, core::f32 py)
        {
            if (phase == 0 && !m_mouseFingerDown)
            {
                m_mouseFinger = finger;
                m_mouseFingerDown = true;
            }
            else if (!m_mouseFingerDown || finger != m_mouseFinger)
            {
                return;
            }
            const core::f32 dx = px - m_mouse.X();
            const core::f32 dy = py - m_mouse.Y();
            m_mouse.OnMotion(px, py, dx, dy, m_mainWindow, KeyModifiers::None);
            InputEvent move;
            move.kind = InputEventKind::MouseMove;
            move.window = m_mainWindow;
            move.x = px;
            move.y = py;
            move.dx = dx;
            move.dy = dy;
            m_events.PushBack(move);
            if (phase == 1)
            {
                return;
            }
            const bool down = phase == 0;
            if (!down)
            {
                m_mouseFingerDown = false;
            }
            m_mouse.OnButton(static_cast<core::u32>(MouseButton::Left), down, m_mainWindow, KeyModifiers::None);
            InputEvent button;
            button.kind = down ? InputEventKind::MouseButtonDown : InputEventKind::MouseButtonUp;
            button.window = m_mainWindow;
            button.button = MouseButton::Left;
            m_events.PushBack(button);
        }

        // Poll the browser Gamepad API (poll-based, unlike the event-driven devices). Rebuilds the
        // compact list of connected pads and emits button-transition events into the frame stream.
        void PollGamepads()
        {
            emscripten_sample_gamepad_data();
            const core::i32 num = emscripten_get_num_gamepads();
            m_connectedPads.Clear();
            if (num < 0) // EMSCRIPTEN_RESULT_NOT_SUPPORTED: no Gamepad API in this browser
            {
                return;
            }
            const core::i32 count = num < kMaxGamepads ? num : kMaxGamepads;
            for (core::i32 i = 0; i < count; ++i)
            {
                EmscriptenGamepadEvent ev;
                if (emscripten_get_gamepad_status(i, &ev) != EMSCRIPTEN_RESULT_SUCCESS ||
                    ev.connected == 0)
                {
                    m_slots[i].SetDisconnected();
                    continue;
                }
                m_slots[i].BeginFrame(); // snapshot previous buttons before ingesting this frame
                m_slots[i].Ingest(ev);
                m_connectedPads.PushBack(&m_slots[i]);
                // Events carry the compact index (what GetGamepad() takes); stamping the
                // browser slot would dangle after an earlier pad disconnects.
                EmitGamepadEvents(m_slots[i],
                                  static_cast<core::i32>(m_connectedPads.Size()) - 1);
            }
        }

        void EmitGamepadEvents(const WebGamepad& pad, core::i32 index)
        {
            for (core::u32 b = 0; b < static_cast<core::u32>(GamepadButton::Count); ++b)
            {
                const GamepadButton gb = static_cast<GamepadButton>(b);
                if (pad.IsButtonPressed(gb) || pad.IsButtonReleased(gb))
                {
                    InputEvent e;
                    e.kind = pad.IsButtonPressed(gb) ? InputEventKind::GamepadButtonDown
                                                     : InputEventKind::GamepadButtonUp;
                    e.window = m_mainWindow;
                    e.gamepad = index;
                    e.padButton = gb;
                    m_events.PushBack(e);
                }
            }
        }

        // The modifiers a DOM keyboard, mouse or wheel's mouse event says were held.
        template <typename DomEvent>
        [[nodiscard]] static KeyModifiers ModsFrom(const DomEvent* e)
        {
            KeyModifiers m = KeyModifiers::None;
            if (e->shiftKey)
                m = m | KeyModifiers::Shift;
            if (e->ctrlKey)
                m = m | KeyModifiers::Ctrl;
            if (e->altKey)
                m = m | KeyModifiers::Alt;
            if (e->metaKey)
                m = m | KeyModifiers::Gui;
            return m;
        }

        // --- HTML5 callbacks (plain C function pointers; userData is the manager) ---
        static EM_BOOL OnKey(int eventType, const EmscriptenKeyboardEvent* e, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            RawEvent r;
            r.type = RawEvent::Type::Key;
            r.key = KeyCodeFromDom(e->code);
            r.down = (eventType == EMSCRIPTEN_EVENT_KEYDOWN);
            r.mods = ModsFrom(e);
            self->m_queue.PushBack(r);
            // While the window takes text, a key that types a character is a text event too:
            // what a text field reads, as SDL's text input gives the desktop.
            if (r.down && self->m_textWindow != nullptr && self->m_textWindow->IsTextInputActive())
            {
                const core::usize typed = TypedCharacterLength(core::StringView(reinterpret_cast<const core::utf8char*>(e->key)), r.mods);
                if (typed > 0 && typed < sizeof(RawEvent::text))
                {
                    RawEvent text;
                    text.type = RawEvent::Type::Text;
                    for (core::usize i = 0; i < typed; ++i)
                    {
                        text.text[i] = e->key[i];
                    }
                    self->m_queue.PushBack(text);
                    return EM_TRUE; // typed into the field: not the browser's (AltGr included)
                }
            }
            // Consume plain keys so the page doesn't scroll on space and arrows, but let the
            // browser keep its own chords and function keys (F5 refresh, F12 devtools,
            // Ctrl/Cmd+C/V/R/W...); eating those turns the tab into a trap.
            const bool browserChord = (e->ctrlKey != 0) || (e->metaKey != 0);
            const bool functionKey = e->code[0] == 'F' && e->code[1] >= '0' && e->code[1] <= '9';
            return (browserChord || functionKey) ? EM_FALSE : EM_TRUE;
        }
        static EM_BOOL OnMouseMove(int, const EmscriptenMouseEvent* e, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            RawEvent r;
            r.type = RawEvent::Type::MouseMove;
            r.x = static_cast<core::f32>(e->targetX);
            r.y = static_cast<core::f32>(e->targetY);
            r.dx = static_cast<core::f32>(e->movementX);
            r.dy = static_cast<core::f32>(e->movementY);
            r.mods = ModsFrom(e);
            self->m_queue.PushBack(r);
            return EM_TRUE;
        }
        static EM_BOOL OnMouseButton(int eventType, const EmscriptenMouseEvent* e, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            RawEvent r;
            r.type = RawEvent::Type::MouseButton;
            // DOM button: 0 left, 1 middle, 2 right (matches MouseButton Left/Middle/Right order).
            r.button = static_cast<core::u32>(e->button);
            r.down = (eventType == EMSCRIPTEN_EVENT_MOUSEDOWN);
            r.mods = ModsFrom(e);
            self->m_queue.PushBack(r);
            if (r.down)
            {
                self->m_mouse.RequestLockOnPress(); // inside the press: the browser grants it here
            }
            return EM_TRUE;
        }
        static EM_BOOL OnPointerLockChange(int, const EmscriptenPointerlockChangeEvent* e, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            self->m_mouse.OnLockChanged(e->isActive != 0); // only the canvas asks for one
            return EM_FALSE;
        }
        static EM_BOOL OnBlur(int, const EmscriptenFocusEvent*, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            RawEvent r;
            r.type = RawEvent::Type::ReleaseAll;
            self->m_queue.PushBack(r);
            return EM_FALSE;
        }
        static EM_BOOL OnVisibilityChange(int, const EmscriptenVisibilityChangeEvent* e, void* userData)
        {
            if (e->hidden)
            {
                auto* self = static_cast<WebInputManager*>(userData);
                RawEvent r;
                r.type = RawEvent::Type::ReleaseAll;
                self->m_queue.PushBack(r);
            }
            return EM_FALSE;
        }
        static EM_BOOL OnWheel(int, const EmscriptenWheelEvent* e, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            RawEvent r;
            r.type = RawEvent::Type::Wheel;
            // Normalize to "notches", honoring deltaMode: pixels (Chrome, about 100 a notch),
            // lines (Firefox, about 3 a notch), or pages. Ignoring the mode would make Firefox
            // scroll about 30x too slow. Scrolling up is positive.
            const core::f32 perNotch = (e->deltaMode == DOM_DELTA_LINE)   ? 3.0f
                                       : (e->deltaMode == DOM_DELTA_PAGE) ? 1.0f
                                                                          : 100.0f;
            r.sx = -static_cast<core::f32>(e->deltaX) / perNotch;
            r.sy = -static_cast<core::f32>(e->deltaY) / perNotch;
            r.mods = ModsFrom(&e->mouse);
            self->m_queue.PushBack(r);
            return EM_TRUE;
        }
        static EM_BOOL OnTouch(int eventType, const EmscriptenTouchEvent* e, void* userData)
        {
            auto* self = static_cast<WebInputManager*>(userData);
            const core::u8 phase = (eventType == EMSCRIPTEN_EVENT_TOUCHSTART)  ? 0
                                   : (eventType == EMSCRIPTEN_EVENT_TOUCHMOVE) ? 1
                                                                               : 2; // end or cancel
            for (int i = 0; i < e->numTouches; ++i)
            {
                const EmscriptenTouchPoint& t = e->touches[i];
                if (t.isChanged == 0)
                {
                    continue; // only the points that actually changed in this event
                }
                RawEvent r;
                r.type = RawEvent::Type::Touch;
                r.touchId = static_cast<core::u64>(t.identifier);
                r.x = static_cast<core::f32>(t.targetX);
                r.y = static_cast<core::f32>(t.targetY);
                r.touchPhase = phase;
                self->m_queue.PushBack(r);
            }
            return EM_TRUE; // consume so the browser doesn't scroll/zoom the page on a canvas touch
        }

        static constexpr core::i32 kMaxGamepads = 4;

        WebKeyboard m_keyboard;
        WebMouse m_mouse;
        WebTouch m_touch;
        core::u64 m_mouseFinger = 0;     // the finger the mouse copies (CopyFingerToMouse)
        bool m_mouseFingerDown = false;
        WebGamepad m_slots[kMaxGamepads];            // one per browser gamepad index (stable state)
        core::Array<WebGamepad*> m_connectedPads;    // compact list of currently-connected pads
        core::f32 m_pointerScaleX = 1.0f; // CSS to backing pixels (see RefreshPointerScale)
        core::f32 m_pointerScaleY = 1.0f;
        core::f32 m_backingWidth = 0.0f; // the canvas's backing size: touches normalize over it
        core::f32 m_backingHeight = 0.0f;
        core::Array<RawEvent> m_queue;   // filled async by the callbacks, drained in Update()
        core::Array<InputEvent> m_events; // this frame's event stream (valid until next Update)
        core::u32 m_mainWindow = 0;
        IWindow* m_textWindow = nullptr; // whose text input decides whether a key types
        core::String m_selector; // kept alive for the mouse callbacks' target
    };
}
