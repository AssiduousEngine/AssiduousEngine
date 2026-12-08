// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Miniaudio - `foundation.audio.miniaudio`: the miniaudio backend, registered
// with AudioBackends by whoever plays through it (its plugin's part as a host loads it, or a test).

module;
#include "Core/Prelude.h"

export module foundation.audio.miniaudio;

import foundation.core;
import foundation.audio.backend;

using namespace foundation::core;

export namespace foundation::audio
{
    inline constexpr StringView kMiniaudioBackendId = u8"miniaudio";

    /// Registers the miniaudio backend (replacing one of its id) and makes it the active one.
    void RegisterMiniaudioAudioBackend(IAllocator& allocator);
    /// Takes it out of the registry; false when it was not there.
    bool UnregisterMiniaudioAudioBackend();
}
