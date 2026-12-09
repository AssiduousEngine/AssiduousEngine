// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio - :settings partition.
//
// AudioSettings: the audio plugin's project settings, read from the project's entry for the plugin
// when it loads (PluginContext::Settings) and edited in Project Settings. A project written before
// audio was a plugin kept the bus layout in its own settings; reading one moves it here
// (ProjectSettings, data version 21), which is why this type's namespace and name are its identity
// there too.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module foundation.audio:settings;

import foundation.core;

using namespace foundation::core;

export namespace foundation::audio
{
    class AudioSettings final : public ISerializable
    {
        RTTI_OBJECT(AudioSettings, ISerializable)
    public:
        /// The cooked mixer (an AudioBusLayoutAsset) applied when the game's run starts; nil is
        /// the built-in neutral four buses.
        Guid defaultBusLayoutId;

        void Serialize(ISerializer& ar) override
        {
            ar.Key("defaultBusLayoutId");
            ar.GuidValue(defaultBusLayoutId);
        }
    };

    /// Registers AudioSettings' type (its reflection, which Project Settings shows). Defined in
    /// AudioEngineImpl.cpp.
    void RegisterAudioSettingsType();
}
