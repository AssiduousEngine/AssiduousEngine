// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Miniaudio - the miniaudio backend (module implementation unit): an IAudioOutput over an
// ma_engine. Groups are ma_sound_groups, voices ma_sounds over a buffer reference (decoded frames
// the engine holds) or over a data source reading the engine's stream, filters and the delay
// miniaudio's nodes, the engine's DSP stage a custom node, the splitter miniaudio's. All miniaudio
// contact of the engine's mixer is here; the MINIAUDIO_IMPLEMENTATION unit is MiniaudioImpl.cpp.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

#include "miniaudio.h"

#include <cstring>

module foundation.audio.miniaudio;

import foundation.core;
import foundation.audio.backend;

using namespace foundation::core;

namespace foundation::audio
{
    namespace
    {
        [[nodiscard]] ma_attenuation_model ToMiniaudio(AudioAttenuationModel model)
        {
            switch (model)
            {
            case AudioAttenuationModel::None:
                return ma_attenuation_model_none;
            case AudioAttenuationModel::Inverse:
                return ma_attenuation_model_inverse;
            case AudioAttenuationModel::Linear:
                return ma_attenuation_model_linear;
            case AudioAttenuationModel::Exponential:
                return ma_attenuation_model_exponential;
            }
            return ma_attenuation_model_inverse;
        }

        constexpr u32 kFilterOrder = 2;
        constexpr f32 kNoCone = 6.2831853f;

        // ---- the engine's DSP stage: a node processing continuously, so a tail rings on ----
        struct DspNode
        {
            ma_node_base base; // first, so a DspNode* is a valid ma_node*
            IAudioDsp* dsp = nullptr;
            u32 channels = 0;
        };

        void DspProcess(ma_node* node, const float** framesIn, ma_uint32* frameCountIn, float** framesOut,
                        ma_uint32* frameCountOut)
        {
            auto* stage = reinterpret_cast<DspNode*>(node);
            const ma_uint32 frames = *frameCountOut < *frameCountIn ? *frameCountOut : *frameCountIn;
            stage->dsp->Process(framesIn[0], framesOut[0], frames, stage->channels);
            *frameCountIn = frames;
            *frameCountOut = frames;
        }

        ma_node_vtable g_dspVtable = {DspProcess, nullptr, 1, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING};

        // ---- a voice's data source over the engine's stream ----
        struct StreamSource
        {
            ma_data_source_base base; // first, so a StreamSource* is a valid ma_data_source*
            IAudioPcmSource* source = nullptr;
        };

        ma_result StreamRead(ma_data_source* dataSource, void* out, ma_uint64 frames, ma_uint64* read)
        {
            auto* stream = static_cast<StreamSource*>(dataSource);
            IAudioPcmSource& source = *stream->source;
            u64 got = source.Read(static_cast<f32*>(out), frames);
            if (got < frames && !source.Ended())
            {
                // An underrun: silence for the rest, so the voice plays on and picks the stream up.
                std::memset(static_cast<f32*>(out) + got * source.Channels(), 0,
                            static_cast<usize>((frames - got) * source.Channels() * sizeof(f32)));
                got = frames;
            }
            *read = got;
            return got == 0 && frames > 0 ? MA_AT_END : MA_SUCCESS;
        }

        ma_result StreamSeek(ma_data_source*, ma_uint64)
        {
            return MA_NOT_IMPLEMENTED; // the engine seeks its streams itself
        }

        ma_result StreamFormat(ma_data_source* dataSource, ma_format* format, ma_uint32* channels, ma_uint32* sampleRate,
                               ma_channel* channelMap, size_t channelMapCap)
        {
            auto* stream = static_cast<StreamSource*>(dataSource);
            *format = ma_format_f32;
            *channels = stream->source->Channels();
            *sampleRate = stream->source->SampleRate();
            ma_channel_map_init_standard(ma_standard_channel_map_default, channelMap, channelMapCap, *channels);
            return MA_SUCCESS;
        }

