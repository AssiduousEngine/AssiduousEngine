// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor App - :about_box partition
//
// Help > About: the engine's name and this build's identity (the version with its label, the build
// number CI stamped or "local build", the git stamp), what it runs on (its configuration, the
// graphics API and the adapter), and a Copy Version button beside OK that hands the same text to the
// caller to put on the clipboard, so a report names the exact build and where it ran.

module;
#include "Core/Prelude.h"

export module editor.app:about_box;

import foundation.core;
import foundation.gui;
import engine.project; // kEngineProductName

using namespace foundation::core;

export namespace editor::app
{
    /// What the editor runs on, "Debug, Vulkan, NVIDIA GeForce RTX 2060": the configuration, the
    /// graphics API and the adapter, each left out when empty. The status bar shows it too.
    [[nodiscard]] inline String BuildLine(StringView configuration, StringView api, StringView adapter)
    {
        String line;
        const StringView parts[] = {configuration, api, adapter};
        for (const StringView part : parts)
        {
            if (part.IsEmpty())
                continue;
            if (!line.IsEmpty())
                line.Append(u8", ");
            line.Append(part);
        }
        return line;
    }

    /// The About box's text and what Copy Version copies: the engine's name and `identity`, and
    /// `build` (BuildLine) on a line of its own when there is one.
    [[nodiscard]] inline String AboutLine(StringView identity, StringView build = {})
    {
        return build.IsEmpty() ? Format(u8"{} {}", engine::project::kEngineProductName, identity)
                               : Format(u8"{} {}\n{}", engine::project::kEngineProductName, identity, build);
    }

    /// The About box over `identity` (engine::project::BuildIdentity) and `build` (BuildLine): OK,
    /// and Copy Version, which calls `copy` with the text before the box closes.
    [[nodiscard]] inline RefPtr<foundation::gui::MessageBox> MakeAboutBox(IAllocator& allocator, StringView identity,
                                                                          StringView build,
                                                                          Function<void(StringView)> copy)
    {
        RefPtr<foundation::gui::MessageBox> about = MakeRef<foundation::gui::MessageBox>(allocator);
        const String line = AboutLine(identity, build);
        about->Configure(Format(u8"About {}", engine::project::kEngineProductName).AsView(), line.AsView(),
                         foundation::gui::MessageBox::Buttons::Ok);
        (void)about->AddButton(u8"Copy Version", u8"copy");
        foundation::gui::MessageBox* box = about.Get(); // the listener is the box's own
        (void)about->AddEventListener(foundation::gui::EventType::Changed,
                                      [box, copy = Move(copy), line](const foundation::gui::Event&)
                                      {
                                          if (copy && box->GetResultName() == StringView(u8"copy"))
                                              copy(line.AsView());
                                      });
        return about;
    }
}
