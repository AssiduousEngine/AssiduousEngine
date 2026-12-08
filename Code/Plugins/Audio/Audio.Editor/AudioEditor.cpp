// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Audio.Editor's entry. Load adds the audio pages (the clip's audition page, the sound cue, the bus
// layout), the sound file import preview, the clip thumbnails and the Game audio preference to the
// editor; Unload takes each back.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import editor.core;
import editor.app;
import editor.audio;

namespace
{
    editor::AudioEditorRegistration g_added; // what Load added, while loaded

    void Load(foundation::runtime::PluginContext& context)
    {
        editor::RegisterGameAudioEditorSettingsTypes();
        editor::EditorContext* editor = context.Find<editor::EditorContext>();
        editor::app::AssetPageServicesSource* services = context.Find<editor::app::AssetPageServicesSource>();
        if (editor == nullptr || services == nullptr)
        {
            return;
        }
        g_added = editor::RegisterAudioClipEditor(*editor, *services);
    }

    void Unload(foundation::runtime::PluginContext& context)
    {
        if (editor::EditorContext* editor = context.Find<editor::EditorContext>())
        {
            editor::UnregisterAudioClipEditor(*editor, g_added);
        }
        g_added = editor::AudioEditorRegistration{};
    }
}

PLUGIN_PART(&Load, &Unload)
