// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// AudioMiniaudio.Engine's entry. Load registers the miniaudio backend in every host and makes it the
// active one, before the audio plugin's subsystem opens its output (audio depends on the
// audio.backend slot, so this loads first); Unload takes it out again, as its code goes with the
// plugin.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import foundation.audio.miniaudio;

namespace
{
    void Load(foundation::runtime::PluginContext& context)
    {
        foundation::audio::RegisterMiniaudioAudioBackend(context.Allocator());
    }

    void Unload(foundation::runtime::PluginContext&)
    {
        (void)foundation::audio::UnregisterMiniaudioAudioBackend();
    }
}

PLUGIN_PART(&Load, &Unload)
