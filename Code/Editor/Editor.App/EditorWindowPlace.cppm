// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor App - :window_place partition
//
// The editor's main window between runs: put where the user left it, or on a first run most of
// the primary screen, centred and maximized; watched while the editor runs, and remembered when it
// closes.

module;
#include "Core/Prelude.h"

export module editor.app:window_place;

import foundation.core;
import foundation.shell;
import foundation.settings;
import editor.core; // EditorWindowSettings

using namespace foundation::core;

export namespace editor::app
{
    class EditorWindowPlace
    {
    public:
        // The window's size where no screen is known.
        static constexpr u32 kFallbackWidth = 1600;
        static constexpr u32 kFallbackHeight = 900;

        /// Where the window goes this run: the remembered place brought onto the screens there
        /// are, or a first run's.
        [[nodiscard]] static foundation::shell::WindowPlacement Initial(const foundation::settings::Settings& store,
                                                                       Span<const foundation::shell::Screen> screens)
        {
            using foundation::shell::WindowPlacement;
            const editor::EditorWindowSettings* saved = store.Find<editor::EditorWindowSettings>();
            if (saved == nullptr || saved->width == 0 || saved->height == 0)
                return WindowPlacement::FirstRun(screens, kFallbackWidth, kFallbackHeight);
            WindowPlacement place;
            place.x = saved->x;
            place.y = saved->y;
            place.width = saved->width;
            place.height = saved->height;
            place.positioned = saved->positioned;
            place.maximized = saved->maximized;
            if (!saved->positioned)
                return place; // no place to bring back: the size, the maximize, and the system's choice of where
            return WindowPlacement::OntoScreens(place, screens);
        }

        /// Puts `window` at `place` (still hidden, so it shows there): its size, its position where
        /// the application places windows (`placesWindows`), and maximized when it was.
        void Apply(foundation::shell::IWindow& window, const foundation::shell::WindowPlacement& place, bool placesWindows)
        {
            window.SetSize(place.width, place.height);
            if (place.positioned && placesWindows)
                window.SetPosition(place.x, place.y);
            if (place.maximized)
                window.Maximize();
            m_place = place;
            m_place.positioned = place.positioned && placesWindows;
            m_applied = true;
        }

        /// Once a frame: the window's size and place while it is neither maximized nor minimized
        /// (what it returns to), and whether it is maximized while it is not minimized. Nothing
        /// before Apply: a window the editor did not place is not its to remember.
        void Observe(const foundation::shell::IWindow* window, bool placesWindows)
        {
            if (!m_applied || window == nullptr || window->IsMinimized())
                return;
            m_place.maximized = window->IsMaximized();
            if (m_place.maximized)
                return;
            m_place.width = window->Width();
            m_place.height = window->Height();
            m_place.positioned = placesWindows;
            if (placesWindows)
            {
                m_place.x = window->X();
                m_place.y = window->Y();
            }
        }

        /// Writes what Observe saw into `store`; false when there was nothing to write or the
        /// store already holds it.
        [[nodiscard]] bool Remember(foundation::settings::Settings& store) const
        {
            if (!m_applied || m_place.width == 0 || m_place.height == 0)
                return false;
            const editor::EditorWindowSettings* current = store.Find<editor::EditorWindowSettings>();
            if (current != nullptr && current->x == m_place.x && current->y == m_place.y &&
                current->width == m_place.width && current->height == m_place.height &&
                current->positioned == m_place.positioned && current->maximized == m_place.maximized)
                return false;
            editor::EditorWindowSettings& section = store.Section<editor::EditorWindowSettings>();
            section.x = m_place.x;
            section.y = m_place.y;
            section.width = m_place.width;
            section.height = m_place.height;
            section.positioned = m_place.positioned;
            section.maximized = m_place.maximized;
            return true;
        }

    private:
        foundation::shell::WindowPlacement m_place;
        bool m_applied = false;
    };
}
