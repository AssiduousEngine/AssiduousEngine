# Audio as plugins

> APPROVED 2026-12-08 (user). Nothing here is built. Read on branch `audio-plugin` at `6c06d9de3` (cut from
> `physics-plugin`, whose slot dependencies, `kFormerlyBuiltIn` migration and slim native player
> it uses). Audio leaves the engine as a backend-neutral `audio` plugin and one backend plugin per
> audio library, miniaudio first, so a project can later try another library. This reverses the
> 2026-11-26 ruling that audio stays in the engine ([systems-as-plugins.md](systems-as-plugins.md),
> Decided 1); the user reopened it on 2026-12-08, as physics was reopened
> ([physics-as-plugins.md](physics-as-plugins.md)).

## Goal

1. A project that has no audio carries none: no audio components in the add menu, no audio import,
   no `Audio` or `scene.audio` in scripts, no miniaudio in a player built for the project.
2. Audio is not tied to one library. A project's audio backend is a plugin it enables, and
   switching it changes no scene, prefab, sequence or source asset.
3. Nothing a project made is lost while audio is off, and it all works again when audio is enabled.

What does not change: official plugins are compiled into the export templates and stay dormant
unless a project enables them ([plugins.md](plugins.md), Decided 2). A template player keeps
miniaudio; only a native export's player gets smaller.

## Given by the user (2026-12-08)

1. Audio moves to plugins on its own branch, like physics, for experimenting with other backends.
2. With audio off, audio assets do not work in the editor either, as with every other plugin: the
   stock editor links every official plugin but loads only those the project enables
   (`LoadProjectPlugins`, `Engine.Project/ProjectModule.cppm:911`). Checked.
3. The branch is cut from `physics-plugin`.

## Where audio is wired in today (checked)

**Modules.** `Foundation/Audio` (`AudioEngine`, 443 lines of interface over a 3,152-line
implementation, plus `AudioClip`, `SoundCue`, `AudioReverb`), `Foundation/Audio.Resource` (clip,
cue and bus layout records and factories), `Engine/Engine.Audio` (components, `AudioSceneSystem`,
`AudioSubsystem`, the facades, the sound sequence track), `Pipeline/Audio.Pipeline` (assets, cook,
importer, creators), `Editor/Editor.Audio` (clip, cue and bus layout pages, audition, import
preview, waveform thumbnails). About 10,500 lines. miniaudio (with stb_vorbis) is vendored under
`ThirdParty/miniaudio` and linked only by `Foundation/Audio`.

**Core that names audio:**
- `Engine.Composition/CompositionImpl.cpp:61` lists `AudioDomain()`; the domain installs scene
  managers, registers reflection, the `Audio` facade and `kAudioResourceModule`
  (`AudioSubsystemImpl.cpp:356`).
- `Engine.DefaultApp`: adds `AudioSubsystem` (`DefaultApplicationImpl.cpp:240`), with `Audio()`
  and an uncalled `SetAudioEngineSettings` (`DefaultApplication.cppm:119`, `:133`).
- `Engine.Player/PlayerApplication.h`: applies the project's bus layout (`:322-332`), applies and
  saves the user's volumes (`AudioUserSettings`, `:344-349`, `:511-514`), registers their type
  (`:441`). Both already null-check the subsystem. `PlayerMain.cpp` and `WebMain.cpp` import the
  audio modules and use nothing.
- `Engine.Project`: `ProjectSettings::defaultBusLayoutId` (`ProjectModule.cppm:175`), shown under
  Audio in Project Settings (`ProjectSettingsImpl.cpp:76`).
- `Editor.Play/GamePage`: run focus, mute and "hear all runs" through the subsystem
  (`GamePageImpl.cpp:219`, `:690-699`), the bus layout (`:1103-1116`), and the "Game audio" editor
  preference (`GameAudioEditorSettings`, `GamePage.cppm:95-113`).
- `Editor.Mcp/ProjectHealth.cppm:114`: the empty sound cue audit names `SoundCueAsset`.
- `Pipeline.Registration`, `Tools.Editor/Main.cpp`: registration and the editor pages.
- Tests: `Integration.ScriptFacades`, `Integration.Mcp`, `Engine.Behavior.Tests`,
  `Engine.Composition.Tests`; the `AudioPlayground` sample.

