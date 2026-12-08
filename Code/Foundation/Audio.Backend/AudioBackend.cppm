// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Backend - `foundation.audio.backend`.
//
// What the engine asks of an audio library: an output (a device, or none) mixing a small graph of
// nodes. Groups nest and carry a gain; voices play decoded PCM or pull it from a stream the engine
// decodes; filters, a delay, an engine DSP stage and a two-way splitter sit between them; every
// node's output connects to another node's input, ending at the endpoint. The engine builds its
// mixer from these (the buses, each run's and scene's groups, the voices' distance low-pass and
// reverb send) and keeps every policy above them: the voice pool and its stealing, the bus tree,
// runs and scenes, music. A backend registers an IAudioBackend; AudioFeatures says what it has,
// and the engine asks it, never a backend's id.
//
// It is the engine's, with no library in it, so a backend links it and depends on no plugin, and
// the audio plugin depends on the backend slot: the interface in the plugin would make a cycle.
//
// Threading: every call is on the main thread. A backend calls an IAudioDsp and reads an
// IAudioPcmSource on its own mixing thread.

module;
#include "Core/Prelude.h"

export module foundation.audio.backend;

import foundation.core;

using namespace foundation::core;

export namespace foundation::audio
{
    /// A node in an output's graph: a group, a voice, a filter, a delay, a DSP stage or a splitter.
    /// 0 is none.
    struct AudioNodeId
    {
        u32 value = 0;
        [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
        [[nodiscard]] bool operator==(const AudioNodeId&) const noexcept = default;
    };

    /// Decoded PCM a voice plays, shared by every voice of one clip. 0 is none.
    struct AudioBufferId
    {
        u32 value = 0;
        [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
    };

    enum class AudioAttenuationModel : u8
    {
        None = 0, // no distance attenuation (still panned/dopplered)
        Inverse,
        Linear,
        Exponential,
    };

    enum class AudioFilterKind : u8
    {
        Lowpass,
        Highpass,
    };

    /// What a backend has. The engine plays without what is missing and says so once.
    struct AudioFeatures
    {
        bool nestedGroups = true;   // a group may feed another group (runs and scenes under buses)
        bool filters = true;        // low-pass and high-pass nodes (bus effects, distance low-pass)
        bool delay = true;          // the delay node (a bus effect)
        bool dspStages = true;      // an engine DSP stage on a group (the reverb)
        bool splitters = true;      // a two-way split with a gain per way (the reverb send)
        bool spatial = true;        // 3D voices: position, attenuation, panning to the listener
        bool doppler = true;        // pitch from voice and listener velocity
        bool cones = true;          // directional voices
        bool streams = true;        // voices pulling from an engine stream
        u32 maxListeners = 1;       // listeners a voice may attach to (the closest wins)
    };

    /// The engine's own processing on a group's way to its parent (the reverb), run by the backend
    /// on its mixing thread: `in` and `out` hold `frames` interleaved frames of `channels`.
    class IAudioDsp
    {
    public:
        virtual ~IAudioDsp() = default;
        virtual void Process(const f32* in, f32* out, u32 frames, u32 channels) = 0;
    };

    /// A stream the engine decodes ahead, read by the backend on its mixing thread.
    class IAudioPcmSource
    {
    public:
        virtual ~IAudioPcmSource() = default;
        [[nodiscard]] virtual u32 Channels() const noexcept = 0;
        [[nodiscard]] virtual u32 SampleRate() const noexcept = 0;
        /// Reads up to `frames` frames into `out`; returns how many. Fewer than asked while the
        /// stream is not ended is an underrun: the backend plays silence for the rest.
        [[nodiscard]] virtual u64 Read(f32* out, u64 frames) = 0;
        /// True once the stream's last frame has been read (it does not loop).
        [[nodiscard]] virtual bool Ended() const noexcept = 0;
    };

    /// How a voice is heard in 3D.
    struct AudioSpatialParams
    {
        AudioAttenuationModel attenuationModel = AudioAttenuationModel::Inverse;
        f32 minDistance = 1.0f;
        f32 maxDistance = 100.0f;
        f32 rolloff = 1.0f;
        f32 dopplerFactor = 1.0f;
        // Cone, in radians: 2 pi for both angles is no cone.
        f32 coneInnerRadians = 6.2831853f;
        f32 coneOuterRadians = 6.2831853f;
        f32 coneOuterGain = 0.0f;
    };

    /// A voice to make: over a buffer, or pulling from a stream.
    struct AudioVoiceDesc
    {
        AudioBufferId buffer;              // what it plays when set
        IAudioPcmSource* stream = nullptr; // else what it pulls (outlives the voice)
        bool spatial = false;
    };

    struct AudioOutputSettings
    {
        bool headless = false;  // mix on demand (Pull) with no device
        u32 sampleRate = 48000; // headless rate (a device uses its own)
        u32 channels = 2;       // headless channel count
        u32 listenerCount = 1;
    };

    /// One output and its graph. Nodes are made unconnected and stopped; connect each to where it
    /// feeds, then start it.
    class IAudioOutput
    {
    public:
        virtual ~IAudioOutput() = default;

        // ---- the output ----
        [[nodiscard]] virtual bool HasDevice() const noexcept = 0;
        [[nodiscard]] virtual u32 SampleRate() const noexcept = 0;
        [[nodiscard]] virtual u32 Channels() const noexcept = 0;
        [[nodiscard]] virtual u32 ListenerCount() const noexcept = 0;
        virtual void SetMasterVolume(f32 volume) = 0;
        /// Stops and restarts the device (the app in the background); voices keep their place.
        virtual void Suspend() = 0;
        virtual void Resume() = 0;
        /// Mixes `frames` frames with no device, which is how a headless output advances.
        virtual void Pull(u64 frames) = 0;

