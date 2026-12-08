// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Run audio: the subsystem groups what one running game plays by its run.
// A run's scenes nest under the run's group and its script music plays into it; ending the run
// fades all of it out and leaves other runs and the editor alone; only the focused run is heard
// unless every run is; the host's pause freezes the run.

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include <cmath>

import foundation.core;
import foundation.runtime;
import foundation.scene;
import foundation.run;
import foundation.audio;
import foundation.audio.resource; // a cooked bus layout (the project's mix)
import foundation.settings;       // the user's settings (their saved volumes)
import foundation.resource;
import foundation.content;
import foundation.vfs;
import engine.audio;
import engine.project; // ProjectSettings (a version 20 project's bus layout)
import foundation.xml;
import foundation.xml.serialization;

using namespace foundation::core;
using namespace engine::audio;
using namespace foundation::audio;
namespace scene = foundation::scene;

namespace
{
    // A run of its own (an ApplicationRun is the real one).
    struct TestRun final : foundation::run::RunBase
    {
        TestRun() : RunBase(DefaultAllocator(), u8"test") {}
    };
    [[nodiscard]] RefPtr<AudioClip> Tone(f32 seconds, u32 sampleRate)
    {
        Array<i16> samples;
        const usize frames = static_cast<usize>(seconds * static_cast<f32>(sampleRate));
        for (usize i = 0; i < frames; ++i)
        {
            const f32 t = static_cast<f32>(i) / static_cast<f32>(sampleRate);
            samples.PushBack(static_cast<i16>(std::sin(6.2831853f * 440.0f * t) * 16000.0f));
        }
        Array<byte> wav;
        REQUIRE(EncodeWavFromPcm16(Span<const i16>(samples.Data(), samples.Size()), 1, sampleRate, wav));
        RefPtr<AudioClip> clip = MakeRef<AudioClip>(DefaultAllocator());
        AudioClipMetadata metadata;
        REQUIRE(ProbeAudioClipMetadata(Span<const byte>(wav.Data(), wav.Size()), metadata));
        clip->channels = metadata.channels;
        clip->sampleRate = metadata.sampleRate;
        clip->frameCount = metadata.frameCount;
        clip->durationSeconds = metadata.durationSeconds;
        clip->encodedData = wav;
        return clip;
    }

    [[nodiscard]] AudioEngineSettings Headless()
    {
        AudioEngineSettings settings;
        settings.headless = true;
        settings.dedupeWindowSeconds = 0.0f;
        return settings;
    }

    // A scene of `run` with one looping autoplay source, wired to the subsystem as the scene
    // subsystem would (SystemsReady).
    struct RunScene
    {
        scene::Scene scene{DefaultAllocator(), u8"run-scene"};
        scene::EntityHandle source;

        RunScene(AudioSubsystem& audio, foundation::run::IRun* run, const RefPtr<AudioClip>& clip)
        {
            RegisterAudioComponentReflection();
            scene.SetRun(run);
            scene.AddSystem<AudioSourceComponentManager>();
            scene.AddSystem<AudioListenerComponentManager>();
            scene.AddSystem<AudioReverbZoneComponentManager>();
            scene.AddSystem<AudioSceneSystem>();
            audio.OnSystemsReady(scene);
            source = scene.CreateEntity(u8"source");
            AudioSourceComponent& c = scene.GetSystem<AudioSourceComponentManager>()->Add(source);
            c.clip = clip;
            c.autoPlay = true;
            c.loop = true;
            scene.Start();
            scene.SetSimulationEnabled(true);
        }
        [[nodiscard]] VoiceHandle Voice()
        {
            return scene.GetSystem<AudioSourceComponentManager>()->Get(source)->voice;
        }
    };
}

