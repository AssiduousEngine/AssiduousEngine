# Audio

> Status: CURRENT
> Verified: 2026-11-15 @ c18ee48f5
> Track: [[audio-subsystem]]

Audio in the value-pool component style over a backend (miniaudio built in): clips + sound cues as cooked assets,
a data-driven bus mixer with effect chains, real 3D spatialization (attenuation / pan / doppler /
distance low-pass), listener-driven reverb zones, and an AngelScript/Luau facade. Shipped end to end
and user-verified on speakers. The engine's mixer runs over a backend's output (`IAudioOutput`, a
small node graph), so miniaudio types never leak above its backend; a Null/headless mode is the
backend's too (see below).

## Modules

- **`foundation.audio`** (`Code/Foundation/Audio`) - `AudioEngine` (the voice pool + `VoiceStatus`,
  spatializer config, the `AudioBus` topology + `AudioBusEffectKind` chains), `Freeverb`
  (`AudioReverb`), `SoundCue`, the backend interface (`:output`: `IAudioBackend`, `IAudioOutput`,
  `AudioFeatures`, the `AudioBackends` registry), the stream a clip decodes ahead into (`:stream`),
  and the miniaudio backend (`MiniaudioBackend.cpp`), which an engine opens while no backend is
  registered. A headless output (no device) means headless/cook/CI never touch audio hardware.

## Backends

An engine opens an output from the active backend of `AudioBackends` (else the built-in miniaudio
one) and builds its mixer from the output's nodes: groups (with a gain; pausing one halts every voice
beneath it), low-pass and high-pass filters, a delay, a DSP stage running engine code (the Freeverb),
a two-way splitter (the reverb send), voices over decoded PCM or pulling from a stream, listeners. All
policy stays in the engine. `AudioFeatures` says what a backend has; what it lacks (DSP stages, so
no reverb; splitters, so no send; filters; 3D) is left out and said once in the log, and the voices
still play.

Clips are decoded by the engine, not the backend: in full before they play (`foundation.audio.codec`,
shared by a clip's voices as one buffer), or, for a streamed clip and one kept compressed, ahead of
the voice into an `AudioPcmStream`: a ring of blocks (about a second) with one writer and one reader
and no locks. Its fill runs as a job on the global job system, or in `Update` where there are no
workers (the web) or no job system (tools, tests). A seek bumps an epoch the reader drops older
blocks by; looping and loop points are the writer's, which wraps the decoder.
- **`foundation.audio.codec`** (`Code/Foundation/Audio.Codec`) - audio containers with no device:
  probe, decode to 16-bit or float PCM, write WAV, waveform peaks, over wav, ogg, mp3 and flac. The
  cook, the editor's previews and thumbnails, and the engine's decode of a clip before it plays go
  through it. miniaudio's decoders are compiled privately in it (`MA_API static`), so a backend's
  own miniaudio cannot clash with them; it holds the one stb_vorbis. `foundation.audio` exports it.
  Fixtures in `Data/Tests/Audio` (`Code/Foundation/Audio.Codec.Tests/make-fixtures.sh`).
- **`foundation.audio.resource`** (`Code/Foundation/Audio.Resource`) - the cooked `AudioClip` +
  `BusLayout` resources + factories.
- **`audio.pipeline`** (`Code/Pipeline/Audio.Pipeline`) - `AudioClipAsset` + `SoundCue` asset +
  builders + the wav/ogg/mp3/flac file importer.
- **`engine.audio`** (`Code/Engine/Engine.Audio`) - `AudioSubsystem` + the components + scene
  integration + the `Audio` script facade + `AudioUserSettings`.
- **`editor.audio`** (`Code/Editor/Editor.Audio`) - `AudioClipPage`, `SoundCuePage` (real-resolution
  audition), `BusLayoutPage`, the sound file preview and the clip thumbnail generator.

## Bus mixer (data)

`AudioBus` is a fixed four-bus topology: `Master` <- {`Effects` (SFX), `Music`, `UI`}. `BusLayout` is
the DATA layer over it: per-bus volume / mute / effect chains, cooked and referenced by a project
`defaultBusLayoutId` (manifest), applied by the player AND the Game tab. Effect kinds
(`AudioBusEffectKind`): Lowpass, Highpass, Delay, Reverb (Freeverb tail). Named custom bus trees are
additive over the fixed four (name + parent slots on the layout, cycle-rejecting cook, reconcile-by-
name on apply so voices survive); `busName` addressing works on params / components / script strings.
Music is a streamed clip routed through the graph like everything else (no stream-bypass), with
cross-fade.

## Voices

A fixed voice pool (`{slot, generation}` handles, no allocation after init). Stealing on exhaustion
(free -> lowest priority -> farthest same-priority) + recent-play dedupe. Stop/pause always FADES
(~10 ms, via the output's fades; a bounded dying-voice list lets a stolen voice fade while its slot
is reused, with `DyingVoiceCount` observability). All engine API is on the main thread; the backend
owns the device/mix thread. `VoiceStatus.cursorSeconds` gives a true playhead (both editor pages use
it).

## 3D + reverb

Per source: attenuation model (inverse/linear/exponential), min/max distance, cone, doppler (fed
per-frame velocity from transform deltas), and a distance low-pass (a filter per 3D voice, cutoff
driven by distance). Stereo-into-3D downmixes with a warn-once. Multi-listener: up to 4 spatial
listeners (closest-pick), for split-screen. Reverb: `AudioReverbZoneComponent` drives listener-
following environmental reverb on the scene's send Freeverb (the wettest overlapping zone wins,
crossfading across the edge band); `AudioReverbParams.dry` disambiguates insert vs aux-send, and
per-voice reverb sends route through a splitter to a wet-only second per-scene Freeverb.