**Plugins that name audio:** Dialogue calls `AudioFacade` directly for voice lines and sound steps
(`Dialogue.Engine/DialogueRun.cpp:364-376`, `:593`) and links `Engine::Audio`; its manifest
declares no dependency.

**Already fine without audio.** A scene or prefab keeps the records of a component whose plugin is
not loaded and reads them when it loads (`SceneResource.cppm:820`, `63330b178`). The editor's audio
pages and the player's audio steps null-check the subsystem. The run work settled per-run audio:
each run has its own music slot and voice groups, and only the focused run is heard unless "hear
all runs" is on (`AudioSubsystem.cppm:939`, `:978`). None of that touches miniaudio:
`Engine.Audio` has no `ma_` code.

**Not fine without audio:** a sequence with a sound track does not load at all. An unknown track
kind fails the whole payload (`Foundation/Sequence/SequenceImpl.cpp:490-499`), and
`SoundSequenceTrack` is registered by audio.

### How tied to miniaudio it is

- **The interface is miniaudio-free, the design is not.** No `ma_` type appears in
  `AudioEngine.cppm`, but its own comment says there is no abstraction layer, and the class is
  engine policy written directly over miniaudio objects in one implementation file.
- **Policy the engine owns, written over `ma_sound`:** the voice pool with generation handles,
  priority stealing, the dying list, the dedupe window, volume and pitch easing, the bus tree with
  named custom buses, the per-run and per-scene groups with their mute ramps, the music cross-fade
  slot per run.
- **Semantics taken from miniaudio:** the attenuation models map one to one onto
  `ma_attenuation_model`; cones, doppler, rolloff and "closest enabled listener" are
  `ma_spatializer` and `ma_engine_listener`; the bus tree is a graph of `ma_sound_group`s with
  effect chains spliced between a group and its parent.
- **Effects:** low-pass, high-pass and delay are miniaudio nodes; the reverb (Freeverb,
  `AudioReverb.cppm`) is the engine's own DSP, wrapped in a custom miniaudio node. The distance
  low-pass is a node per voice, and the reverb send a splitter per voice.
- **Decoding:** the cook keeps the original container (wav, ogg, mp3, flac); force-mono, trim and
  normalize decode, process and write WAV. At runtime the engine decodes through `ma_decoder` on
  first play, or streams through miniaudio's resource manager over a VFS bridge. The cook, the
  import preview, the audition and the waveform thumbnails decode through the same miniaudio code
  (`ProbeAudioClipMetadata`, `DecodeAudioClipToPcm16`, `EncodeWavFromPcm16`,
  `BuildWaveformPeaks`).

## Design

### 1. A sequence keeps a track it cannot make

As a scene keeps an unknown component's record, a sequence keeps an unknown track's record verbatim
and writes it back on save, reading it once its plugin loads. Each track is written as one
length-prefixed object so it can be skipped; a data version bump on the sequence payload. A kept
track plays nothing and shows in the sequence panel as "(plugin not loaded)". This is general: any
plugin's track kind benefits.

### 2. Decoding leaves the backend

Decoding is needed with no device: by the cook, the import preview, the waveform and every backend.
It becomes the engine's, not a backend's.

- **`foundation.audio.codec`** (an engine library) holds probe, decode to PCM (whole or in chunks),
  WAV encode and waveform peaks, over the four containers the cook keeps today. It is built over
  miniaudio's decoders only (`MA_NO_DEVICE_IO`, `MA_NO_ENGINE`, `MA_NO_RESOURCE_MANAGER`), compiled
  with `MA_API static` so its copy is private to that library and cannot clash with a backend's
  own. No new third-party code; the licence and notice stay miniaudio's.
- **What a backend is given:** a clip's decoded PCM (decoded once, shared by its voices, as today),
  or for a streamed clip a PCM reader it pulls from on its own thread. The engine decodes in both
  cases, so every backend hears the same samples and supports the same containers.
- **Streams (decided 2026-12-08).** A stream voice's reader is a ring of decoded frames, one
  writer and one reader, without locks, holding about a second ahead. The audio update submits a
  job to fill it on the global job system: a worker decodes ahead on the desktop, while on the web
  (no workers) and with no job system (tools, tests) the update runs the fill itself. At most one
  fill job per stream is in flight, and a stream outlives its job. miniaudio's own paging (its
  resource manager over the VFS bridge) goes.
- A backend that decodes better itself (an FMOD-like library with its own formats) is a later
  question (Open 2); nothing here prevents adding it with a cook hook and the backend id in the
  cook key, as physics' shape cache does.