        ma_data_source_vtable g_streamVtable = {StreamRead, StreamSeek, StreamFormat, nullptr, nullptr, nullptr, 0};

        enum class NodeKind : u8
        {
            Free,
            Endpoint,
            Group,
            Voice,
            Lowpass,
            Highpass,
            Delay,
            Dsp,
            Splitter,
        };

        struct Node
        {
            NodeKind kind = NodeKind::Free;
            void* object = nullptr;        // the miniaudio object (ma_sound, ma_lpf_node, ...)
            ma_audio_buffer_ref* bufferSource = nullptr; // a buffer voice's own reader of the frames
            StreamSource* streamSource = nullptr;       // a stream voice's
            u64 bufferFrames = 0;          // a buffer voice's length (the loop end when none is given)
        };

        struct Buffer
        {
            const f32* frames = nullptr;
            u64 frameCount = 0;
            u32 channels = 0;
            u32 sampleRate = 0;
            bool used = false;
        };

        class MiniaudioOutput final : public IAudioOutput
        {
        public:
            explicit MiniaudioOutput(IAllocator& allocator) : m_allocator(&allocator), m_nodes(allocator), m_free(allocator),
                                                              m_buffers(allocator), m_freeBuffers(allocator), m_scratch(allocator)
            {
            }

            [[nodiscard]] bool Open(const AudioOutputSettings& settings)
            {
                ma_engine_config config = ma_engine_config_init();
                config.listenerCount = Clamp<u32>(settings.listenerCount, 1, MA_ENGINE_MAX_LISTENERS);
                if (settings.headless)
                {
                    config.noDevice = MA_TRUE;
                    config.channels = settings.channels != 0 ? settings.channels : 2;
                    config.sampleRate = settings.sampleRate != 0 ? settings.sampleRate : 48000;
                }
                if (ma_engine_init(&config, &m_engine) != MA_SUCCESS)
                    return false;
                m_open = true;
                m_device = !settings.headless;
                Node endpoint;
                endpoint.kind = NodeKind::Endpoint;
                endpoint.object = ma_node_graph_get_endpoint(ma_engine_get_node_graph(&m_engine));
                m_nodes.PushBack(endpoint); // id 1
                return true;
            }

            ~MiniaudioOutput() override
            {
                if (!m_open)
                    return;
                // Voices first (they read the filters' and groups' graph), then the rest.
                for (usize i = 0; i < m_nodes.Size(); ++i)
                    if (m_nodes[i].kind == NodeKind::Voice)
                        DestroyNode(AudioNodeId{static_cast<u32>(i + 1)});
                for (usize i = m_nodes.Size(); i > 0; --i)
                    if (m_nodes[i - 1].kind != NodeKind::Free && m_nodes[i - 1].kind != NodeKind::Endpoint)
                        DestroyNode(AudioNodeId{static_cast<u32>(i)});
                ma_engine_uninit(&m_engine);
            }

            // ---- the output ----
            [[nodiscard]] bool HasDevice() const noexcept override { return m_device; }
            [[nodiscard]] u32 SampleRate() const noexcept override { return ma_engine_get_sample_rate(Engine()); }
            [[nodiscard]] u32 Channels() const noexcept override { return ma_engine_get_channels(Engine()); }
            [[nodiscard]] u32 ListenerCount() const noexcept override { return ma_engine_get_listener_count(Engine()); }
            void SetMasterVolume(f32 volume) override { (void)ma_engine_set_volume(&m_engine, volume); }
            void Suspend() override
            {
                if (m_device)
                    (void)ma_engine_stop(&m_engine);
            }
            void Resume() override
            {
                if (m_device)
                    (void)ma_engine_start(&m_engine);
            }
            void Pull(u64 frames) override
            {
                const u32 channels = Channels();
                constexpr u64 kChunkFrames = 1024;
                if (m_scratch.Size() < kChunkFrames * channels)
                    m_scratch.Resize(kChunkFrames * channels);
                while (frames > 0)
                {
                    ma_uint64 read = 0;
                    if (ma_engine_read_pcm_frames(&m_engine, m_scratch.Data(), Min(frames, kChunkFrames), &read) != MA_SUCCESS ||
                        read == 0)
                        break;
                    frames -= read;
                }
            }