TEST_CASE("run audio: a run's stop fades out its scenes and its music, not another run's")
{
    foundation::run::RunRegistry runs(DefaultAllocator()); // the host's runs
    TestRun runA, runB; // two games
    runs.Add(runA);
    runs.Add(runB);
    runA.Start();
    runB.Start();
    foundation::runtime::SubsystemManager ctx(DefaultAllocator());
    AudioSubsystem* audio = ctx.AddSubsystem<AudioSubsystem>(Headless());
    ctx.SetRunManager(&runs);
    ctx.Startup();
    AudioEngine& engine = *audio->Engine();

    CHECK(audio->RunGroupFor(nullptr) == 0u); // outside every run
    const u64 groupA = audio->RunGroupFor(&runA);
    REQUIRE(groupA != 0u);
    CHECK(audio->RunGroupFor(&runA) == groupA); // one group per run

    RunScene sceneA(*audio, &runA, Tone(2.0f, 8000));
    RunScene sceneB(*audio, &runB, Tone(2.0f, 4000));
    const VoiceHandle musicA = audio->PlayMusic(Tone(2.0f, 16000), 0.0f, 1.0f, groupA);
    const VoiceHandle musicB = audio->PlayMusic(Tone(2.0f, 12000), 0.0f, 1.0f, audio->RunGroupFor(&runB));
    const VoiceHandle editorShot = audio->PlayOneShot(Tone(2.0f, 6000)); // the editor's own
    REQUIRE(sceneA.Voice().IsValid());
    REQUIRE(sceneB.Voice().IsValid());
    REQUIRE(musicA.IsValid());
    REQUIRE(musicB.IsValid());
    const VoiceHandle sourceA = sceneA.Voice();

    runA.Stop(); // the Game tab's Stop: no call to the audio, the run's lifecycle reaches it
    for (int i = 0; i < 4; ++i)
    {
        audio->Update(0.1f);
    }
    CHECK_FALSE(engine.IsValidHandle(musicA));  // the music stopped with its run
    CHECK_FALSE(engine.IsValidHandle(sourceA)); // and the run's scene sources
    CHECK(audio->FindRunGroup(&runA) == 0u);    // the run is gone (its group freed)
    CHECK(engine.IsPlaying(musicB));            // another run plays on
    CHECK(engine.IsPlaying(sceneB.Voice()));
    CHECK(engine.IsPlaying(editorShot));        // and the editor

    sceneA.scene.Stop();
    sceneB.scene.Stop();
    ctx.Shutdown();
}

TEST_CASE("run audio: only the focused run is heard, unless every run is; pause freezes a run")
{
    foundation::run::RunRegistry runs(DefaultAllocator());
    TestRun runA, runB, runC;
    runs.Add(runA);
    runs.Add(runB);
    runs.Add(runC);
    runA.Start();
    foundation::runtime::SubsystemManager ctx(DefaultAllocator());
    AudioSubsystem* audio = ctx.AddSubsystem<AudioSubsystem>(Headless());
    ctx.SetRunManager(&runs);
    ctx.Startup();
    AudioEngine& engine = *audio->Engine();
    const u64 a = audio->RunGroupFor(&runA);
    const u64 b = audio->RunGroupFor(&runB);

    // No focus yet: every run is heard (the player's one run never needs one).
    CHECK_FALSE(engine.IsRunGroupMuted(a));
    CHECK_FALSE(engine.IsRunGroupMuted(b));

    runs.SetFocused(&runA); // clicking into a Game tab
    CHECK_FALSE(engine.IsRunGroupMuted(a));
    CHECK(engine.IsRunGroupMuted(b)); // runs on, muted
    CHECK(audio->IsRunAudible(nullptr)); // the editor's own sounds are always heard
    const u64 c = audio->RunGroupFor(&runC);
    CHECK(engine.IsRunGroupMuted(c)); // a new run while another is focused starts muted

    runs.SetFocused(&runB);
    CHECK(engine.IsRunGroupMuted(a));
    CHECK_FALSE(engine.IsRunGroupMuted(b));

    audio->SetHearAllRuns(true); // the editor setting: all instances
    CHECK_FALSE(engine.IsRunGroupMuted(a));
    CHECK_FALSE(engine.IsRunGroupMuted(b));
    CHECK_FALSE(engine.IsRunGroupMuted(c));
    audio->SetHearAllRuns(false);

    runB.Dispose(); // the focused run goes (a tab closed, no stop first): no focus, every remaining run heard
    CHECK(runs.Focused() == nullptr);
    CHECK_FALSE(engine.IsRunGroupMuted(a));
    CHECK(audio->FindRunGroup(&runB) == 0u); // its group went with it

    runA.SetPaused(true); // the toolbar's pause, a debugger break
    CHECK(engine.IsRunGroupPaused(a));
    runA.SetPaused(false);
    CHECK_FALSE(engine.IsRunGroupPaused(a));
    ctx.Shutdown();
}