### 3. The backend interface

The present `AudioEngine` splits in two: the policy above stays one class and is the `audio`
plugin's; what it asks of a library becomes an interface.

```cpp
class IAudioBackend
{
public:
    virtual StringView Id() const = 0;                     // "miniaudio"
    virtual AudioFeatures Features() const = 0;
    // The output: a device, or none (headless: the mix is pulled by Update, as the null fallback is).
    virtual UniquePtr<IAudioOutput> CreateOutput(const AudioOutputSettings&, IAllocator&) = 0;
};

class IAudioOutput
{
public:
    // A submix: groups nest; a voice plays into one. Gain, mute and pause per group.
    virtual GroupHandle CreateGroup(GroupHandle parent) = 0;
    // A voice over decoded PCM or a PCM reader (Design 2), into a group, with its spatial state.
    virtual VoiceHandle CreateVoice(const VoiceDesc&, GroupHandle) = 0;
    // An effect on a group's way to its parent: low-pass, high-pass, delay, or engine DSP (the reverb).
    virtual EffectHandle InsertEffect(GroupHandle, const EffectDesc&) = 0;
    virtual void SetListener(u32 index, const ListenerPose&) = 0;
    // ... drawn from AudioEngineImpl's present miniaudio calls, then trimmed against a second
    // library's API before it is fixed (Open 1).
};
```

- **Policy stays above.** The pool, stealing, dedupe, easing, the bus tree and its reconcile, the
  run and scene groups, mute ramps, music cross-fades and focus are the engine's and run the same on
  every backend. The interface carries no notion of runs, scenes, buses by name or music.