            // ---- PCM ----
            [[nodiscard]] AudioBufferId CreateBuffer(Span<const f32> frames, u32 channels, u32 sampleRate) override
            {
                if (channels == 0 || sampleRate == 0 || frames.IsEmpty())
                    return {};
                Buffer buffer{frames.Data(), frames.Size() / channels, channels, sampleRate, true};
                if (!m_freeBuffers.IsEmpty())
                {
                    const u32 index = m_freeBuffers.Back();
                    m_freeBuffers.PopBack();
                    m_buffers[index] = buffer;
                    return AudioBufferId{index + 1};
                }
                m_buffers.PushBack(buffer);
                return AudioBufferId{static_cast<u32>(m_buffers.Size())};
            }

            void DestroyBuffer(AudioBufferId id) override
            {
                if (Buffer* buffer = BufferOf(id))
                {
                    *buffer = Buffer{};
                    m_freeBuffers.PushBack(id.value - 1);
                }
            }

            // ---- the graph ----
            [[nodiscard]] AudioNodeId Endpoint() const noexcept override { return AudioNodeId{1}; }

            [[nodiscard]] AudioNodeId CreateGroup() override
            {
                auto* group = m_allocator->New<ma_sound_group>();
                if (ma_sound_group_init(&m_engine, 0, nullptr, group) != MA_SUCCESS)
                {
                    m_allocator->Delete(group);
                    return {};
                }
                return Add(NodeKind::Group, group);
            }

            [[nodiscard]] AudioNodeId CreateFilter(AudioFilterKind kind, f32 cutoffHz) override
            {
                const f32 cutoff = Max(cutoffHz, 10.0f);
                if (kind == AudioFilterKind::Lowpass)
                {
                    auto* node = m_allocator->New<ma_lpf_node>();
                    const ma_lpf_node_config config = ma_lpf_node_config_init(Channels(), SampleRate(), cutoff, kFilterOrder);
                    if (ma_lpf_node_init(Graph(), &config, nullptr, node) != MA_SUCCESS)
                    {
                        m_allocator->Delete(node);
                        return {};
                    }
                    return Add(NodeKind::Lowpass, node);
                }
                auto* node = m_allocator->New<ma_hpf_node>();
                const ma_hpf_node_config config = ma_hpf_node_config_init(Channels(), SampleRate(), cutoff, kFilterOrder);
                if (ma_hpf_node_init(Graph(), &config, nullptr, node) != MA_SUCCESS)
                {
                    m_allocator->Delete(node);
                    return {};
                }
                return Add(NodeKind::Highpass, node);
            }

            void SetFilterCutoff(AudioNodeId id, f32 cutoffHz) override
            {
                Node* node = NodeOf(id);
                if (node == nullptr)
                    return;
                const f32 cutoff = Max(cutoffHz, 10.0f);
                if (node->kind == NodeKind::Lowpass)
                {
                    const ma_lpf_config config = ma_lpf_config_init(ma_format_f32, Channels(), SampleRate(), cutoff, kFilterOrder);
                    (void)ma_lpf_node_reinit(&config, static_cast<ma_lpf_node*>(node->object));
                }
                else if (node->kind == NodeKind::Highpass)
                {
                    const ma_hpf_config config = ma_hpf_config_init(ma_format_f32, Channels(), SampleRate(), cutoff, kFilterOrder);
                    (void)ma_hpf_node_reinit(&config, static_cast<ma_hpf_node*>(node->object));
                }
            }

