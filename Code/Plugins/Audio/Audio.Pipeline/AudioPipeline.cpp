// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Audio.Pipeline's entry. Load registers the audio assets' and the cooked records' types, and, where
// the host offers its pipeline services, adds the clip, sound cue and bus layout builders, the
// sound file importer and File > New's creators; the services record each and take them out when
// the plugin unloads.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import foundation.audio.resource;
import pipeline.core;
import pipeline.importer; // PipelinePluginServices
import audio.pipeline;

namespace
{
    void Load(foundation::runtime::PluginContext& context)
    {
        pipeline::RegisterAudioAssets();
        foundation::audio::RegisterAudioResource();
        pipeline::PipelinePluginServices* services = context.Find<pipeline::PipelinePluginServices>();
        if (services == nullptr)
        {
            return;
        }
        (void)services->AddBuilder(foundation::core::MakeUnique<pipeline::AudioClipAssetBuilder>(context.Allocator()));
        (void)services->AddBuilder(foundation::core::MakeUnique<pipeline::AudioBusLayoutAssetBuilder>(context.Allocator()));
        (void)services->AddBuilder(foundation::core::MakeUnique<pipeline::SoundCueAssetBuilder>(context.Allocator()));
        (void)services->AddImporter(foundation::core::MakeUnique<pipeline::AudioFileImporter>(context.Allocator()));
        pipeline::AddAudioCreators(*services);
    }

    void Unload(foundation::runtime::PluginContext&) {}
}

PLUGIN_PART(&Load, &Unload)
