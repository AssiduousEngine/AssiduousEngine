// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Shell - `:input` partition.
//
// Abstract input device interfaces: IKeyboard, IMouse, IGamepad, ITouch, and
// IInputManager (the aggregate the shell exposes). State is double-buffered
// per frame so callers can ask Down (held), Pressed (this frame), and Released
// (this frame). Backends implement these; IInputManager::Update() rolls the
// frame.

module;
#include "Core/Prelude.h"

export module foundation.shell:input;

import foundation.core;
import :input_types;

namespace core = foundation::core;

export namespace foundation::shell
{
    // One button's state and the edges since the frame began. Pressed and released are the edges
    // the frame's events brought, latched until the next frame: a press and its release arriving in
    // one frame (a quick click or tap while a frame takes long) read as both, never as neither, as
    // the state at the frame's ends alone would. Every shell's keys and buttons keep them so.
    struct ButtonLatch
    {
        bool Down = false;
        bool Pressed = false;
        bool Released = false;
        void Set(bool down) noexcept
        {
            if (down && !Down)
                Pressed = true;
            else if (!down && Down)
                Released = true;
            Down = down;
        }
        void BeginFrame() noexcept { Pressed = Released = false; }
    };

    enum class MouseStepKind : core::u8
    {
        Move,
        Down,
        Up,
    };

    /// One of the frame's mouse events as a mouse keeps it: a move, or a button going down or up,
    /// where it happened (in the mouse's own coordinates, as X and Y), with the modifiers held and
    /// the window it came from (0 when the source names none).
    struct MouseStep
    {
        MouseStepKind kind = MouseStepKind::Move;
        MouseButton button = MouseButton::Left; // Down and Up
        core::Float2 at{0.0f, 0.0f};
        KeyModifiers modifiers = KeyModifiers::None;
        core::u32 window = 0;
    };

    /// The frame's mouse steps in order, as a device records them. While no button is held, moves
    /// in a row within one window are kept as the last, since hover needs only where the pointer
    /// came to rest; while one is held every move is kept, so a drag or a stroke has all its
    /// points. Where each press and release happened stays exact either way.
    class MouseStepLog
    {
    public:
        void Move(core::Float2 at, core::u32 window, KeyModifiers modifiers)
        {
            if (m_held == 0 && !m_steps.IsEmpty() && m_steps.Back().kind == MouseStepKind::Move && m_steps.Back().window == window)
            {
                m_steps.Back().at = at;
                m_steps.Back().modifiers = modifiers;
                return;
            }
            m_steps.PushBack(MouseStep{MouseStepKind::Move, MouseButton::Left, at, modifiers, window});
        }
        void Button(MouseButton button, bool down, core::Float2 at, core::u32 window, KeyModifiers modifiers)
        {
            const core::u32 bit = 1u << static_cast<core::u32>(button);
            m_held = down ? (m_held | bit) : (m_held & ~bit);
            m_steps.PushBack(MouseStep{down ? MouseStepKind::Down : MouseStepKind::Up, button, at, modifiers, window});
        }
        /// Begins the next frame's steps; the buttons held stay held.
        void Clear() noexcept { m_steps.Clear(); }
        [[nodiscard]] core::Span<const MouseStep> View() const noexcept
        {
            return core::Span<const MouseStep>(m_steps.Data(), m_steps.Size());
        }

    private:
        core::Array<MouseStep> m_steps;
        core::u32 m_held = 0; // the buttons down, by bit
    };

    class IKeyboard
    {
    public:
        virtual ~IKeyboard() = default;

        [[nodiscard]] virtual bool IsKeyDown(KeyCode key) const = 0;     // held
        [[nodiscard]] virtual bool IsKeyPressed(KeyCode key) const = 0;  // went down this frame
        [[nodiscard]] virtual bool IsKeyReleased(KeyCode key) const = 0; // went up this frame
        [[nodiscard]] virtual KeyModifiers Modifiers() const = 0;
    };

    class IMouse
    {
    public:
        virtual ~IMouse() = default;