            [[nodiscard]] AudioNodeId CreateDelay(f32 seconds, f32 decay) override
            {
                auto* node = m_allocator->New<ma_delay_node>();
                const u32 frames = static_cast<u32>(Max(seconds, 0.001f) * static_cast<f32>(SampleRate()));
                const ma_delay_node_config config =
                    ma_delay_node_config_init(Channels(), SampleRate(), frames, Clamp(decay, 0.0f, 0.99f));
                if (ma_delay_node_init(Graph(), &config, nullptr, node) != MA_SUCCESS)
                {
                    m_allocator->Delete(node);
                    return {};
                }
                return Add(NodeKind::Delay, node);
            }

            [[nodiscard]] AudioNodeId CreateDsp(IAudioDsp& dsp) override
            {
                auto* node = m_allocator->New<DspNode>();
                node->dsp = &dsp;
                node->channels = Channels();
                const ma_uint32 channels[1] = {node->channels};
                ma_node_config config = ma_node_config_init();
                config.vtable = &g_dspVtable;
                config.pInputChannels = channels;
                config.pOutputChannels = channels;
                if (ma_node_init(Graph(), &config, nullptr, &node->base) != MA_SUCCESS)
                {
                    m_allocator->Delete(node);
                    return {};
                }
                return Add(NodeKind::Dsp, node);
            }

            [[nodiscard]] AudioNodeId CreateSplitter() override
            {
                auto* node = m_allocator->New<ma_splitter_node>();
                const ma_splitter_node_config config = ma_splitter_node_config_init(Channels());
                if (ma_splitter_node_init(Graph(), &config, nullptr, node) != MA_SUCCESS)
                {
                    m_allocator->Delete(node);
                    return {};
                }
                return Add(NodeKind::Splitter, node);
            }

            [[nodiscard]] AudioNodeId CreateVoice(const AudioVoiceDesc& desc) override
            {
                Node voice;
                voice.kind = NodeKind::Voice;
                ma_data_source* source = nullptr;
                if (const Buffer* buffer = BufferOf(desc.buffer))
                {
                    voice.bufferSource = m_allocator->New<ma_audio_buffer_ref>();
                    if (ma_audio_buffer_ref_init(ma_format_f32, buffer->channels, buffer->frames, buffer->frameCount,
                                                 voice.bufferSource) != MA_SUCCESS)
                    {
                        m_allocator->Delete(voice.bufferSource);
                        return {};
                    }
                    voice.bufferSource->sampleRate = buffer->sampleRate;
                    voice.bufferFrames = buffer->frameCount;
                    source = voice.bufferSource;
                }
                else if (desc.stream != nullptr)
                {
                    voice.streamSource = m_allocator->New<StreamSource>();
                    voice.streamSource->source = desc.stream;
                    ma_data_source_config config = ma_data_source_config_init();
                    config.vtable = &g_streamVtable;
                    if (ma_data_source_init(&config, &voice.streamSource->base) != MA_SUCCESS)
                    {
                        m_allocator->Delete(voice.streamSource);
                        return {};
                    }
                    source = &voice.streamSource->base;
                }
                else
                {
                    return {};
                }
                auto* sound = m_allocator->New<ma_sound>();
                if (ma_sound_init_from_data_source(&m_engine, source, 0, nullptr, sound) != MA_SUCCESS)
                {
                    m_allocator->Delete(sound);
                    FreeVoiceSource(voice);
                    return {};
                }
                ma_sound_set_spatialization_enabled(sound, desc.spatial ? MA_TRUE : MA_FALSE);
                if (desc.spatial)
                    ma_sound_set_positioning(sound, ma_positioning_absolute);
                voice.object = sound;
                return Add(voice);
            }

