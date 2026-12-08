// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio - the `foundation.audio` module.
//
// The engine's mixer over an audio backend (foundation.audio.backend): AudioEngine, the fixed bus
// groups (Effects, Music and UI under Master), the fixed voice pool with generation-checked
// handles, priority stealing and recent-play dedupe, fading stop and pause, clips decoded before
// they play or ahead of the voice, and a headless mode. No library in it: a backend plays it
// (foundation.audio.miniaudio). Cooked clip records and the resource factory live in
// foundation.audio.resource; scene integration lives in engine.audio.

export module foundation.audio;

export import foundation.audio.codec; // probe, decode, WAV, peaks: what tooling uses with no device
export import foundation.audio.backend; // IAudioBackend, IAudioOutput, AudioBackends
export import :clip;
export import :cue;
export import :engine;
export import :reverb;
export import :settings;
