// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Audio.Engine's entry. Load registers the cooked clip's, cue's and bus layout's types in every host
// (a cook reads them as a player does) and, where the engine offers its service, adds the audio
// managers and scene system to every scene, live ones included, and the audio domain: the
// components' reflection, the `Audio` and `scene.audio` facades and the resources' factories. Every
// host gets the AudioSubsystem, which plays through the active backend, a backend plugin's, loaded
// first (audio depends on the audio.backend slot), and applies the project's bus layout (the
// plugin's settings) when a run starts. What it adds is recorded and taken out when the plugin
// unloads; Unload takes back the subsystem and the script names, which the recording does not hold.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import foundation.resource;
import foundation.scene;
import foundation.audio;
import foundation.audio.resource;
import engine.domain;      // DomainModule
import engine.composition; // EnginePluginServices
import engine.audio;

namespace
{
    const foundation::resource::ResourceModule* const kResources[] = {&foundation::audio::kAudioResourceModule};
    const engine::DomainModule kAudioDomain{
        .id = u8"audio",
        .registerReflection = &engine::audio::RegisterAudioComponentReflection,
        .registerScriptFacade = &engine::audio::RegisterAudioScriptFacade,
        .resources = foundation::core::Span<const foundation::resource::ResourceModule* const>{kResources, 1}};

    template <typename Manager>
    void AddManager(engine::EnginePluginServices& services, foundation::core::StringView id)
    {
        foundation::scene::SceneModuleContributions::Contribution contribution;
        contribution.id = id;
        contribution.install = [](foundation::scene::Scene& scene) { scene.AddSystem<Manager>(); };
        contribution.registerReflection = &engine::audio::RegisterAudioComponentReflection;
        contribution.systemType = foundation::core::TypeOf<Manager>().id;
        services.AddSceneManager(contribution);
    }

    void Load(foundation::runtime::PluginContext& context)
    {
        foundation::audio::RegisterAudioSettingsType();
        context.Types().Register(foundation::audio::AudioSettings::StaticType());
        const foundation::audio::AudioSettings* settings = context.Settings<foundation::audio::AudioSettings>();
        foundation::audio::RegisterAudioResource();
        if (engine::EnginePluginServices* services = context.Find<engine::EnginePluginServices>())
        {
            // The managers AddAudioSceneManagers installs, in its order.
            AddManager<engine::audio::AudioSourceComponentManager>(*services, u8"audio.sources");
            AddManager<engine::audio::AudioListenerComponentManager>(*services, u8"audio.listeners");
            AddManager<engine::audio::AudioReverbZoneComponentManager>(*services, u8"audio.reverb_zones");
            AddManager<engine::audio::AudioSceneSystem>(*services, u8"audio.scene");
            (void)services->AddDomain(kAudioDomain);
        }
        engine::audio::AudioSubsystem* audio = context.Subsystems().AddSubsystem<engine::audio::AudioSubsystem>();
        if (audio != nullptr && settings != nullptr)
        {
            audio->SetDefaultBusLayout(settings->defaultBusLayoutId);
        }
    }

    void Unload(foundation::runtime::PluginContext& context)
    {
        context.Subsystems().RemoveSubsystem<engine::audio::AudioSubsystem>();
        engine::audio::RemoveAudioScriptFacade();
    }
}

PLUGIN_PART(&Load, &Unload)