TEST_CASE("run audio: a subsystem made after the runs catches up on the focus and a paused run")
{
    foundation::run::RunRegistry runs(DefaultAllocator());
    TestRun runA, runB;
    runs.Add(runA);
    runs.Add(runB);
    runB.Start();
    runB.SetPaused(true);
    runs.SetFocused(&runA); // before any audio exists (a plugin's subsystem arriving late)
    foundation::runtime::SubsystemManager ctx(DefaultAllocator());
    AudioSubsystem* audio = ctx.AddSubsystem<AudioSubsystem>(Headless());
    ctx.SetRunManager(&runs);
    ctx.Startup();
    AudioEngine& engine = *audio->Engine();
    const u64 b = audio->RunGroupFor(&runB);
    CHECK(engine.IsRunGroupMuted(b));  // not the focused run
    CHECK(engine.IsRunGroupPaused(b)); // its run is paused
    CHECK_FALSE(engine.IsRunGroupMuted(audio->RunGroupFor(&runA)));
    ctx.Shutdown();
    runs.SetFocused(nullptr); // the audio stopped listening at its shutdown: nothing reaches it
}

TEST_CASE("run audio: the app in the background is silent, and its sound comes back with it")
{
    foundation::runtime::SubsystemManager ctx(DefaultAllocator());
    AudioSubsystem* audio = ctx.AddSubsystem<AudioSubsystem>(Headless());
    ctx.Startup();
    AudioEngine& engine = *audio->Engine();
    CHECK_FALSE(engine.IsSuspended());
    ctx.EnterBackground();
    CHECK(engine.IsSuspended());
    ctx.EnterForeground();
    CHECK_FALSE(engine.IsSuspended());
    ctx.Shutdown();
}