        // ---- PCM ----
        /// `frames` (interleaved, `channels` wide) stay the caller's and must outlive the buffer.
        [[nodiscard]] virtual AudioBufferId CreateBuffer(Span<const f32> frames, u32 channels, u32 sampleRate) = 0;
        virtual void DestroyBuffer(AudioBufferId buffer) = 0;

        // ---- the graph ----
        /// Where the mix leaves the graph.
        [[nodiscard]] virtual AudioNodeId Endpoint() const noexcept = 0;
        /// A group: its inputs summed, with a gain, started (playing) when made.
        [[nodiscard]] virtual AudioNodeId CreateGroup() = 0;
        [[nodiscard]] virtual AudioNodeId CreateFilter(AudioFilterKind kind, f32 cutoffHz) = 0;
        virtual void SetFilterCutoff(AudioNodeId filter, f32 cutoffHz) = 0;
        [[nodiscard]] virtual AudioNodeId CreateDelay(f32 seconds, f32 decay) = 0;
        /// `dsp` outlives the node.
        [[nodiscard]] virtual AudioNodeId CreateDsp(IAudioDsp& dsp) = 0;
        /// Two outputs, each with its own gain (1 when made).
        [[nodiscard]] virtual AudioNodeId CreateSplitter() = 0;
        /// A voice; it starts stopped.
        [[nodiscard]] virtual AudioNodeId CreateVoice(const AudioVoiceDesc& desc) = 0;
        /// Destroys `node`; what fed it is left unconnected.
        virtual void DestroyNode(AudioNodeId node) = 0;
        /// Connects `from`'s output `output` (0, or 1 on a splitter) to `to`.
        virtual bool Connect(AudioNodeId from, u32 output, AudioNodeId to) = 0;
        virtual void SetOutputGain(AudioNodeId node, u32 output, f32 gain) = 0;

        // ---- playing (groups and voices) ----
        virtual void SetVolume(AudioNodeId node, f32 volume) = 0;
        /// Starts (or resumes) `node`; with `fadeInMilliseconds` it rises from silence over that.
        virtual void Start(AudioNodeId node, u64 fadeInMilliseconds) = 0;
        /// Fades `node` to silence over `fadeMilliseconds`, then stops it where it is.
        virtual void Stop(AudioNodeId node, u64 fadeMilliseconds) = 0;
        /// Fades a playing `node` up from silence over `fadeMilliseconds`, from where it is.
        virtual void FadeIn(AudioNodeId node, u64 fadeMilliseconds) = 0;
        [[nodiscard]] virtual bool IsPlaying(AudioNodeId node) const = 0;

        // ---- voices ----
        /// True once a voice that does not loop has played its last frame.
        [[nodiscard]] virtual bool AtEnd(AudioNodeId voice) const = 0;
        virtual void SetPitch(AudioNodeId voice, f32 pitch) = 0;
        virtual void SetPan(AudioNodeId voice, f32 pan) = 0;
        virtual void SetLooping(AudioNodeId voice, bool looping) = 0;
        /// The loop's frames over a buffer (end 0 = the buffer's end).
        virtual void SetLoopPoints(AudioNodeId voice, u64 startFrame, u64 endFrame) = 0;
        /// Moves a buffer voice to `seconds`.
        virtual void Seek(AudioNodeId voice, f32 seconds) = 0;
        [[nodiscard]] virtual f32 CursorSeconds(AudioNodeId voice) const = 0;
        virtual void SetSpatialParams(AudioNodeId voice, const AudioSpatialParams& params) = 0;
        virtual void SetPosition(AudioNodeId voice, Float3 position, Float3 velocity) = 0;

        // ---- listeners ----
        virtual void SetListener(u32 index, Float3 position, Float3 forward, Float3 up, Float3 velocity) = 0;
        virtual void SetListenerEnabled(u32 index, bool enabled) = 0;
    };

    /// An audio library.
    class IAudioBackend
    {
    public:
        virtual ~IAudioBackend() = default;
        [[nodiscard]] virtual StringView Id() const noexcept = 0; // "miniaudio"
        [[nodiscard]] virtual AudioFeatures Features() const = 0;
        /// An output, or null when it cannot open one (no device: ask again headless).
        [[nodiscard]] virtual UniquePtr<IAudioOutput> CreateOutput(const AudioOutputSettings& settings,
                                                                   IAllocator& allocator) = 0;
    };

    /// The backends registered. Defined in AudioBackendsImpl.cpp, not inline: a backend's library
    /// registers and the engine's reads, one registry in a shared-library build.
    class AudioBackends
    {
    public:
        [[nodiscard]] static AudioBackends& Get();

        /// Adds `backend`, replacing one with its id. The first registered is active until another
        /// is chosen.
        void Register(UniquePtr<IAudioBackend> backend);
        /// Removes the backend `id`; false when there is none. When it was active, the first left
        /// becomes active.
        bool Unregister(StringView id);
        /// The backend `id`, or null.
        [[nodiscard]] IAudioBackend* Find(StringView id) const;
        /// Makes `id` the backend new engines open; false (nothing changes) when it is not registered.
        bool SetActive(StringView id);
        /// The backend new engines open, or null when none is registered.
        [[nodiscard]] IAudioBackend* Active() const;

    private:
        Array<UniquePtr<IAudioBackend>> m_backends;
        String m_active;
    };
}