## Resources + cooking

- **`AudioClip`** (cooked) - metadata (channels, rate, duration, loop points, gain, `stream`,
  `keepCompressed`) + the ORIGINAL compressed container bytes as the data stream (the codec decodes
  wav/flac/mp3/vorbis; no PCM sidecar bloat). `stream=true` decodes ahead of the voice from the
  pak-backed VFS, and `keepCompressed` from the bytes in memory.
- **`SoundCue`** (cooked) - weighted variants + pitch/volume randomization; a pure data model
  (Traktor grain banks stay the north star - see backlog). Playable as a one-shot or on an
  `AudioSourceComponent`, with an inspector picker and a real-resolution audition page.
- **`BusLayout`** (cooked) - the serialized bus tree + effect chains.
- All resolve through `resource::Ref` + the scene resolve pass; the player needs zero cooking code.

## Scene integration + facade

- **`AudioSourceComponent`** - clip/cue ref, bus (name), volume, pitch, loop, spatial, autoPlay,
  priority, distance + cone + doppler fields; runtime `Play/Stop/Pause/SetPaused` + one-shot helpers.
  The component's volume and pitch are read when the source starts; `SetVolume`/`SetPitch`
  (script: `scene.audio.setVolume(entity, volume, seconds)` / `setPitch`) ease a playing source's
  voice onto new values and keep them for its next play (a wind rising with speed).
- **`AudioListenerComponent`** - first active wins; falls back to the active camera transform.
- **Manager tick** (`ScenePhase::PostTransform`) resolves dirty refs, syncs position/forward/velocity,
  autoplays on simulation start, reaps finished one-shots. A scene's voices (a per-scene group under
  the bus) pause, fading, while its simulation is off or no time passes in it (a game paused with
  `run.setTimeScale(0)`), and resume with time. A removed or destroyed source's voice stops at once
  (the scene's `AudioSceneSystem` is the manager's `IAudioReleaser`).
- **Runs** - everything one running game plays (a `ApplicationRun`: the player's, each Game tab's) is
  a run group above its scenes' groups, keyed by the run (`Scene::Run`, the script binding's
  `CurrentRun`). A run has its own music slot and its own bus gains. The subsystem listens to the
  run manager: a run's stop or destruction fades its group out and frees it, the run's pause pauses
  it, and only the focused run is heard (`OnFocusChanged`; `SetHearAllRuns` for every instance),
  muting the rest while they keep running. Only heard runs' scenes feed the listeners.
- **Background** - when the app goes to the background (a phone) the subsystem suspends the
  engine's output, every voice kept where it is, and resumes it when the app comes back.
- **`Audio` facade** (registered via the reflection facade path; AngelScript + Luau):
  `playOneShot(clip[, bus, volume, pitch])` / `playOneShot3D(clip, position)` / `playCue(cue[, bus])`
  / `playCue3D(cue, position)` / `playMusic(clip[, crossFadeSeconds, volume])` by ASSET ID, each
  returning the `VoiceHandle` (`isValid()` false when nothing played), and `setBusVolume` /
  `busVolume` by `AudioBus`. Beside them, named apart (a same-arity overload cannot share a
  name): `playOneShotPath` / `playOneShot3DPath` / `playCuePath` / `playMusicPath` by CONTENT PATH,
  `setNamedBusVolume` / `namedBusVolume` by bus name (a layout's custom buses too), `setBusMuted` /
  `busMuted` / `stopMusic`, and control of a PLAYING voice (what a play returned, or the run's
  `musicVoice()`): `setVoicePitch(voice, pitch[, seconds])` (the playback rate, tempo and pitch
  together: a game's hurry-up music), `setVoiceVolume(voice, volume[, seconds])`, both eased over
  `seconds` by the engine (smoothstep, held while paused), `stopVoice(voice[, fadeSeconds])`,
  `setVoicePaused`, `isVoicePlaying`; a `VoiceHandle` is constructible, so a script keeps one in a
  variable or member. Stale handles are inert. Bad content warns once and no-ops. In a run, what a script plays goes
  into the run (its Stop ends it) and the bus volumes and mutes are the run's own, a layout's custom
  named buses included (a game's sliders never move the editor's buses or another instance's). Master/bus volumes persist via
  `AudioUserSettings` (`<userdata>/<project>.user.settings.xml`).
- **`scene.audio`** - the scene's audio as a property of the scene (`SceneAudio`): `play` /
  `stop` / `pause` / `isPlaying` / `setVolume` / `setPitch` / `setClip`, keyed by entity.

## Deferred

Grain banks (Traktor's compositional sound-graph) and their incremental growth path from `SoundCue`
(in-loop-out, a parameter system, blend cues, sequence/composite cues):
`Documentation/Archive/audio-followups-history.md` (open items: week-2026-09-05).

---

Design rationale (the reference survey - Godot / Traktor / Lumix and others - the no-abstraction-
theater + Null-mode calls, the open questions and how they resolved) is in
`Documentation/Archive/audio-design-history.md`.