// The project's mix: when the game's run starts, the subsystem applies the project's bus layout
// through the application's resources, then the user's saved volumes on top; at shutdown it puts
// the volumes back into the user's settings, for the application to write.
TEST_CASE("run audio: a run starting applies the project's bus layout, then the user's volumes, which shutdown keeps")
{
    foundation::audio::RegisterAudioResource();
    foundation::vfs::NativeFileSystem mount(u8"scratch_run_audio_mix", DefaultAllocator());
    foundation::content::ContentDatabase db(DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
    auto* instance = db.RootGroup()->CreateInstance(u8"mixer", AudioBusLayoutSource::StaticType());
    {
        AudioBusLayoutSource source;
        source.layout.buses[static_cast<usize>(AudioBus::Music)].volume = 0.5f;
        source.layout.buses[static_cast<usize>(AudioBus::UI)].volume = 0.25f;
        AudioBusEffectDesc lowpass;
        lowpass.kind = AudioBusEffectKind::Lowpass;
        lowpass.frequencyHz = 2000.0f;
        source.layout.buses[static_cast<usize>(AudioBus::Effects)].effects.PushBack(lowpass);
        REQUIRE(instance->WriteObject(source).IsOk());
    }
    AudioBusLayoutFactory factory(DefaultAllocator());
    foundation::resource::ResourceManager manager(DefaultAllocator(), db);
    manager.AddFactory(&factory);

    foundation::settings::Settings user(DefaultAllocator());
    RegisterAudioSettingsTypes();
    user.Section<AudioUserSettings>().volumes[static_cast<usize>(AudioBus::UI)] = 0.75f; // the user's slider

    foundation::run::RunRegistry runs(DefaultAllocator());
    TestRun run;
    runs.Add(run);
    foundation::runtime::SubsystemManager ctx(DefaultAllocator());
    foundation::resource::ApplicationResources resources;
    resources.current = [&manager]() { return &manager; };
    foundation::settings::ApplicationUserSettings userService{&user};
    ctx.RegisterService(resources);
    ctx.RegisterService(userService);
    AudioSubsystem* audio = ctx.AddSubsystem<AudioSubsystem>(Headless());
    ctx.SetRunManager(&runs);
    ctx.Startup();
    audio->SetDefaultBusLayout(instance->Id());
    AudioEngine& engine = *audio->Engine();
    CHECK(engine.BusEffectCount(AudioBus::Effects) == 0u); // nothing applied yet

    run.Start();
    CHECK(engine.BusEffectCount(AudioBus::Effects) == 1u);           // the layout
    CHECK(engine.BusVolume(AudioBus::UI) == doctest::Approx(0.75f)); // the user's slider, over the layout's 0.25

    engine.SetBusVolume(AudioBus::Effects, 0.4f); // a script's options menu
    ctx.Shutdown();
    const AudioUserSettings* kept = user.Find<AudioUserSettings>();
    REQUIRE(kept != nullptr);
    CHECK(kept->volumes[static_cast<usize>(AudioBus::Effects)] == doctest::Approx(0.4f));
    CHECK(kept->volumes[static_cast<usize>(AudioBus::UI)] == doctest::Approx(0.75f));
}

// A project written before audio was a plugin kept its bus layout in its own settings: reading it
// enables audio and its backend and moves the layout into audio's settings, which the plugin reads.
TEST_CASE("run audio: a version 20 project's bus layout becomes the audio plugin's setting")
{
    Guid layout;
    REQUIRE(Guid::TryParse(u8"6ba7b811-9dad-11d1-80b4-00c04fd430c8", layout));
    const String text = Format(
        u8"<root>\n"
        u8"<array name=\"dataVersions\" count=\"1\"><u64 name=\"type\">{}</u64><u32 name=\"version\">20</u32></array>\n"
        u8"<string name=\"name\">Old</string>\n"
        u8"<string name=\"engineVersion\">0.1.0</string>\n"
        u8"<string name=\"defaultSceneId\">00000000-0000-0000-0000-000000000000</string>\n"
        u8"<string name=\"defaultScene\"/>\n"
        u8"<string name=\"runBehavior\"/>\n"
        u8"<string name=\"defaultInputMapId\">00000000-0000-0000-0000-000000000000</string>\n"
        u8"<string name=\"defaultBusLayoutId\">6ba7b811-9dad-11d1-80b4-00c04fd430c8</string>\n"
        u8"<string name=\"runBehaviorId\">00000000-0000-0000-0000-000000000000</string>\n"
        u8"<string name=\"defaultUiFontId\">00000000-0000-0000-0000-000000000000</string>\n"
        u8"</root>\n",
        engine::project::ProjectSettings::StaticType().id);
    foundation::xml::XmlDocument document(DefaultAllocator());
    REQUIRE(document.Parse(text.AsView()) == foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(document);
    engine::project::ProjectSettings settings;
    BeginVersionedPayload(reader, engine::project::ProjectSettings::StaticType());
    settings.Serialize(reader);
    EndVersionedPayload(reader);
    REQUIRE(reader.IsOk());

    const foundation::runtime::EnabledPlugin* audio = settings.FindPlugin(u8"audio");
    REQUIRE(audio != nullptr);
    CHECK(settings.FindPlugin(u8"audio_miniaudio") != nullptr);
    foundation::audio::RegisterAudioSettingsType();
    foundation::audio::AudioSettings read;
    REQUIRE(foundation::runtime::ReadPluginSettings(Span<const u8>(audio->settings.Data(), audio->settings.Size()), read,
                                                    DefaultAllocator())
                .IsOk());
    CHECK(read.defaultBusLayoutId == layout);
    CHECK(foundation::core::ComputeTypeId("rtti::audio", "AudioSettings") == foundation::audio::AudioSettings::StaticType().id);
}