            void DestroyNode(AudioNodeId id) override
            {
                Node* node = NodeOf(id);
                if (node == nullptr || node->kind == NodeKind::Endpoint)
                    return;
                switch (node->kind)
                {
                case NodeKind::Group:
                case NodeKind::Voice:
                    ma_sound_uninit(static_cast<ma_sound*>(node->object));
                    m_allocator->Delete(static_cast<ma_sound*>(node->object));
                    FreeVoiceSource(*node);
                    break;
                case NodeKind::Lowpass:
                    ma_lpf_node_uninit(static_cast<ma_lpf_node*>(node->object), nullptr);
                    m_allocator->Delete(static_cast<ma_lpf_node*>(node->object));
                    break;
                case NodeKind::Highpass:
                    ma_hpf_node_uninit(static_cast<ma_hpf_node*>(node->object), nullptr);
                    m_allocator->Delete(static_cast<ma_hpf_node*>(node->object));
                    break;
                case NodeKind::Delay:
                    ma_delay_node_uninit(static_cast<ma_delay_node*>(node->object), nullptr);
                    m_allocator->Delete(static_cast<ma_delay_node*>(node->object));
                    break;
                case NodeKind::Dsp:
                    ma_node_uninit(&static_cast<DspNode*>(node->object)->base, nullptr);
                    m_allocator->Delete(static_cast<DspNode*>(node->object));
                    break;
                case NodeKind::Splitter:
                    ma_splitter_node_uninit(static_cast<ma_splitter_node*>(node->object), nullptr);
                    m_allocator->Delete(static_cast<ma_splitter_node*>(node->object));
                    break;
                case NodeKind::Free:
                case NodeKind::Endpoint:
                    break;
                }
                *node = Node{};
                m_free.PushBack(id.value - 1);
            }

            bool Connect(AudioNodeId from, u32 output, AudioNodeId to) override
            {
                ma_node* source = GraphNode(from);
                ma_node* target = GraphNode(to);
                return source != nullptr && target != nullptr && ma_node_attach_output_bus(source, output, target, 0) == MA_SUCCESS;
            }

            void SetOutputGain(AudioNodeId id, u32 output, f32 gain) override
            {
                if (ma_node* node = GraphNode(id))
                    (void)ma_node_set_output_bus_volume(node, output, gain);
            }

            // ---- playing ----
            void SetVolume(AudioNodeId id, f32 volume) override
            {
                if (ma_sound* sound = SoundOf(id))
                    ma_sound_set_volume(sound, volume);
            }

            void Start(AudioNodeId id, u64 fadeInMilliseconds) override
            {
                ma_sound* sound = SoundOf(id);
                if (sound == nullptr)
                    return;
                ma_sound_reset_stop_time_and_fade(sound);
                if (fadeInMilliseconds > 0)
                    ma_sound_set_fade_in_milliseconds(sound, 0.0f, 1.0f, fadeInMilliseconds);
                (void)ma_sound_start(sound);
            }

            void Stop(AudioNodeId id, u64 fadeMilliseconds) override
            {
                ma_sound* sound = SoundOf(id);
                if (sound == nullptr)
                    return;
                if (fadeMilliseconds == 0)
                    (void)ma_sound_stop(sound);
                else
                    (void)ma_sound_stop_with_fade_in_milliseconds(sound, fadeMilliseconds);
            }

            void FadeIn(AudioNodeId id, u64 fadeMilliseconds) override
            {
                if (ma_sound* sound = SoundOf(id))
                    ma_sound_set_fade_in_milliseconds(sound, 0.0f, 1.0f, fadeMilliseconds);
            }

            [[nodiscard]] bool IsPlaying(AudioNodeId id) const override
            {
                const ma_sound* sound = SoundOf(id);
                return sound != nullptr && ma_sound_is_playing(sound) == MA_TRUE;
            }

