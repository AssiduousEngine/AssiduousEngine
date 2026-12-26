// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Audio named by its content path: a clip's path plays the clip, a cue's resolves one of its
// clips, and a path that names nothing, or content that is neither, plays nothing.

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include <cmath>

import foundation.core;
import foundation.runtime;
import foundation.audio;
import foundation.audio.codec;
import foundation.audio.resource;
import foundation.resource;
import foundation.content;
import foundation.vfs;
import engine.audio;

using namespace foundation::core;
using namespace engine::audio;
using namespace foundation::audio;

TEST_CASE("audio: a path plays the clip or cue it names and nothing else")
{
    RegisterAudioResource();
    const String root(u8"scratch_audio_paths");
    RemoveDirectoryRecursive(root.AsView());
    CreateDirectories(root.AsView());
    {
        foundation::vfs::NativeFileSystem mount(root.AsView(), DefaultAllocator());
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");

        // A tenth of a second of a tone, as cooked: the record, and the wav beside it.
        Array<i16> samples;
        for (u32 frame = 0; frame < 800; ++frame)
            samples.PushBack(static_cast<i16>(0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<f32>(frame) / 8000.0f) * 32000.0f));
        Array<byte> wav;
        REQUIRE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), 1, 8000, wav));
        auto* jump = db.RootGroup()->CreateInstance(u8"jump", AudioClipSource::StaticType());
        REQUIRE(jump != nullptr);
        AudioClipSource clip;
        clip.channels = 1;
        clip.sampleRate = 8000;
        clip.frameCount = 800;
        clip.durationSeconds = 0.1f;
        clip.containerExtension = String(u8"wav");
        REQUIRE(jump->WriteObject(clip).IsOk());
        REQUIRE(jump->WriteData(u8"data", Span<const byte>(wav.Data(), wav.Size())).IsOk());

        auto* chime = db.RootGroup()->CreateInstance(u8"chime", SoundCueSource::StaticType());
        REQUIRE(chime != nullptr);
        SoundCueSource cue;
        cue.variants.PushBack(SoundCueSource::Variant{jump->Id(), 1.0f});
        REQUIRE(chime->WriteObject(cue).IsOk());

        auto* mixer = db.RootGroup()->CreateInstance(u8"mixer", AudioBusLayoutSource::StaticType());
        REQUIRE(mixer != nullptr);
        AudioBusLayoutSource layout;
        REQUIRE(mixer->WriteObject(layout).IsOk());

        AudioClipFactory clips(DefaultAllocator());
        SoundCueFactory cues(DefaultAllocator());
        AudioBusLayoutFactory layouts(DefaultAllocator());
        foundation::resource::ResourceManager manager(DefaultAllocator(), db);
        manager.AddFactory(&clips);
        manager.AddFactory(&cues);
        manager.AddFactory(&layouts);

        foundation::runtime::SubsystemManager ctx(DefaultAllocator());
        AudioEngineSettings settings;
        settings.headless = true;
        settings.dedupeWindowSeconds = 0.0f;
        AudioSubsystem* audio = ctx.AddSubsystem<AudioSubsystem>(settings);
        ctx.Startup();
        AudioEngine& engine = *audio->Engine();

        CHECK(engine.IsValidHandle(audio->PlayOneShotByPath(manager, u8"jump")));
        CHECK(engine.IsValidHandle(audio->PlayCueByPath(manager, u8"chime")));
        CHECK(engine.IsValidHandle(audio->PlayOneShotByPath(manager, u8"chime")));
        CHECK_FALSE(engine.IsValidHandle(audio->PlayOneShotByPath(manager, u8"mixer")));
        CHECK_FALSE(engine.IsValidHandle(audio->PlayOneShotByPath(manager, u8"missing")));
        ctx.Shutdown();
    }
    RemoveDirectoryRecursive(root.AsView());
}