        [[nodiscard]] virtual core::f32 X() const = 0; // window-space position
        [[nodiscard]] virtual core::f32 Y() const = 0;
        // Desktop-global cursor position in logical screen coordinates (surface/window-independent).
        // Multi-window drag math uses this because per-window-local coords are unreliable while a
        // window follows the cursor or resizes mid-event; global deltas stay valid regardless.
        [[nodiscard]] virtual core::f32 GlobalX() const = 0;
        [[nodiscard]] virtual core::f32 GlobalY() const = 0;
        [[nodiscard]] virtual core::f32 DeltaX() const = 0; // movement this frame
        [[nodiscard]] virtual core::f32 DeltaY() const = 0;
        [[nodiscard]] virtual core::f32 ScrollX() const = 0; // wheel this frame
        [[nodiscard]] virtual core::f32 ScrollY() const = 0;

        [[nodiscard]] virtual bool IsButtonDown(MouseButton button) const = 0;
        [[nodiscard]] virtual bool IsButtonPressed(MouseButton button) const = 0;
        [[nodiscard]] virtual bool IsButtonReleased(MouseButton button) const = 0;
        /// This frame's moves and button changes in order, each where it happened, in the
        /// coordinates X and Y report. The polled position and edges lose both the order and the
        /// place: a click lands where the pointer ended the frame, two clicks in one frame read as
        /// one, a release then a press as a press then a release. A reader that delivers clicks
        /// reads these instead. The span lasts until the next call or the next frame.
        [[nodiscard]] virtual core::Span<const MouseStep> Steps() const = 0;

        [[nodiscard]] virtual bool RelativeMode() const = 0;
        virtual void SetRelativeMode(bool enabled) = 0;
        [[nodiscard]] virtual bool CursorVisible() const = 0;
        virtual void SetCursorVisible(bool visible) = 0;
        virtual void SetCursor(CursorType cursor) = 0;

        // Capture the mouse app-globally so events (move and buttons) keep flowing even when the cursor
        // leaves a window. Required for multi-window drag and resize: without it the OS stops delivering
        // events once the pointer exits the window, so the operation stalls at the window edge and a
        // release outside the window is never seen. Enable at the start of a drag or resize, disable at
        // its end.
        virtual void SetGlobalCapture(bool enabled) = 0;
    };

    class IGamepad
    {
    public:
        virtual ~IGamepad() = default;

        [[nodiscard]] virtual core::i32 Index() const = 0;
        [[nodiscard]] virtual core::StringView Name() const = 0;
        [[nodiscard]] virtual bool Connected() const = 0;

        [[nodiscard]] virtual bool IsButtonDown(GamepadButton button) const = 0;
        [[nodiscard]] virtual bool IsButtonPressed(GamepadButton button) const = 0;
        [[nodiscard]] virtual bool IsButtonReleased(GamepadButton button) const = 0;
        [[nodiscard]] virtual core::f32 Axis(GamepadAxis axis) const = 0; // [-1,1], triggers [0,1]

        // Low/high-frequency motor strengths in [0,1] for durationMs milliseconds.
        virtual void SetRumble(core::f32 lowFreq, core::f32 highFreq, core::u32 durationMs) = 0;
    };

    class ITouch
    {
    public:
        virtual ~ITouch() = default;

        [[nodiscard]] virtual core::i32 TouchCount() const = 0;
        [[nodiscard]] virtual bool GetTouchPoint(core::i32 index, TouchPoint& out) const = 0;
        [[nodiscard]] virtual bool HasTouch() const = 0;
    };

    // Aggregate exposed by IShell::Input(). Devices are owned by the manager.
    class IInputManager
    {
    public:
        virtual ~IInputManager() = default;

        [[nodiscard]] virtual IKeyboard* Keyboard() = 0;
        [[nodiscard]] virtual IMouse* Mouse() = 0;
        [[nodiscard]] virtual ITouch* Touch() = 0;
        [[nodiscard]] virtual core::i32 GamepadCount() const = 0;
        [[nodiscard]] virtual IGamepad* GetGamepad(core::i32 index) = 0;

        // This frame's input events (the event-first source of truth; the device
        // snapshots above are a fold over these). Cleared each frame by Update().
        [[nodiscard]] virtual core::Span<const InputEvent> Events() const = 0;

        // Routing authority: the window under
        // the pointer (mouse routing) and the keyboard/gamepad-focused window. 0 is none.
        [[nodiscard]] virtual core::u32 HoverWindow() const = 0;
        [[nodiscard]] virtual core::u32 FocusedWindow() const = 0;

        // Rolls per-frame state (current becomes previous; clears deltas and events). The
        // shell calls this once per frame before pumping OS events.
        virtual void Update() = 0;
    };
}