            // ---- voices ----
            [[nodiscard]] bool AtEnd(AudioNodeId id) const override
            {
                const ma_sound* sound = SoundOf(id);
                return sound != nullptr && ma_sound_at_end(sound) == MA_TRUE;
            }
            void SetPitch(AudioNodeId id, f32 pitch) override
            {
                if (ma_sound* sound = SoundOf(id))
                    ma_sound_set_pitch(sound, pitch);
            }
            void SetPan(AudioNodeId id, f32 pan) override
            {
                if (ma_sound* sound = SoundOf(id))
                    ma_sound_set_pan(sound, pan);
            }
            void SetLooping(AudioNodeId id, bool looping) override
            {
                if (ma_sound* sound = SoundOf(id))
                    ma_sound_set_looping(sound, looping ? MA_TRUE : MA_FALSE);
            }
            void SetLoopPoints(AudioNodeId id, u64 startFrame, u64 endFrame) override
            {
                const Node* node = NodeOf(id);
                if (node == nullptr || node->bufferSource == nullptr)
                    return;
                (void)ma_data_source_set_loop_point_in_pcm_frames(node->bufferSource, startFrame,
                                                                  endFrame > 0 ? endFrame : node->bufferFrames);
            }
            void Seek(AudioNodeId id, f32 seconds) override
            {
                const Node* node = NodeOf(id);
                if (node != nullptr && node->bufferSource != nullptr)
                    (void)ma_sound_seek_to_second(static_cast<ma_sound*>(node->object), Max(seconds, 0.0f));
            }
            [[nodiscard]] f32 CursorSeconds(AudioNodeId id) const override
            {
                const Node* node = NodeOf(id);
                if (node == nullptr || node->bufferSource == nullptr)
                    return 0.0f;
                float cursor = 0.0f;
                return ma_sound_get_cursor_in_seconds(static_cast<ma_sound*>(node->object), &cursor) == MA_SUCCESS ? cursor : 0.0f;
            }
            void SetSpatialParams(AudioNodeId id, const AudioSpatialParams& params) override
            {
                ma_sound* sound = SoundOf(id);
                if (sound == nullptr)
                    return;
                ma_sound_set_attenuation_model(sound, ToMiniaudio(params.attenuationModel));
                ma_sound_set_min_distance(sound, params.minDistance);
                ma_sound_set_max_distance(sound, params.maxDistance);
                ma_sound_set_rolloff(sound, params.rolloff);
                ma_sound_set_doppler_factor(sound, params.dopplerFactor);
                if (params.coneInnerRadians < kNoCone || params.coneOuterRadians < kNoCone)
                    ma_sound_set_cone(sound, params.coneInnerRadians, params.coneOuterRadians, params.coneOuterGain);
            }
            void SetPosition(AudioNodeId id, Float3 position, Float3 velocity) override
            {
                if (ma_sound* sound = SoundOf(id))
                {
                    ma_sound_set_position(sound, position.x, position.y, position.z);
                    ma_sound_set_velocity(sound, velocity.x, velocity.y, velocity.z);
                }
            }

            // ---- listeners ----
            void SetListener(u32 index, Float3 position, Float3 forward, Float3 up, Float3 velocity) override
            {
                if (index >= ListenerCount())
                    return;
                ma_engine_listener_set_position(&m_engine, index, position.x, position.y, position.z);
                ma_engine_listener_set_direction(&m_engine, index, forward.x, forward.y, forward.z);
                ma_engine_listener_set_world_up(&m_engine, index, up.x, up.y, up.z);
                ma_engine_listener_set_velocity(&m_engine, index, velocity.x, velocity.y, velocity.z);
            }
            void SetListenerEnabled(u32 index, bool enabled) override
            {
                if (index < ListenerCount())
                    ma_engine_listener_set_enabled(&m_engine, index, enabled ? MA_TRUE : MA_FALSE);
            }

        private:
            [[nodiscard]] ma_engine* Engine() const noexcept { return const_cast<ma_engine*>(&m_engine); }
            [[nodiscard]] ma_node_graph* Graph() noexcept { return ma_engine_get_node_graph(&m_engine); }