- **Engine DSP.** The reverb is the engine's Freeverb. A backend that can host an engine DSP stage
  on a group (miniaudio's custom node) runs it there; that is a feature (below).
- **Features.** `AudioFeatures` says what the backend has: nested groups, per-voice filters,
  doppler, cones, the attenuation models, engine DSP stages, listener count, streaming voices,
  voice limit. The engine asks it, never a backend's id. What the backend lacks is reported in the
  log and the inspector (a reverb zone on a backend without DSP stages), as physics reports a
  component its backend cannot run, never silently dropped. Where the engine can make up a lack
  itself (computing group gains into each voice on a backend without nested groups) it does, and
  says so once.
- **Registry.** `AudioBackends` (`Register`, `Unregister`, `Find`, `SetActive`, `Active`), defined
  in a .cpp so shared builds hold one, as `PhysicsBackends` is.
- The miniaudio-shaped semantics (attenuation names, cone and doppler parameters, "closest enabled
  listener") are kept as the engine's meaning; each backend maps them.

### 4. Hooks the move needs

Three places outside audio call into it directly and need a seam a plugin fills:

- **The Game tab.** No hook is needed (found while building step 4). The Game tab's run pause and
  focus are the run's, which audio already follows; the "hear all runs" preference moves into the
  audio editor library, which gives its value to the audio subsystem of the host the Game tabs play
  in when it registers and on each change. What is left, applying the project's bus layout to that
  host, goes with the bus layout setting (below).
- **The player (with the move, step 5).** The audio subsystem applies the bus layout and loads the
  user's volumes itself when it starts, and saves them when it stops. The volumes go on top of the
  layout, which resets them, so both move together, and the layout's setting is the plugin's (below). The user settings are the player's today
  (`PlayerApplication.h`, `m_userSettings`), out of a subsystem's reach, so the player offers them
  as a service on its subsystem manager (`RegisterService`) that any plugin's subsystem may read
  and write its own section of. The player names no audio type.
- **Project health.** An asset's cook builder says what in it is likely a mistake though it cooks
  (`IAssetBuilder::Warnings`), which `project_health` reports as `warnings`; the empty sound cue
  audit is the sound cue builder's. Builders are already a plugin's to register, so no new registry.
- **The bus layout setting (with the move, step 5).** `defaultBusLayoutId` leaves `ProjectSettings`
  and becomes the audio plugin's own settings (its `EnabledPlugin.settings` entry, read by its parts
  through `Settings<T>`), shown in Project Settings as plugin settings are. The audio subsystem
  applies it in every host it starts in: the player and the editor's Game tabs alike.

### 5. Plugins

| Plugin | Parts | Provides | Depends on |
|---|---|---|---|
| `audio` | Foundation, Engine, Pipeline, Editor | | the `audio.backend` slot |
| `audio_miniaudio` | Foundation, Engine | `audio.backend` | |
| `dialogue` | as today | | `audio` |

- **The interface stays in the engine,** as physics' does, for the same reason: a backend depending
  on `audio` while `audio` depends on the slot is a cycle the host refuses. `foundation.audio`
  keeps `IAudioBackend`, `IAudioOutput`, `AudioFeatures`, the registry, the handle vocabulary and
  the codec (Design 2). A project without audio carries those and nothing that plays.
- **`audio`** holds the policy class (today's `AudioEngine`, renamed only if its name misleads once
  split), the clip, cue and bus layout resources, the components, `AudioSceneSystem`, the
  subsystem, `Audio` and `scene.audio`, the sound sequence track, the assets and their cook, the
  pages, audition and thumbnails, and the hooks of Design 4.
- **`audio_miniaudio`** holds miniaudio's device, mixing graph and nodes, and registers its
  backend when loaded.
- **Dialogue** declares `dependsOn: audio`.

### 6. Data and projects

- One project data version bump: projects read at older versions enable `audio` and
  `audio_miniaudio` (`ProjectSettings::kFormerlyBuiltIn`), and a set `defaultBusLayoutId` moves into
  the audio plugin's settings.
- Seven of the nine samples use audio (Holdout, Lamplight, Masquerade, Millbrook, PaperKid,
  Sky Hopper, Snowline); each is replayed after the move. Shader Gallery and NativeSample have
  none.
- New Project enables `audio` and `audio_miniaudio`, beside `physics` and `physics_jolt`.
- Asset type names (`rtti::pipeline::audio`, `rtti::audio`) stay, so every asset reads as it is.

## Order of work

Each step lands with its tests; clang per commit, the other lanes at the end.

1. **A sequence keeps an unknown track** (Design 1).
2. **The codec** (Design 2): the cook, the import preview, the audition probe and the waveform move
   onto it; the engine's runtime decode too.
3. **The backend interface, in the engine** (Design 3): `AudioEngineImpl.cpp` splits into the policy
   and a miniaudio backend behind `IAudioOutput`. miniaudio is the only backend. The audio suites
   pass unchanged: that is the proof the split changed nothing.
4. **The hooks** (Design 4) that need no plugin: project health's warnings and the Game tab's
   preference, each moving its caller off audio's types while audio is still in the engine.
5. **The move.** `audio` and `audio_miniaudio` become plugins; the core imports and links go; the
   bus layout becomes the plugin's setting and the audio subsystem applies it and the user's
   volumes itself; the data bump; Dialogue declares its dependency. clang and clang-shared on each commit.

Steps 1, 2 and 4 are worth having even if the move waits. A second backend is not part of this
work.

## Open

1. **The second library.** A second backend is future work, not this one (user, 2026-12-08). An
   interface drawn from miniaudio alone risks only renaming miniaudio (the physics lesson), so it
   is kept to what any mixer offers (groups, voices over PCM, effects, a listener) and is revised
   when the second backend is chosen and its API read. Candidates then: OpenAL Soft (sources and
   effect slots, no nested groups), SoLoud (buses and filters), FMOD Core (channel groups and DSP,
   its own decoding, not free for every use), SDL3's audio streams under a mixer of our own.
2. **Backends that decode themselves.** Design 2 decodes in the engine for every backend. Allow a
   backend to take the encoded container instead, through `AudioFeatures`?
3. **One backend per project, or per platform,** as physics' Open 2.
4. **The Sedulous port,** as physics' Open 4.

## Verification

- Step 1: a sequence with a track of an unloaded kind reads, saves unchanged and plays the rest;
  the track reads once its plugin loads; an old sequence migrates.
- Step 2: the codec suite over each container; the cook's force-mono, trim and normalize give the
  same bytes as before; the waveform peaks match.
- Step 3: Audio.Tests, Engine.Audio.Tests, Audio.Pipeline.Tests and Editor.Audio.Tests green with
  no change in expectations; a fake backend reporting fewer features, to check the reports.
- Step 5: every lane (clang, gcc, clang-shared, wasm, Android, ASAN); every sample with audio
  opened, cooked and played; a native export of a project without audio, checked to carry no
  miniaudio symbols; a project with audio off opens, keeps its audio components and sequences, and
  gets them back when audio is enabled.
- How each game sounds is the user's to check in play.