            [[nodiscard]] AudioNodeId Add(NodeKind kind, void* object)
            {
                Node node;
                node.kind = kind;
                node.object = object;
                return Add(node);
            }
            [[nodiscard]] AudioNodeId Add(const Node& node)
            {
                if (!m_free.IsEmpty())
                {
                    const u32 index = m_free.Back();
                    m_free.PopBack();
                    m_nodes[index] = node;
                    return AudioNodeId{index + 1};
                }
                m_nodes.PushBack(node);
                return AudioNodeId{static_cast<u32>(m_nodes.Size())};
            }

            [[nodiscard]] Node* NodeOf(AudioNodeId id) const
            {
                if (id.value == 0 || id.value > m_nodes.Size())
                    return nullptr;
                Node* node = const_cast<Node*>(&m_nodes[id.value - 1]);
                return node->kind != NodeKind::Free ? node : nullptr;
            }
            [[nodiscard]] ma_node* GraphNode(AudioNodeId id) const
            {
                Node* node = NodeOf(id);
                return node != nullptr ? static_cast<ma_node*>(node->object) : nullptr;
            }
            [[nodiscard]] ma_sound* SoundOf(AudioNodeId id) const
            {
                Node* node = NodeOf(id);
                return node != nullptr && (node->kind == NodeKind::Group || node->kind == NodeKind::Voice)
                           ? static_cast<ma_sound*>(node->object)
                           : nullptr;
            }
            [[nodiscard]] Buffer* BufferOf(AudioBufferId id)
            {
                if (id.value == 0 || id.value > m_buffers.Size() || !m_buffers[id.value - 1].used)
                    return nullptr;
                return &m_buffers[id.value - 1];
            }

            void FreeVoiceSource(Node& node)
            {
                if (node.bufferSource != nullptr)
                {
                    ma_audio_buffer_ref_uninit(node.bufferSource);
                    m_allocator->Delete(node.bufferSource);
                    node.bufferSource = nullptr;
                }
                if (node.streamSource != nullptr)
                {
                    ma_data_source_uninit(&node.streamSource->base);
                    m_allocator->Delete(node.streamSource);
                    node.streamSource = nullptr;
                }
            }

            IAllocator* m_allocator;
            ma_engine m_engine{};
            bool m_open = false;
            bool m_device = false;
            Array<Node> m_nodes;
            Array<u32> m_free;
            Array<Buffer> m_buffers;
            Array<u32> m_freeBuffers;
            Array<f32> m_scratch; // a headless pull's mix, thrown away
        };

        class MiniaudioBackend final : public IAudioBackend
        {
        public:
            [[nodiscard]] StringView Id() const noexcept override { return kMiniaudioBackendId; }
            [[nodiscard]] AudioFeatures Features() const override
            {
                AudioFeatures features;
                features.maxListeners = MA_ENGINE_MAX_LISTENERS;
                return features;
            }
            [[nodiscard]] UniquePtr<IAudioOutput> CreateOutput(const AudioOutputSettings& settings, IAllocator& allocator) override
            {
                UniquePtr<MiniaudioOutput> output = MakeUnique<MiniaudioOutput>(allocator, allocator);
                if (!output->Open(settings))
                    return {};
                return UniquePtr<IAudioOutput>(Move(output));
            }
        };
    }

    void RegisterMiniaudioAudioBackend(IAllocator& allocator)
    {
        AudioBackends::Get().Register(UniquePtr<IAudioBackend>(allocator.New<MiniaudioBackend>(), allocator));
        (void)AudioBackends::Get().SetActive(kMiniaudioBackendId);
    }

    bool UnregisterMiniaudioAudioBackend()
    {
        return AudioBackends::Get().Unregister(kMiniaudioBackendId);
    }
}
