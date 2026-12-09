// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio - AudioEngine implementation (module implementation unit).
//
// The mixer over an audio backend's output (:output), with no library in it. Its graph:
//   the output's endpoint
//     Master group, with the Effects, Music and UI groups under it (the fixed buses), each
//     through its effect chain; named custom buses under a fixed bus or each other
//       run and scene child groups under each bus (lazy; a scene pause stops its group)
//         voices from the fixed pool
//           [a low-pass filter per 3D voice for distance muffling (VoiceSlot::lowpass),
//            and a splitter for the reverb send (VoiceSlot::splitter)]
// A clip is decoded by the codec before it plays and handed to the output as a buffer; a
// streamed clip and one kept compressed are decoded ahead of the voice by an AudioPcmStream
// (:stream), filled by a job on the global job system, or here in Update where there is none.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h"

#include <cstring>

module foundation.audio;

import foundation.core;
import foundation.settings; // the settings attributes (label, assetType, ...)
import foundation.audio.codec;
import :stream;

using namespace foundation::core;

namespace foundation::audio
{
    namespace
    {
        constexpr f32 kDegreesToRadians = 3.14159265358979323846f / 180.0f;

        enum class VoiceState : u8
        {
            Free = 0,
            Playing,
            Paused,
            Stopping, // fade-to-stop in flight; reaped when the fade lands
        };

        // A clip decoded for the output, and the buffers made over it. The output does not copy:
        // this owns the frames and keeps the clip alive.
        struct RegisteredClip
        {
            RefPtr<AudioClip> keepAlive;
            Array<f32> decodedFrames;
            AudioBufferId buffer;
            Array<f32> monoFrames; // the spatial downmix
            AudioBufferId monoBuffer;
            bool failed = false; // did not decode: not tried again
        };

        struct DedupeEntry
        {
            f64 time = -1.0e9;
            VoiceHandle handle;
        };

        // A stream voice's decoding ahead, and the job filling it now (null or done: none).
        struct EngineStream
        {
            UniquePtr<AudioPcmStream> stream;
            UniquePtr<Counter> fill;

            [[nodiscard]] bool Filling() const noexcept { return fill && fill->Value() != 0; }
        };

        // The engine's reverb as the output's DSP stage.
        struct EngineReverb final : public IAudioDsp
        {
            FreeverbState state;
            AudioNodeId node;

            void Process(const f32* in, f32* out, u32 frames, u32 channels) override
            {
                if (channels == 2)
                {
                    state.ProcessStereo(in, out, frames);
                }
                else
                {
                    std::memcpy(out, in, static_cast<usize>(frames) * channels * sizeof(f32));
                }
            }
        };
    }

    // Per-bus effect chain node. Shared by the fixed buses and the named custom buses.
    struct BusEffectNode
    {
        AudioBusEffectKind kind = AudioBusEffectKind::None;
        AudioNodeId node;
        EngineReverb* reverb = nullptr; // the Reverb kind's DSP, freed with the node
    };

    // A named custom bus: one extra group, parented to a fixed bus or another custom bus per the
    // layout.
    struct CustomBusData
    {
        String name;
        AudioBus fixedParent = AudioBus::Master; // parent when parentCustom < 0
        i32 parentCustom = -1;                   // index into Impl::customBuses
        f32 volume = 1.0f;
        bool muted = false;
        AudioNodeId group;
        Array<BusEffectNode> effects;
        // Runs' and scenes' child groups under this bus (made lazily), the same way the fixed
        // buses have a child per run and per scene: a voice on this bus routes through its scene's
        // child, then its run's child, then this bus, so the run's and the scene's stop, pause,
        // mute and gains reach it through the graph.
        HashMap<u64, AudioNodeId> runChildren;
        HashMap<u64, AudioNodeId> sceneChildren;
    };

    // A value eased from `from` to `to` over `duration` seconds (inactive = settled).
    struct VoiceRamp
    {
        f32 from = 0.0f;
        f32 to = 0.0f;
        f32 elapsed = 0.0f;
        f32 duration = 0.0f;
        bool active = false;

        void Start(f32 current, f32 target, f32 seconds)
        {
            from = current;
            to = target;
            elapsed = 0.0f;
            duration = seconds;
            active = true;
        }
        // Advance by dt; the value now (eased in and out, so a speed-up has no corner).
        [[nodiscard]] f32 Advance(f32 dt)
        {
            elapsed += dt;
            if (elapsed >= duration)
            {
                active = false;
                return to;
            }
            const f32 t = elapsed / duration;
            return from + (to - from) * (t * t * (3.0f - 2.0f * t));
        }
    };

    struct VoiceSlot
    {
        AudioNodeId voice;              // the output's voice, while the slot plays
        EngineStream* stream = nullptr; // a stream voice's decoding ahead (owned)
        VoiceHandle handle;             // while it plays; invalid when free
        VoiceState state = VoiceState::Free;
        u8 priority = 0;
        u64 started = 0; // when it was played (Impl::playSerial): the oldest of a tie is taken
        bool spatial = false;
        bool looping = false;
        String customBusName; // non-empty = routed through a named custom bus
        Float3 position{0.0f, 0.0f, 0.0f};
        f32 volume = 1.0f;
        f32 pitch = 1.0f;
        VoiceRamp volumeRamp; // SetVoiceVolume over seconds
        VoiceRamp pitchRamp;  // SetVoicePitch over seconds
        AudioBus bus = AudioBus::Effects;
        u64 sceneGroup = 0;
        u64 runGroup = 0; // the run this voice belongs to (its own, or its scene group's)
        RefPtr<AudioClip> clip;
        // Per-voice reverb send: a splitter at the end of the voice chain. Out 0 is the dry path
        // to the group; out 1 (gain = reverbSend) feeds the scene's wet-only send reverb in
        // parallel. None = played with reverbSend 0.
        AudioNodeId splitter;
        f32 reverbSend = 0.0f;
        // Distance low-pass: a filter between the voice and its group; the cutoff glides from
        // open to the floor across [min, max] distance every Update.
        AudioNodeId lowpass;
        f32 lowpassFloorHz = 0.0f;
        f32 lowpassMinDistance = 1.0f;
        f32 lowpassMaxDistance = 100.0f;
        f32 lowpassCutoffHz = 0.0f;
    };

    // Per-scene child groups, one under each bus the scene actually uses (lazy).
    struct SceneGroupData
    {
        u64 runGroup = 0; // the run whose groups this scene nests under (0 = the buses)
        AudioNodeId group[static_cast<usize>(AudioBus::Count)]{};
        bool paused = false;
        EngineReverb* reverb = nullptr; // zone reverb on the Effects child group
        f32 reverbWet = 0.0f;
        // The per-voice send target: a wet-only Freeverb (dry pinned to 0) fed by voice
        // splitters, straight into the Effects bus. Zones retune roomSize and damping through
        // SetSceneReverb; sends stay audible regardless of zone occupancy (the send level is the
        // voice's own knob).
        EngineReverb* sendReverb = nullptr;
    };

    // One running game's groups: a child under each bus the run uses (lazy), the run's own bus
    // gains, its music slot, and its whole-run pause / mute / volume. Scene groups of the run
    // parent under these instead of the buses.
    struct RunGroupData
    {
        AudioNodeId group[static_cast<usize>(AudioBus::Count)]{};
        f32 busGain[static_cast<usize>(AudioBus::Count)] = {1.0f, 1.0f, 1.0f, 1.0f};
        bool busMuted[static_cast<usize>(AudioBus::Count)] = {};
        f32 volume = 1.0f;
        bool paused = false;
        bool muted = false;
        f32 muteFactor = 1.0f; // ramps toward 0 (muted) or 1 over kRunMuteFadeSeconds
        VoiceHandle musicVoice;
        // The run's own gains for a layout's custom buses, by name (a layout rebuild keeps them).
        struct NamedGain
        {
            String name;
            f32 gain = 1.0f;
            bool muted = false;
        };
        Array<NamedGain> namedGains;

        [[nodiscard]] const NamedGain* FindNamed(StringView name) const
        {
            for (const NamedGain& entry : namedGains)
            {
                if (entry.name.AsView() == name)
                {
                    return &entry;
                }
            }
            return nullptr;
        }
        [[nodiscard]] NamedGain& EnsureNamed(StringView name)
        {
            for (NamedGain& entry : namedGains)
            {
                if (entry.name.AsView() == name)
                {
                    return entry;
                }
            }
            namedGains.PushBack(NamedGain{String(name), 1.0f, false});
            return namedGains[namedGains.Size() - 1];
        }
    };

    static constexpr f32 kRunMuteFadeSeconds = 0.1f;

    struct AudioEngine::Impl
    {
        IAllocator* allocator;
        AudioEngineSettings settings;
        bool headless = false;
        bool engineInitialized = false;
        bool suspended = false; // Suspend stopped the output
        AudioFeatures features;
        UniquePtr<IAudioOutput> output;

        f32 masterVolume = 1.0f; // the output's gain, applied at init and on set

        AudioNodeId busGroups[static_cast<usize>(AudioBus::Count)]{};
        f32 busVolume[static_cast<usize>(AudioBus::Count)] = {1.0f, 1.0f, 1.0f, 1.0f};
        bool busMuted[static_cast<usize>(AudioBus::Count)] = {};

        Array<VoiceSlot> voices; // [0, voiceCount) in-memory, then stream slots
        HandlePool<VoiceTag, u32> handles; // a playing voice's handle, to its index in voices

        u64 playSerial = 0; // counts voices played (VoiceSlot::started)
        u32 voiceCount = 0;
        u32 streamVoiceCount = 0;

        // Faded steal: the victim's voice fades here (~30 ms) while its slot is reused at once.
        // Capacity-bounded; oldest hard-cuts on overflow. Entries keep the clip alive until the
        // fade lands.
        struct DyingVoice
        {
            AudioNodeId voice;
            AudioNodeId lowpass;
            AudioNodeId splitter;
            EngineStream* stream = nullptr;
            RefPtr<AudioClip> clip;
        };
        Array<DyingVoice> dyingVoices;
        // Streams whose voice is gone while a fill job still runs on them: freed once it is done.
        Array<EngineStream*> retiredStreams;

        HashMap<u64, SceneGroupData*> sceneGroups; // owned via the engine allocator New/Delete
        u64 nextSceneGroupId = 1;
        HashMap<u64, RunGroupData*> runGroups; // owned via the engine allocator New/Delete
        u64 nextRunGroupId = 1;

        HashMap<void*, RegisteredClip*> registeredClips; // key = AudioClip*
        HashMap<void*, DedupeEntry> recentPlays;         // key = AudioClip*

        Float3 listenerPosition{0.0f, 0.0f, 0.0f};
        VoiceHandle musicVoice; // the PlayMusic cross-fade tracks one music voice

        Array<BusEffectNode> busEffects[static_cast<usize>(AudioBus::Count)];
        Array<CustomBusData*> customBuses; // heap entries
        f64 timeSeconds = 0.0;
        bool warnedMonoDownmix = false;
        bool warnedStreamStereoSpatial = false;
        bool warnedUnknownBusName = false;
        u32 warnedLacks = 0; // the AudioFeatures already reported missing (Lacks)

        // ---------------- construction ----------------

        Impl(IAllocator& alloc, const AudioEngineSettings& engineSettings)
            : allocator(&alloc), settings(engineSettings), handles(alloc)
        {
            IAudioBackend* backend = AudioBackends::Get().Active();
            if (backend == nullptr)
            {
                LOG_ERROR(u8"Audio", u8"no audio backend is registered - audio disabled");
                return;
            }
            features = backend->Features();
            headless = settings.headless;
            output = OpenOutput(*backend, headless);
            if (!output && !headless)
            {
                LOG_WARNING(
                    u8"Audio",
                    u8"no playback device available - running headless (Null mode: voices "
                    u8"advance silently, handles stay valid)");
                headless = true;
                output = OpenOutput(*backend, true);
            }
            if (!output)
            {
                LOG_ERROR(u8"Audio", u8"audio engine failed to initialize - audio disabled");
                return;
            }
            engineInitialized = true;
            if (!features.nestedGroups)
            {
                LOG_WARNING(u8"Audio", u8"audio backend '{}' has no nested groups: run and scene gains and pauses "
                                       u8"will not reach their voices",
                            backend->Id());
            }

            InitializeBusGroups();

            voiceCount = settings.voiceCount;
            streamVoiceCount = settings.streamVoiceCount;
            voices.Resize(static_cast<usize>(voiceCount) + streamVoiceCount);
        }

        [[nodiscard]] UniquePtr<IAudioOutput> OpenOutput(IAudioBackend& backend, bool withoutDevice)
        {
            AudioOutputSettings outputSettings;
            outputSettings.headless = withoutDevice;
            outputSettings.sampleRate = settings.sampleRate != 0 ? settings.sampleRate : 48000;
            outputSettings.channels = 2;
            outputSettings.listenerCount = Clamp<u32>(settings.listenerCount, 1, Max<u32>(features.maxListeners, 1));
            UniquePtr<IAudioOutput> opened = backend.CreateOutput(outputSettings, *allocator);
            if (opened && masterVolume != 1.0f)
            {
                opened->SetMasterVolume(masterVolume); // honor a pre-init SetMasterVolume
            }
            return opened;
        }

        // What the backend lacks, said once each: `bit` is the feature's own.
        void Lacks(u32 bit, const char8_t* what)
        {
            if ((warnedLacks & bit) == 0)
            {
                warnedLacks |= bit;
                LOG_WARNING(u8"Audio", u8"the audio backend has no {}: played without it (said once)", what);
            }
        }

        // ---------------- groups and effects ----------------

        // A group feeding `parent` (made started), or none.
        [[nodiscard]] AudioNodeId MakeGroup(AudioNodeId parent)
        {
            const AudioNodeId group = output->CreateGroup();
            if (group.IsValid() && parent.IsValid())
            {
                (void)output->Connect(group, 0, parent);
            }
            return group;
        }

        void FreeNode(AudioNodeId& node)
        {
            if (node.IsValid())
            {
                output->DestroyNode(node);
                node = {};
            }
        }

        // The engine's reverb as a DSP stage, or null when the backend has none.
        [[nodiscard]] EngineReverb* CreateReverb(const AudioReverbParams& params)
        {
            if (!features.dspStages)
            {
                Lacks(1u << 0, u8"DSP stages (the reverb)");
                return nullptr;
            }
            auto* reverb = allocator->New<EngineReverb>();
            reverb->state.Initialize(output->SampleRate());
            reverb->state.SetParams(params);
            reverb->node = output->CreateDsp(*reverb);
            if (!reverb->node.IsValid())
            {
                allocator->Delete(reverb);
                return nullptr;
            }
            return reverb;
        }

        void DestroyReverb(EngineReverb*& reverb)
        {
            if (reverb != nullptr)
            {
                FreeNode(reverb->node);
                allocator->Delete(reverb);
                reverb = nullptr;
            }
        }

        // The node a bus's output feeds when it has no effects: Master for the leaves, the
        // endpoint for Master itself.
        [[nodiscard]] AudioNodeId BusParentNode(usize bus) const
        {
            return bus == static_cast<usize>(AudioBus::Master) ? output->Endpoint()
                                                               : busGroups[static_cast<usize>(AudioBus::Master)];
        }

        // Frees every node in `chain` (the caller re-attaches the source first).
        void ClearEffectChain(Array<BusEffectNode>& chain)
        {
            for (BusEffectNode& effect : chain)
            {
                FreeNode(effect.node);
                if (effect.reverb != nullptr)
                {
                    allocator->Delete(effect.reverb);
                    effect.reverb = nullptr;
                }
            }
            chain.Clear();
        }

        void ClearBusEffects(usize bus)
        {
            if (busGroups[bus].IsValid())
            {
                (void)output->Connect(busGroups[bus], 0, BusParentNode(bus));
            }
            ClearEffectChain(busEffects[bus]);
        }

        // Rebuild one bus's chain, from its group through each effect in order to its parent.
        void BuildBusEffects(usize bus, Span<const AudioBusEffectDesc> effects)
        {
            ClearBusEffects(bus);
            if (!busGroups[bus].IsValid())
            {
                return;
            }
            BuildEffectChain(busGroups[bus], busEffects[bus], BusParentNode(bus), effects);
        }

        // Generic splice from `source` through each effect in order to `parent` (shared by fixed
        // and named custom buses). `chain` must be empty on entry.
        void BuildEffectChain(AudioNodeId source, Array<BusEffectNode>& chain, AudioNodeId parent,
                              Span<const AudioBusEffectDesc> effects)
        {
            AudioNodeId upstream = source;
            for (const AudioBusEffectDesc& desc : effects)
            {
                BusEffectNode effect;
                effect.kind = desc.kind;
                switch (desc.kind)
                {
                case AudioBusEffectKind::Lowpass:
                case AudioBusEffectKind::Highpass:
                    if (!features.filters)
                    {
                        Lacks(1u << 1, u8"filters (bus effects, the distance low-pass)");
                        continue;
                    }
                    effect.node = output->CreateFilter(desc.kind == AudioBusEffectKind::Lowpass ? AudioFilterKind::Lowpass
                                                                                                 : AudioFilterKind::Highpass,
                                                       desc.frequencyHz);
                    break;
                case AudioBusEffectKind::Delay:
                    if (!features.delay)
                    {
                        Lacks(1u << 2, u8"delay (a bus effect)");
                        continue;
                    }
                    effect.node = output->CreateDelay(desc.delaySeconds, desc.delayDecay);
                    break;
                case AudioBusEffectKind::Reverb:
                {
                    AudioReverbParams params;
                    params.roomSize = desc.roomSize;
                    params.damping = desc.damping;
                    params.wet = desc.wetLevel;
                    effect.reverb = CreateReverb(params);
                    if (effect.reverb != nullptr)
                    {
                        effect.node = effect.reverb->node;
                        effect.reverb->node = {}; // the chain entry owns the node
                    }
                    break;
                }
                case AudioBusEffectKind::None:
                    continue;
                }
                if (!effect.node.IsValid())
                {
                    if (effect.reverb != nullptr)
                    {
                        allocator->Delete(effect.reverb);
                    }
                    continue;
                }
                (void)output->Connect(upstream, 0, effect.node);
                upstream = effect.node;
                chain.PushBack(effect);
            }
            (void)output->Connect(upstream, 0, parent);
        }

        // ---------------- named custom buses ----------------

        [[nodiscard]] i32 FindCustomBus(StringView name) const
        {
            for (usize i = 0; i < customBuses.Size(); ++i)
            {
                if (customBuses[i]->name.AsView() == name)
                {
                    return static_cast<i32>(i);
                }
            }
            return -1;
        }

        [[nodiscard]] AudioNodeId CustomBusParentNode(const CustomBusData& bus) const
        {
            if (bus.parentCustom >= 0 && static_cast<usize>(bus.parentCustom) < customBuses.Size() &&
                customBuses[static_cast<usize>(bus.parentCustom)]->group.IsValid())
            {
                return customBuses[static_cast<usize>(bus.parentCustom)]->group;
            }
            const usize fixed = static_cast<usize>(bus.fixedParent);
            return busGroups[fixed].IsValid() ? busGroups[fixed] : BusParentNode(static_cast<usize>(AudioBus::Master));
        }

        // A removed custom bus hands its live voices back to their fixed fallback bus (voices
        // survive a layout rebuild; only the routing changes).
        void DetachVoicesFromCustomBus(CustomBusData& bus)
        {
            for (VoiceSlot& slot : voices)
            {
                if (slot.state == VoiceState::Free || slot.customBusName.AsView() != bus.name.AsView())
                {
                    continue;
                }
                const AudioNodeId fallback = GroupFor(slot.sceneGroup, slot.runGroup, slot.bus);
                if (fallback.IsValid())
                {
                    (void)output->Connect(VoiceOutputNode(slot), 0, fallback);
                }
                slot.customBusName = String{};
            }
        }

        // The voice chain's last node (what attaches to the group): the splitter (dry out 0) if
        // present, else the distance low-pass, else the voice itself.
        [[nodiscard]] static AudioNodeId VoiceOutputNode(const VoiceSlot& slot)
        {
            if (slot.splitter.IsValid())
            {
                return slot.splitter;
            }
            if (slot.lowpass.IsValid())
            {
                return slot.lowpass;
            }
            return slot.voice;
        }

        // Lazily creates the scene's wet-only send reverb (per-voice reverbSend target), attached
        // straight to the Effects bus. Zone updates retune it.
        [[nodiscard]] EngineReverb* EnsureSceneSendReverb(u64 sceneGroup)
        {
            SceneGroupData** found = sceneGroups.Find(sceneGroup);
            if (found == nullptr)
            {
                return nullptr;
            }
            SceneGroupData& data = **found;
            if (data.sendReverb == nullptr)
            {
                AudioReverbParams params;
                params.wet = 1.0f; // full tail; the send level is the voice's knob
                params.dry = 0.0f; // wet-only: the dry path already reaches the bus
                data.sendReverb = CreateReverb(params);
                if (data.sendReverb != nullptr && busGroups[static_cast<usize>(AudioBus::Effects)].IsValid())
                {
                    (void)output->Connect(data.sendReverb->node, 0, busGroups[static_cast<usize>(AudioBus::Effects)]);
                }
            }
            return data.sendReverb;
        }

        void DestroyCustomBus(CustomBusData* bus)
        {
            DetachVoicesFromCustomBus(*bus);
            // Scene children first (they may hang under run children), then the runs'.
            Array<u64> keys;
            for (auto& entry : bus->sceneChildren)
            {
                keys.PushBack(entry.key);
            }
            for (u64 key : keys)
            {
                FreeChildGroup(bus->sceneChildren, key);
            }
            keys.Clear();
            for (auto& entry : bus->runChildren)
            {
                keys.PushBack(entry.key);
            }
            for (u64 key : keys)
            {
                FreeChildGroup(bus->runChildren, key);
            }
            ClearEffectChain(bus->effects);
            FreeNode(bus->group);
            allocator->Delete(bus);
        }

        // Reconcile the live custom-bus set with the layout by name: kept buses update in place
        // (voices keep playing through them), removed buses hand their voices back, new buses
        // splice in. Cycles are defused to Master (the cook rejects them; this is the runtime
        // backstop).
        void RebuildCustomBuses(Span<const AudioNamedBus> desired)
        {
            // Filter: named, first occurrence wins.
            Array<const AudioNamedBus*> wanted;
            for (const AudioNamedBus& named : desired)
            {
                if (named.name.IsEmpty())
                {
                    continue;
                }
                bool duplicate = false;
                for (const AudioNamedBus* seen : wanted)
                {
                    if (seen->name.AsView() == named.name.AsView())
                    {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate)
                {
                    LOG_WARNING(u8"Audio", u8"bus layout: duplicate custom bus '{}' ignored", named.name);
                    continue;
                }
                AudioBus fixedAlias{};
                if (AudioBusFromName(named.name.AsView(), fixedAlias))
                {
                    LOG_WARNING(u8"Audio", u8"bus layout: custom bus '{}' shadows a fixed bus - ignored", named.name);
                    continue;
                }
                wanted.PushBack(&named);
            }

            // Drop buses no longer in the layout.
            for (usize i = customBuses.Size(); i > 0; --i)
            {
                CustomBusData* bus = customBuses[i - 1];
                bool keep = false;
                for (const AudioNamedBus* named : wanted)
                {
                    if (named->name.AsView() == bus->name.AsView())
                    {
                        keep = true;
                        break;
                    }
                }
                if (!keep)
                {
                    DestroyCustomBus(bus);
                    customBuses.RemoveAt(i - 1);
                }
            }

            // Create the missing groups (parented to Master; re-parented below).
            for (const AudioNamedBus* named : wanted)
            {
                if (FindCustomBus(named->name.AsView()) >= 0)
                {
                    continue;
                }
                auto* bus = allocator->New<CustomBusData>();
                bus->name = String(named->name.AsView());
                bus->group = MakeGroup(busGroups[static_cast<usize>(AudioBus::Master)]);
                customBuses.PushBack(bus);
            }

            // Resolve parents (fixed bus name, custom bus name, or empty = Master).
            for (const AudioNamedBus* named : wanted)
            {
                const i32 index = FindCustomBus(named->name.AsView());
                if (index < 0)
                {
                    continue;
                }
                CustomBusData& bus = *customBuses[static_cast<usize>(index)];
                bus.fixedParent = AudioBus::Master;
                bus.parentCustom = -1;
                if (!named->parent.IsEmpty())
                {
                    AudioBus fixed{};
                    if (AudioBusFromName(named->parent.AsView(), fixed))
                    {
                        bus.fixedParent = fixed;
                    }
                    else if (const i32 parent = FindCustomBus(named->parent.AsView()); parent >= 0 && parent != index)
                    {
                        bus.parentCustom = parent;
                    }
                    else
                    {
                        LOG_WARNING(u8"Audio",
                                    u8"bus layout: custom bus '{}' has unknown parent '{}' - "
                                    u8"parented to Master",
                                    named->name, named->parent);
                    }
                }
            }

            // Defuse parent cycles (each cycle breaks at the first member that sees it).
            for (usize i = 0; i < customBuses.Size(); ++i)
            {
                i32 cursor = customBuses[i]->parentCustom;
                usize steps = 0;
                while (cursor >= 0 && steps <= customBuses.Size())
                {
                    if (cursor == static_cast<i32>(i))
                    {
                        LOG_WARNING(u8"Audio",
                                    u8"bus layout: custom bus '{}' is part of a parent CYCLE - "
                                    u8"parented to Master",
                                    customBuses[i]->name);
                        customBuses[i]->parentCustom = -1;
                        customBuses[i]->fixedParent = AudioBus::Master;
                        break;
                    }
                    cursor = customBuses[static_cast<usize>(cursor)]->parentCustom;
                    ++steps;
                }
            }

            // Apply settings and rebuild each bus's effect chain into its parent.
            for (const AudioNamedBus* named : wanted)
            {
                const i32 index = FindCustomBus(named->name.AsView());
                if (index < 0)
                {
                    continue;
                }
                CustomBusData& bus = *customBuses[static_cast<usize>(index)];
                bus.volume = named->settings.volume < 0.0f ? 0.0f : named->settings.volume;
                bus.muted = named->settings.muted;
                if (!bus.group.IsValid())
                {
                    continue;
                }
                output->SetVolume(bus.group, bus.muted ? 0.0f : bus.volume);
                (void)output->Connect(bus.group, 0, CustomBusParentNode(bus));
                ClearEffectChain(bus.effects);
                BuildEffectChain(bus.group, bus.effects, CustomBusParentNode(bus),
                                 Span<const AudioBusEffectDesc>(named->settings.effects.Data(), named->settings.effects.Size()));
            }

            // A re-parented bus changes each run's gain down its chain: re-apply them.
            for (auto& entry : runGroups)
            {
                ApplyRunGains(entry.key, *entry.value);
            }
        }

        void InitializeBusGroups()
        {
            // Master first; the leaf buses parent to it (the fixed layout).
            for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
            {
                busGroups[bus] = MakeGroup(BusParentNode(bus));
            }
        }

        ~Impl()
        {
            if (!engineInitialized)
            {
                return;
            }
            while (!dyingVoices.IsEmpty())
            {
                ReapDyingVoice(dyingVoices.Size() - 1);
            }
            for (VoiceSlot& slot : voices)
            {
                ReleaseSlot(slot);
            }
            Array<u64> groupIds;
            for (auto& entry : sceneGroups)
            {
                groupIds.PushBack(entry.key);
            }
            for (u64 id : groupIds)
            {
                DestroySceneGroupData(id);
            }
            Array<u64> runIds;
            for (auto& entry : runGroups)
            {
                runIds.PushBack(entry.key);
            }
            for (u64 id : runIds)
            {
                DestroyRunGroupData(id);
            }
            for (CustomBusData* bus : customBuses)
            {
                DestroyCustomBus(bus);
            }
            customBuses.Clear();
            for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
            {
                ClearBusEffects(bus);
            }
            for (usize bus = static_cast<usize>(AudioBus::Count); bus > 0; --bus)
            {
                FreeNode(busGroups[bus - 1]);
            }
            // A stream a fill job still holds is freed once that job is done.
            for (EngineStream* stream : retiredStreams)
            {
                if (stream->Filling() && HasGlobalJobSystem())
                {
                    GlobalJobs().Wait(*stream->fill);
                }
                allocator->Delete(stream);
            }
            retiredStreams.Clear();
            // The output goes before the decoded clips its buffers read.
            output.Reset();
            for (auto& entry : registeredClips)
            {
                allocator->Delete(entry.value);
            }
            registeredClips.Clear();
        }

        // ---------------- clips: decoded before they play ----------------

        [[nodiscard]] RegisteredClip* EnsureRegistered(const RefPtr<AudioClip>& clip, bool wantMono)
        {
            void* key = clip.Get();
            RegisteredClip* entry = nullptr;
            if (RegisteredClip** found = registeredClips.Find(key))
            {
                entry = *found;
            }
            else
            {
                entry = allocator->New<RegisteredClip>();
                entry->keepAlive = clip;
                registeredClips.InsertOrAssign(key, entry);
            }
            if (entry->failed)
            {
                return nullptr;
            }

            if (!entry->buffer.IsValid())
            {
                AudioClipMetadata metadata;
                if (DecodeAudioClipToF32(clip->EncodedBytes(), 0, entry->decodedFrames, metadata))
                {
                    entry->buffer = output->CreateBuffer(Span<const f32>(entry->decodedFrames.Data(), entry->decodedFrames.Size()),
                                                         metadata.channels, metadata.sampleRate);
                }
                if (!entry->buffer.IsValid())
                {
                    entry->failed = true;
                    LOG_WARNING(u8"Audio", u8"clip failed to decode - not playable");
                    return nullptr;
                }
            }

            if (wantMono && !entry->monoBuffer.IsValid())
            {
                AudioClipMetadata metadata;
                if (DecodeAudioClipToF32(clip->EncodedBytes(), 1, entry->monoFrames, metadata))
                {
                    entry->monoBuffer = output->CreateBuffer(Span<const f32>(entry->monoFrames.Data(), entry->monoFrames.Size()), 1,
                                                             metadata.sampleRate);
                }
            }
            return entry;
        }

        // ---------------- streams: decoded ahead of the voice ----------------

        // Decodes ahead for `stream` if it wants it and no fill runs on it: as a job where the
        // global job system has workers, else here.
        void ScheduleFill(EngineStream& stream)
        {
            if (stream.Filling() || !stream.stream->WantsFill())
            {
                return;
            }
            if (HasGlobalJobSystem() && GlobalJobs().WorkerCount() > 0)
            {
                stream.fill = MakeUnique<Counter>(*allocator, 1);
                AudioPcmStream* pcm = stream.stream.Get();
                GlobalJobs().Submit([pcm]() { pcm->Fill(); }, stream.fill.Get());
                return;
            }
            stream.stream->Fill();
        }

        // After its voice is gone (nothing reads it any more): freed now, or once its fill is done.
        void RetireStream(EngineStream*& stream)
        {
            if (stream == nullptr)
            {
                return;
            }
            if (stream->Filling())
            {
                retiredStreams.PushBack(stream);
            }
            else
            {
                allocator->Delete(stream);
            }
            stream = nullptr;
        }

        // ---------------- pool ----------------

        [[nodiscard]] VoiceHandle HandleFor(usize slotIndex) const
        {
            return voices[slotIndex].handle;
        }

        [[nodiscard]] VoiceSlot* Resolve(VoiceHandle handle)
        {
            const u32* index = handles.Get(handle);
            if (index == nullptr)
            {
                return nullptr;
            }
            VoiceSlot& slot = voices[*index];
            return slot.state != VoiceState::Free ? &slot : nullptr;
        }
        [[nodiscard]] const VoiceSlot* Resolve(VoiceHandle handle) const
        {
            return const_cast<Impl*>(this)->Resolve(handle);
        }

        void ReleaseSlot(VoiceSlot& slot)
        {
            // The voice first: once it is gone nothing reads its stream or feeds its filters.
            FreeNode(slot.voice);
            FreeNode(slot.lowpass);
            FreeNode(slot.splitter);
            RetireStream(slot.stream);
            ClearSlotBookkeeping(slot);
        }

        void ClearSlotBookkeeping(VoiceSlot& slot)
        {
            slot.lowpassFloorHz = 0.0f;
            slot.lowpassCutoffHz = 0.0f;
            slot.reverbSend = 0.0f;
            slot.state = VoiceState::Free;
            slot.clip = nullptr;
            slot.sceneGroup = 0;
            slot.runGroup = 0;
            slot.customBusName = String{};
            (void)handles.Free(slot.handle); // every copy of it is stale now
            slot.handle = {};
        }

        // Faded steal: the victim's handle dies now (the slot is reused at once), but its voice
        // fades on the dying list instead of clicking off. Silent victims (paused) release
        // immediately: there is nothing audible to protect.
        void StealSlot(VoiceSlot& slot)
        {
            if (!slot.voice.IsValid() || slot.state == VoiceState::Paused || settings.dyingVoiceCapacity == 0)
            {
                ReleaseSlot(slot);
                return;
            }
            while (dyingVoices.Size() >= settings.dyingVoiceCapacity)
            {
                ReapDyingVoice(0); // full: hard-cut the oldest tail
            }
            output->Stop(slot.voice, StealFadeMilliseconds());
            DyingVoice dying;
            dying.voice = slot.voice;
            dying.lowpass = slot.lowpass;
            dying.splitter = slot.splitter;
            dying.stream = slot.stream;
            dying.clip = slot.clip;
            dyingVoices.PushBack(Move(dying));
            slot.voice = {};
            slot.lowpass = {};
            slot.splitter = {};
            slot.stream = nullptr;
            ClearSlotBookkeeping(slot);
        }

        void ReapDyingVoice(usize index)
        {
            DyingVoice& dying = dyingVoices[index];
            FreeNode(dying.voice);
            FreeNode(dying.lowpass);
            FreeNode(dying.splitter);
            RetireStream(dying.stream);
            dyingVoices.RemoveAt(index);
        }

        [[nodiscard]] u64 StealFadeMilliseconds() const
        {
            const f32 seconds = settings.stealFadeSeconds > 0.0f ? settings.stealFadeSeconds : 0.0f;
            return static_cast<u64>(seconds * 1000.0f + 0.5f);
        }

        [[nodiscard]] f32 DistanceToListener(const VoiceSlot& slot) const
        {
            if (!slot.spatial)
            {
                return 0.0f;
            }
            const f32 dx = slot.position.x - listenerPosition.x;
            const f32 dy = slot.position.y - listenerPosition.y;
            const f32 dz = slot.position.z - listenerPosition.z;
            return dx * dx + dy * dy + dz * dz; // squared is fine for ordering
        }

        // Whether `candidate` goes before `held` among voices of one priority: the farther from the
        // listener, else the older (2D voices are all at distance 0: the oldest goes, not slot 0).
        [[nodiscard]] bool StealsBefore(const VoiceSlot& candidate, const VoiceSlot& held) const
        {
            const f32 a = DistanceToListener(candidate), b = DistanceToListener(held);
            return a != b ? a > b : candidate.started < held.started;
        }

        // Whether `streamPool` has a free slot: a voice played now would take no other's.
        [[nodiscard]] bool HasFreeSlot(bool streamPool) const
        {
            const usize begin = streamPool ? voiceCount : 0;
            const usize end = streamPool ? voiceCount + streamVoiceCount : static_cast<usize>(voiceCount);
            for (usize i = begin; i < end && i < voices.Size(); ++i)
            {
                if (voices[i].state == VoiceState::Free)
                {
                    return true;
                }
            }
            return false;
        }

        // A free slot, else the lowest priority strictly below the new voice, else the farthest
        // (then oldest) voice of the same priority. Returns the pool size when nothing may be
        // taken.
        [[nodiscard]] usize AcquireSlot(bool streamPool, u8 priority)
        {
            const usize begin = streamPool ? voiceCount : 0;
            const usize end = streamPool ? voiceCount + streamVoiceCount : static_cast<usize>(voiceCount);
            for (usize i = begin; i < end; ++i)
            {
                if (voices[i].state == VoiceState::Free)
                {
                    return i;
                }
            }

            usize victim = voices.Size();
            u8 victimPriority = priority; // must be < priority to steal outright
            for (usize i = begin; i < end; ++i)
            {
                if (voices[i].priority < victimPriority ||
                    (victim < voices.Size() && voices[i].priority == victimPriority && StealsBefore(voices[i], voices[victim])))
                {
                    victim = i;
                    victimPriority = voices[i].priority;
                }
            }
            if (victim == voices.Size())
            {
                // No lower-priority victim; try the farthest voice of equal priority.
                for (usize i = begin; i < end; ++i)
                {
                    if (voices[i].priority != priority)
                    {
                        continue;
                    }
                    if (victim == voices.Size() || StealsBefore(voices[i], voices[victim]))
                    {
                        victim = i;
                    }
                }
            }
            if (victim < voices.Size())
            {
                // Faded steal: the victim's slot frees now, its audio tail fades on the dying
                // list (~stealFadeSeconds) instead of clicking off.
                StealSlot(voices[victim]);
                return victim;
            }
            return voices.Size();
        }

        // ---------------- distance low-pass ----------------

        // Cutoff mapping: fully open inside minDistance, gliding linearly down to the voice's
        // floor at maxDistance. Retuned only on an audible change (>1%), since filter
        // reconfiguration is not free.
        void UpdateVoiceLowpass(VoiceSlot& slot)
        {
            if (!slot.lowpass.IsValid())
            {
                return;
            }
            const f32 dx = slot.position.x - listenerPosition.x;
            const f32 dy = slot.position.y - listenerPosition.y;
            const f32 dz = slot.position.z - listenerPosition.z;
            const f32 distance = Sqrt(dx * dx + dy * dy + dz * dz);
            const f32 open = OpenCutoffHz();
            const f32 range = Max(slot.lowpassMaxDistance - slot.lowpassMinDistance, 0.001f);
            const f32 t = Clamp((distance - slot.lowpassMinDistance) / range, 0.0f, 1.0f);
            const f32 cutoff = open + (slot.lowpassFloorHz - open) * t;
            if (slot.lowpassCutoffHz > 0.0f && Abs(cutoff - slot.lowpassCutoffHz) < slot.lowpassCutoffHz * 0.01f)
            {
                return;
            }
            output->SetFilterCutoff(slot.lowpass, cutoff);
            slot.lowpassCutoffHz = cutoff;
        }

        [[nodiscard]] f32 OpenCutoffHz() const
        {
            // "No muffling" = just under Nyquist (a 20 kHz ceiling on high rates).
            return Min(20000.0f, static_cast<f32>(output->SampleRate()) * 0.45f);
        }

        // ---------------- groups ----------------

        [[nodiscard]] static usize BusIndex(AudioBus bus) noexcept
        {
            return static_cast<usize>(bus) < static_cast<usize>(AudioBus::Count) ? static_cast<usize>(bus)
                                                                                    : static_cast<usize>(AudioBus::Effects);
        }

        // A run's effective gain on one of its bus groups: the run's gain for that bus, times its
        // Master gain (once, not twice, on the Master group itself), its volume and its mute ramp.
        [[nodiscard]] static f32 RunGroupGain(const RunGroupData& run, usize busIndex) noexcept
        {
            constexpr usize master = static_cast<usize>(AudioBus::Master);
            const f32 masterGain = run.busMuted[master] ? 0.0f : run.busGain[master];
            if (busIndex == master)
            {
                return masterGain * run.volume * run.muteFactor;
            }
            const f32 bus = run.busMuted[busIndex] ? 0.0f : run.busGain[busIndex];
            return bus * masterGain * run.volume * run.muteFactor;
        }

        // The run-wide part of every gain the run carries: its Master gain, volume and mute ramp.
        [[nodiscard]] static f32 RunVoiceGain(const RunGroupData& run) noexcept
        {
            constexpr usize master = static_cast<usize>(AudioBus::Master);
            return (run.busMuted[master] ? 0.0f : run.busGain[master]) * run.volume * run.muteFactor;
        }

        [[nodiscard]] RunGroupData* FindRun(u64 runGroup) const
        {
            if (runGroup == 0)
            {
                return nullptr;
            }
            RunGroupData* const* data = runGroups.Find(runGroup);
            return data != nullptr ? *data : nullptr;
        }

        // The run's child group under `bus` (lazily made), or the bus itself outside a run.
        [[nodiscard]] AudioNodeId RunParentFor(u64 runGroup, usize busIndex)
        {
            if (RunGroupData* run = FindRun(runGroup))
            {
                if (!run->group[busIndex].IsValid() && busGroups[busIndex].IsValid())
                {
                    run->group[busIndex] = MakeGroup(busGroups[busIndex]);
                    if (run->group[busIndex].IsValid())
                    {
                        output->SetVolume(run->group[busIndex], RunGroupGain(*run, busIndex));
                        if (run->paused)
                        {
                            output->Stop(run->group[busIndex], 0);
                        }
                    }
                }
                if (run->group[busIndex].IsValid())
                {
                    return run->group[busIndex];
                }
            }
            return busGroups[busIndex];
        }

        // A run's gain on its child under custom bus `index`: its own gains down the bus's chain
        // (each custom ancestor's by name, then the fixed bus the chain roots in) under its Master
        // gain, volume and mute ramp, as its children under the fixed buses carry.
        [[nodiscard]] f32 RunCustomGain(const RunGroupData& run, i32 index) const
        {
            f32 gain = 1.0f;
            AudioBus root = AudioBus::Master;
            i32 cursor = index;
            usize steps = 0;
            while (cursor >= 0 && static_cast<usize>(cursor) < customBuses.Size() && steps++ <= customBuses.Size())
            {
                const CustomBusData& bus = *customBuses[static_cast<usize>(cursor)];
                if (const RunGroupData::NamedGain* named = run.FindNamed(bus.name.AsView()))
                {
                    gain *= named->muted ? 0.0f : named->gain;
                }
                root = bus.fixedParent;
                cursor = bus.parentCustom;
            }
            const usize rootIndex = static_cast<usize>(root);
            if (root != AudioBus::Master)
            {
                gain *= run.busMuted[rootIndex] ? 0.0f : run.busGain[rootIndex];
            }
            return gain * RunVoiceGain(run);
        }

        void ApplyRunGains(u64 runGroup, RunGroupData& run)
        {
            for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
            {
                if (run.group[bus].IsValid())
                {
                    output->SetVolume(run.group[bus], RunGroupGain(run, bus));
                }
            }
            for (usize i = 0; i < customBuses.Size(); ++i)
            {
                if (const AudioNodeId* child = customBuses[i]->runChildren.Find(runGroup))
                {
                    output->SetVolume(*child, RunCustomGain(run, static_cast<i32>(i)));
                }
            }
        }

        // ---- runs' and scenes' children under the custom buses ----

        void FreeChildGroup(HashMap<u64, AudioNodeId>& children, u64 key)
        {
            if (AudioNodeId* child = children.Find(key))
            {
                FreeNode(*child);
                children.Remove(key);
            }
        }

        [[nodiscard]] AudioNodeId CustomRunChild(u64 runGroup, i32 index)
        {
            CustomBusData& bus = *customBuses[static_cast<usize>(index)];
            RunGroupData* run = FindRun(runGroup);
            if (run == nullptr || !bus.group.IsValid())
            {
                return bus.group;
            }
            if (const AudioNodeId* found = bus.runChildren.Find(runGroup))
            {
                return *found;
            }
            const AudioNodeId child = MakeGroup(bus.group);
            if (!child.IsValid())
            {
                return bus.group;
            }
            output->SetVolume(child, RunCustomGain(*run, index));
            if (run->paused)
            {
                output->Stop(child, 0);
            }
            bus.runChildren.InsertOrAssign(runGroup, child);
            return child;
        }

        // The group a voice on custom bus `index` attaches to: its scene's child (under its run's
        // child, or the bus outside a run), else its run's child, else the bus itself.
        [[nodiscard]] AudioNodeId CustomGroupFor(u64 sceneGroup, u64 runGroup, i32 index)
        {
            CustomBusData& bus = *customBuses[static_cast<usize>(index)];
            if (!bus.group.IsValid())
            {
                return {};
            }
            const AudioNodeId runParent = CustomRunChild(runGroup, index);
            if (sceneGroup == 0)
            {
                return runParent;
            }
            SceneGroupData** sceneData = sceneGroups.Find(sceneGroup);
            if (sceneData == nullptr)
            {
                return runParent;
            }
            if (const AudioNodeId* found = bus.sceneChildren.Find(sceneGroup))
            {
                return *found;
            }
            const AudioNodeId child = MakeGroup(runParent);
            if (!child.IsValid())
            {
                return runParent;
            }
            if ((*sceneData)->paused)
            {
                output->Stop(child, 0);
            }
            bus.sceneChildren.InsertOrAssign(sceneGroup, child);
            return child;
        }

        // Pause or resume a group with the declick every pause uses: halting a group freezes
        // every voice beneath it in place.
        void SetGroupPaused(AudioNodeId group, bool paused)
        {
            if (paused)
            {
                output->Stop(group, FadeMilliseconds());
            }
            else
            {
                output->Start(group, FadeMilliseconds());
            }
        }

        [[nodiscard]] AudioNodeId GroupFor(u64 sceneGroup, u64 runGroup, AudioBus bus)
        {
            const usize busIndex = BusIndex(bus);
            if (sceneGroup != 0)
            {
                if (SceneGroupData** data = sceneGroups.Find(sceneGroup))
                {
                    SceneGroupData& groups = **data;
                    if (!groups.group[busIndex].IsValid())
                    {
                        const AudioNodeId parent = RunParentFor(groups.runGroup, busIndex);
                        if (parent.IsValid())
                        {
                            groups.group[busIndex] = MakeGroup(parent);
                        }
                        if (groups.group[busIndex].IsValid() && groups.paused)
                        {
                            output->Stop(groups.group[busIndex], 0);
                        }
                    }
                    if (groups.group[busIndex].IsValid())
                    {
                        return groups.group[busIndex];
                    }
                }
            }
            return RunParentFor(runGroup, busIndex);
        }

        void DestroyRunGroupData(u64 runGroup)
        {
            RunGroupData** data = runGroups.Find(runGroup);
            if (data == nullptr)
            {
                return;
            }
            // Its scenes' groups first: they are children of the run's groups.
            Array<u64> scenes;
            for (auto& entry : sceneGroups)
            {
                if (entry.value->runGroup == runGroup)
                {
                    scenes.PushBack(entry.key);
                }
            }
            for (u64 id : scenes)
            {
                DestroySceneGroupData(id);
            }
            for (VoiceSlot& slot : voices)
            {
                if (slot.state != VoiceState::Free && slot.runGroup == runGroup)
                {
                    ReleaseSlot(slot);
                }
            }
            for (CustomBusData* bus : customBuses)
            {
                FreeChildGroup(bus->runChildren, runGroup);
            }
            for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
            {
                FreeNode((*data)->group[bus]);
            }
            allocator->Delete(*data);
            runGroups.Remove(runGroup);
        }

        void DestroySceneGroupData(u64 sceneGroup)
        {
            SceneGroupData** data = sceneGroups.Find(sceneGroup);
            if (data == nullptr)
            {
                return;
            }
            for (VoiceSlot& slot : voices)
            {
                if (slot.state != VoiceState::Free && slot.sceneGroup == sceneGroup)
                {
                    ReleaseSlot(slot);
                }
            }
            for (CustomBusData* bus : customBuses)
            {
                FreeChildGroup(bus->sceneChildren, sceneGroup);
            }
            DestroyReverb((*data)->reverb);
            DestroyReverb((*data)->sendReverb);
            for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
            {
                FreeNode((*data)->group[bus]);
            }
            allocator->Delete(*data);
            sceneGroups.Remove(sceneGroup);
        }

        [[nodiscard]] u64 FadeMilliseconds() const
        {
            const f32 seconds = settings.stopFadeSeconds > 0.0f ? settings.stopFadeSeconds : 0.0f;
            return static_cast<u64>(seconds * 1000.0f + 0.5f);
        }

        [[nodiscard]] static u64 Milliseconds(f32 seconds)
        {
            return static_cast<u64>(Max(seconds, 0.0f) * 1000.0f + 0.5f);
        }

        // ---------------- voices ----------------

        [[nodiscard]] f32 SlotCursorSeconds(const VoiceSlot& slot) const
        {
            if (slot.stream != nullptr)
            {
                return slot.stream->stream->CursorSeconds();
            }
            return slot.voice.IsValid() ? output->CursorSeconds(slot.voice) : 0.0f;
        }

        void SeekSlot(VoiceSlot& slot, f32 seconds)
        {
            seconds = Max(0.0f, seconds);
            if (slot.stream != nullptr)
            {
                AudioPcmStream& pcm = *slot.stream->stream;
                pcm.Seek(static_cast<u64>(static_cast<f64>(seconds) * pcm.SampleRate()));
                ScheduleFill(*slot.stream);
            }
            else if (slot.voice.IsValid())
            {
                output->Seek(slot.voice, seconds);
            }
        }

        void SetSlotLooping(VoiceSlot& slot, bool loop)
        {
            slot.looping = loop;
            if (slot.stream != nullptr)
            {
                slot.stream->stream->SetLooping(loop);
            }
            else if (slot.voice.IsValid())
            {
                output->SetLooping(slot.voice, loop);
            }
        }
    };

    // ---------------- public surface ----------------

    AudioEngine::AudioEngine(IAllocator& allocator, const AudioEngineSettings& settings)
        : m_impl(MakeUnique<Impl>(allocator, allocator, settings))
    {
    }

    AudioEngine::~AudioEngine() = default;

    bool AudioEngine::IsHeadless() const noexcept { return m_impl->headless; }

    void AudioEngine::Suspend()
    {
        Impl& impl = *m_impl;
        if (impl.suspended)
        {
            return;
        }
        impl.suspended = true;
        if (impl.engineInitialized)
        {
            impl.output->Suspend();
        }
    }

    void AudioEngine::Resume()
    {
        Impl& impl = *m_impl;
        if (!impl.suspended)
        {
            return;
        }
        impl.suspended = false;
        if (impl.engineInitialized)
        {
            impl.output->Resume();
        }
    }

    bool AudioEngine::IsSuspended() const noexcept { return m_impl->suspended; }

    void AudioEngine::Update(f32 deltaTime)
    {
        Impl& impl = *m_impl;
        if (!impl.engineInitialized)
        {
            return;
        }
        if (deltaTime < 0.0f)
        {
            deltaTime = 0.0f;
        }
        if (deltaTime > 0.25f)
        {
            deltaTime = 0.25f;
        } // hitch clamp
        impl.timeSeconds += deltaTime;

        // Run mute ramps: a muted run fades out (and an unmuted one back in) over a short window
        // instead of clicking, so moving the audible Game tab cross-fades.
        const f32 rampStep = deltaTime / kRunMuteFadeSeconds;
        for (auto& entry : impl.runGroups)
        {
            RunGroupData& run = *entry.value;
            const f32 target = run.muted ? 0.0f : 1.0f;
            if (run.muteFactor != target)
            {
                run.muteFactor = (run.muteFactor < target) ? Min(run.muteFactor + rampStep, target)
                                                           : Max(run.muteFactor - rampStep, target);
                impl.ApplyRunGains(entry.key, run);
            }
        }

        // Decode ahead for every stream voice before the mix reads it.
        for (VoiceSlot& slot : impl.voices)
        {
            if (slot.stream != nullptr)
            {
                impl.ScheduleFill(*slot.stream);
            }
        }
        for (Impl::DyingVoice& dying : impl.dyingVoices)
        {
            if (dying.stream != nullptr)
            {
                impl.ScheduleFill(*dying.stream);
            }
        }

        if (impl.headless && deltaTime > 0.0f)
        {
            // Pump the mixer manually: headless mode advances in game time.
            impl.output->Pull(static_cast<u64>(static_cast<f64>(deltaTime) * impl.output->SampleRate()));
        }

        // Streams whose fill outlived their voice.
        for (usize i = impl.retiredStreams.Size(); i > 0; --i)
        {
            if (!impl.retiredStreams[i - 1]->Filling())
            {
                impl.allocator->Delete(impl.retiredStreams[i - 1]);
                impl.retiredStreams.RemoveAt(i - 1);
            }
        }

        // Dying voices (faded steal): reap the ones whose fade completed.
        for (usize i = impl.dyingVoices.Size(); i > 0; --i)
        {
            if (!impl.output->IsPlaying(impl.dyingVoices[i - 1].voice))
            {
                impl.ReapDyingVoice(i - 1);
            }
        }

        // Reap: fades that completed, one-shots that reached their end. The same walk
        // glides every filtered voice's distance low-pass (covers one-shots and a
        // moving listener: voices the scene sync never repositions).
        for (VoiceSlot& slot : impl.voices)
        {
            if (slot.state != VoiceState::Free)
            {
                impl.UpdateVoiceLowpass(slot);
            }
            // Eased volume and pitch: held while the voice is paused, so a pause keeps its place.
            if (slot.state == VoiceState::Playing || slot.state == VoiceState::Stopping)
            {
                if (slot.volumeRamp.active)
                {
                    slot.volume = slot.volumeRamp.Advance(deltaTime);
                    const AudioClip* clip = slot.clip.Get();
                    impl.output->SetVolume(slot.voice, slot.volume * (clip != nullptr ? clip->gain : 1.0f));
                }
                if (slot.pitchRamp.active)
                {
                    slot.pitch = slot.pitchRamp.Advance(deltaTime);
                    impl.output->SetPitch(slot.voice, slot.pitch);
                }
            }
            if (slot.state == VoiceState::Stopping)
            {
                if (!impl.output->IsPlaying(slot.voice))
                {
                    impl.ReleaseSlot(slot);
                }
            }
            else if (slot.state == VoiceState::Playing && !slot.looping && impl.output->AtEnd(slot.voice))
            {
                impl.ReleaseSlot(slot);
            }
        }
    }

    VoiceHandle AudioEngine::Play(const RefPtr<AudioClip>& clip, const AudioPlayParams& params)
    {
        Impl& impl = *m_impl;
        AudioClip* clipPtr = clip.Get();
        if (!impl.engineInitialized || clipPtr == nullptr)
        {
            return {};
        }
        if (!clipPtr->stream && clipPtr->encodedData.IsEmpty())
        {
            return {};
        }
        if (clipPtr->stream && clipPtr->streamSource.Get() == nullptr)
        {
            return {};
        }

        // Recent-play dedupe: a same-clip play inside the window merges into the existing voice
        // instead of stacking (shotgun pellets, particle bursts). Opt-out plays (persistent
        // component sources) neither merge nor arm the window: a persistent voice must not swallow
        // later legitimate one-shots.
        if (params.allowDedupe)
        {
            if (DedupeEntry* recent = impl.recentPlays.Find(clipPtr))
            {
                if (impl.timeSeconds - recent->time < impl.settings.dedupeWindowSeconds && impl.Resolve(recent->handle) != nullptr)
                {
                    return recent->handle;
                }
            }
        }

        // A streamed clip, and one kept compressed, decode ahead of the voice; the rest decode
        // whole before it plays.
        const bool decodesAhead = clipPtr->stream || clipPtr->keepCompressed;
        const bool spatial = params.spatial && impl.features.spatial;
        if (params.spatial && !impl.features.spatial)
        {
            impl.Lacks(1u << 3, u8"3D voices");
        }
        const bool wantMonoDownmix = spatial && clipPtr->channels > 1 && !decodesAhead;
        if (spatial && clipPtr->channels > 1)
        {
            // Mono guard: 3D wants mono, so warn once and downmix in-memory clips; streamed stereo
            // spatializes as is (reimport it with force-mono).
            if (decodesAhead)
            {
                if (!impl.warnedStreamStereoSpatial)
                {
                    impl.warnedStreamStereoSpatial = true;
                    LOG_WARNING(u8"Audio", u8"spatializing a STREAMED multi-channel clip - reimport with "
                                           u8"force-mono for correct 3D imaging (warned once)");
                }
            }
            else if (!impl.warnedMonoDownmix)
            {
                impl.warnedMonoDownmix = true;
                LOG_WARNING(u8"Audio", u8"spatializing a multi-channel clip - downmixing to mono at play; "
                                       u8"reimport with force-mono to avoid the runtime cost (warned once)");
            }
        }

        // What the voice plays: a buffer of the decoded clip, or a stream decoding it ahead.
        AudioVoiceDesc desc;
        desc.spatial = spatial;
        EngineStream* stream = nullptr;
        if (decodesAhead)
        {
            if (!impl.features.streams)
            {
                impl.Lacks(1u << 4, u8"stream voices (streamed and compressed clips)");
                return {};
            }
            stream = impl.allocator->New<EngineStream>();
            stream->stream = MakeUnique<AudioPcmStream>(*impl.allocator, *impl.allocator);
            if (!stream->stream->Open(*clipPtr))
            {
                impl.allocator->Delete(stream);
                LOG_WARNING(u8"Audio", u8"clip failed to decode - not playable");
                return {};
            }
            desc.stream = stream->stream.Get();
        }
        else
        {
            RegisteredClip* registered = impl.EnsureRegistered(clip, wantMonoDownmix);
            if (registered == nullptr)
            {
                return {};
            }
            desc.buffer = wantMonoDownmix && registered->monoBuffer.IsValid() ? registered->monoBuffer : registered->buffer;
        }

        const usize slotIndex = impl.AcquireSlot(clipPtr->stream, params.priority);
        if (slotIndex >= impl.voices.Size())
        {
            impl.RetireStream(stream);
            return {};
        } // pool full of higher priority
        VoiceSlot& slot = impl.voices[slotIndex];

        // Named-bus addressing: a known custom bus overrides the enum bus. Unknown names warn once
        // and fall back, so a typo in content never silences a game. A scene group's voice belongs
        // to the scene's run; a scene-less voice to its own.
        u64 runGroup = params.runGroup;
        if (params.sceneGroup != 0)
        {
            SceneGroupData** sceneData = impl.sceneGroups.Find(params.sceneGroup);
            runGroup = (sceneData != nullptr) ? (*sceneData)->runGroup : 0;
        }
        AudioNodeId group = impl.GroupFor(params.sceneGroup, runGroup, params.bus);
        i32 customBusIndex = -1;
        if (!params.busName.IsEmpty())
        {
            customBusIndex = impl.FindCustomBus(params.busName.AsView());
            if (customBusIndex >= 0 && impl.customBuses[static_cast<usize>(customBusIndex)]->group.IsValid())
            {
                group = impl.CustomGroupFor(params.sceneGroup, runGroup, customBusIndex);
            }
            else
            {
                customBusIndex = -1;
                if (!impl.warnedUnknownBusName)
                {
                    impl.warnedUnknownBusName = true;
                    LOG_WARNING(u8"Audio",
                                u8"play addressed unknown custom bus '{}' - using the fixed bus "
                                u8"(warned once)",
                                params.busName);
                }
            }
        }
        slot.voice = impl.output->CreateVoice(desc);
        if (!slot.voice.IsValid())
        {
            impl.RetireStream(stream);
            LOG_WARNING(u8"Audio", u8"voice init failed for clip");
            return {};
        }
        slot.stream = stream;
        if (group.IsValid())
        {
            (void)impl.output->Connect(slot.voice, 0, group);
        }
        slot.state = params.startPaused ? VoiceState::Paused : VoiceState::Playing;
        slot.priority = params.priority;
        slot.started = ++impl.playSerial;
        slot.spatial = spatial;
        slot.position = params.position;
        slot.volume = params.volume;
        slot.pitch = params.pitch;
        slot.volumeRamp = {};
        slot.pitchRamp = {};
        slot.bus = params.bus;
        slot.customBusName = customBusIndex >= 0 ? String(params.busName.AsView()) : String{};
        slot.sceneGroup = params.sceneGroup;
        slot.runGroup = runGroup;
        slot.clip = clip;
        slot.looping = params.loop || clipPtr->loop;

        // Distance low-pass: splice a filter between the voice and its group. Wholly per-voice;
        // 0 Hz = no node (the voice feeds its group directly).
        if (spatial && params.distanceLowpassHz > 0.0f && group.IsValid())
        {
            if (!impl.features.filters)
            {
                impl.Lacks(1u << 1, u8"filters (bus effects, the distance low-pass)");
            }
            else
            {
                const AudioNodeId lowpass = impl.output->CreateFilter(AudioFilterKind::Lowpass, impl.OpenCutoffHz());
                if (lowpass.IsValid() && impl.output->Connect(lowpass, 0, group) && impl.output->Connect(slot.voice, 0, lowpass))
                {
                    slot.lowpass = lowpass;
                    slot.lowpassFloorHz = params.distanceLowpassHz;
                    slot.lowpassMinDistance = params.minDistance;
                    slot.lowpassMaxDistance = params.maxDistance;
                    slot.lowpassCutoffHz = 0.0f; // forces the first mapping to land
                }
                else if (lowpass.IsValid())
                {
                    impl.output->DestroyNode(lowpass);
                    (void)impl.output->Connect(slot.voice, 0, group);
                }
            }
        }

        // Per-voice reverb send: splice a splitter at the end of the chain. Out 0 stays the dry
        // route into the group; out 1 (gain = reverbSend) feeds the scene's wet-only send reverb
        // in parallel. Scene-group voices only (the send reverb is per-scene); failure just plays
        // dry.
        if (params.reverbSend > 0.0f && params.sceneGroup != 0 && group.IsValid())
        {
            if (!impl.features.splitters)
            {
                impl.Lacks(1u << 5, u8"splitters (the reverb send)");
            }
            else if (EngineReverb* sendReverb = impl.EnsureSceneSendReverb(params.sceneGroup))
            {
                const f32 send = Clamp(params.reverbSend, 0.0f, 1.0f);
                const AudioNodeId tail = slot.lowpass.IsValid() ? slot.lowpass : slot.voice;
                const AudioNodeId splitter = impl.output->CreateSplitter();
                if (splitter.IsValid() && impl.output->Connect(splitter, 0, group) &&
                    impl.output->Connect(splitter, 1, sendReverb->node) && impl.output->Connect(tail, 0, splitter))
                {
                    impl.output->SetOutputGain(splitter, 1, send);
                    slot.splitter = splitter;
                    slot.reverbSend = send;
                }
                else if (splitter.IsValid())
                {
                    impl.output->DestroyNode(splitter);
                    (void)impl.output->Connect(tail, 0, group);
                }
            }
        }

        impl.output->SetVolume(slot.voice, params.volume * clipPtr->gain);
        impl.output->SetPitch(slot.voice, params.pitch);
        const u64 loopEnd = clipPtr->loopEndFrame > 0 ? clipPtr->loopEndFrame : 0;
        if (stream != nullptr)
        {
            stream->stream->SetLooping(slot.looping);
            stream->stream->SetLoopPoints(clipPtr->loopStartFrame, loopEnd);
        }
        else
        {
            impl.output->SetLooping(slot.voice, slot.looping);
            if (slot.looping && (clipPtr->loopStartFrame > 0 || clipPtr->loopEndFrame > 0))
            {
                impl.output->SetLoopPoints(slot.voice, clipPtr->loopStartFrame, loopEnd);
            }
        }

        if (spatial)
        {
            AudioSpatialParams spatialParams;
            spatialParams.attenuationModel = params.attenuationModel;
            spatialParams.minDistance = params.minDistance;
            spatialParams.maxDistance = params.maxDistance;
            spatialParams.rolloff = params.rolloff;
            spatialParams.dopplerFactor = params.dopplerFactor;
            if (params.coneInnerAngleDegrees < 360.0f || params.coneOuterAngleDegrees < 360.0f)
            {
                spatialParams.coneInnerRadians = params.coneInnerAngleDegrees * kDegreesToRadians;
                spatialParams.coneOuterRadians = params.coneOuterAngleDegrees * kDegreesToRadians;
                spatialParams.coneOuterGain = params.coneOuterGain;
            }
            impl.output->SetSpatialParams(slot.voice, spatialParams);
            impl.output->SetPosition(slot.voice, params.position, params.velocity);
        }
        else
        {
            impl.output->SetPan(slot.voice, params.pan);
        }

        if (params.startSeconds > 0.0f)
        {
            impl.SeekSlot(slot, params.startSeconds);
        }
        // A stream's first blocks are decoded now, so the voice has them when it starts.
        if (stream != nullptr && !stream->Filling())
        {
            stream->stream->Fill();
        }
        // A paused scene or run halts its group nodes, custom-bus children included, so a voice
        // started beneath one waits in place like every other voice there.
        if (!params.startPaused)
        {
            impl.output->Start(slot.voice, 0);
        }

        slot.handle = impl.handles.Allocate(static_cast<u32>(slotIndex));
        const VoiceHandle handle = slot.handle;
        if (params.allowDedupe)
        {
            impl.recentPlays.InsertOrAssign(static_cast<void*>(clipPtr), DedupeEntry{impl.timeSeconds, handle});
        }
        return handle;
    }

    void AudioEngine::Stop(VoiceHandle handle)
    {
        Stop(handle, 0.0f);
    }

    void AudioEngine::Stop(VoiceHandle handle, f32 fadeSeconds)
    {
        VoiceSlot* slot = m_impl->Resolve(handle);
        if (slot == nullptr)
        {
            return;
        }
        if (slot->state == VoiceState::Paused)
        {
            m_impl->ReleaseSlot(*slot); // already silent: no fade needed
            return;
        }
        if (slot->state != VoiceState::Stopping)
        {
            const u64 fadeMs = Max(static_cast<u64>(Max(fadeSeconds, 0.0f) * 1000.0f + 0.5f),
                                   m_impl->FadeMilliseconds());
            m_impl->output->Stop(slot->voice, fadeMs);
            slot->state = VoiceState::Stopping;
        }
    }

    // ---- music: one tracked voice on the Music bus, cross-faded ----

    VoiceHandle AudioEngine::PlayMusic(const RefPtr<AudioClip>& clip, f32 crossFadeSeconds,
                                       f32 volume, u64 runGroup)
    {
        Impl& impl = *m_impl;
        const u64 fadeMs = static_cast<u64>(Max(crossFadeSeconds, 0.0f) * 1000.0f + 0.5f);
        RunGroupData* run = impl.FindRun(runGroup);
        VoiceHandle& slotHandle = (run != nullptr) ? run->musicVoice : impl.musicVoice;

        // Fade the incumbent out over the same window the newcomer fades in.
        if (VoiceSlot* current = impl.Resolve(slotHandle))
        {
            if (current->state != VoiceState::Stopping)
            {
                impl.output->Stop(current->voice, fadeMs);
                current->state = VoiceState::Stopping;
            }
        }
        slotHandle = VoiceHandle{};

        AudioPlayParams params;
        params.bus = AudioBus::Music;
        params.loop = true; // music loops unless the clip says otherwise anyway
        params.volume = volume;
        params.allowDedupe = false; // replaying the same track restarts it
        params.runGroup = (run != nullptr) ? runGroup : 0;
        const VoiceHandle handle = Play(clip, params);
        if (VoiceSlot* slot = impl.Resolve(handle); slot != nullptr && fadeMs > 0)
        {
            impl.output->FadeIn(slot->voice, fadeMs);
        }
        slotHandle = handle; // run data is heap-held: Play never moves it
        return handle;
    }

    void AudioEngine::StopMusic(f32 fadeSeconds, u64 runGroup)
    {
        Impl& impl = *m_impl;
        RunGroupData* run = impl.FindRun(runGroup);
        VoiceHandle& slotHandle = (run != nullptr) ? run->musicVoice : impl.musicVoice;
        if (VoiceSlot* slot = impl.Resolve(slotHandle))
        {
            if (slot->state != VoiceState::Stopping)
            {
                const u64 fadeMs = static_cast<u64>(Max(fadeSeconds, 0.0f) * 1000.0f + 0.5f);
                impl.output->Stop(slot->voice, fadeMs);
                slot->state = VoiceState::Stopping;
            }
        }
        slotHandle = VoiceHandle{};
    }

    VoiceHandle AudioEngine::MusicVoice(u64 runGroup) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        return (run != nullptr) ? run->musicVoice : m_impl->musicVoice;
    }

    // ---- bus layout ----

    void AudioEngine::ApplyBusLayout(const AudioBusLayout& layout)
    {
        Impl& impl = *m_impl;
        if (!impl.engineInitialized)
        {
            return;
        }
        for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
        {
            const AudioBusSettings& settings = layout.buses[bus];
            SetBusVolume(static_cast<AudioBus>(bus), settings.volume);
            SetBusMuted(static_cast<AudioBus>(bus), settings.muted);
            impl.BuildBusEffects(bus, Span<const AudioBusEffectDesc>(settings.effects.Data(),
                                                                     settings.effects.Size()));
        }
        impl.RebuildCustomBuses(
            Span<const AudioNamedBus>(layout.customBuses.Data(), layout.customBuses.Size()));
    }

    // ---- named custom buses ----

    bool AudioEngine::HasNamedBus(StringView name) const
    {
        return m_impl->FindCustomBus(name) >= 0;
    }

    u32 AudioEngine::NamedBusCount() const { return static_cast<u32>(m_impl->customBuses.Size()); }

    void AudioEngine::SetNamedBusVolume(StringView name, f32 volume)
    {
        const i32 index = m_impl->FindCustomBus(name);
        if (index < 0)
        {
            return;
        }
        CustomBusData& bus = *m_impl->customBuses[static_cast<usize>(index)];
        bus.volume = volume < 0.0f ? 0.0f : volume;
        if (bus.group.IsValid() && !bus.muted)
        {
            m_impl->output->SetVolume(bus.group, bus.volume);
        }
    }

    f32 AudioEngine::NamedBusVolume(StringView name) const
    {
        const i32 index = m_impl->FindCustomBus(name);
        return index >= 0 ? m_impl->customBuses[static_cast<usize>(index)]->volume : 0.0f;
    }

    void AudioEngine::SetNamedBusMuted(StringView name, bool muted)
    {
        const i32 index = m_impl->FindCustomBus(name);
        if (index < 0)
        {
            return;
        }
        CustomBusData& bus = *m_impl->customBuses[static_cast<usize>(index)];
        bus.muted = muted;
        if (bus.group.IsValid())
        {
            m_impl->output->SetVolume(bus.group, muted ? 0.0f : bus.volume);
        }
    }

    bool AudioEngine::NamedBusMuted(StringView name) const
    {
        const i32 index = m_impl->FindCustomBus(name);
        return index >= 0 && m_impl->customBuses[static_cast<usize>(index)]->muted;
    }

    u32 AudioEngine::NamedBusEffectCount(StringView name) const
    {
        const i32 index = m_impl->FindCustomBus(name);
        return index >= 0 ? static_cast<u32>(
                                m_impl->customBuses[static_cast<usize>(index)]->effects.Size())
                          : 0u;
    }

    u32 AudioEngine::BusEffectCount(AudioBus bus) const
    {
        const usize index = static_cast<usize>(bus);
        if (index >= static_cast<usize>(AudioBus::Count))
        {
            return 0;
        }
        return static_cast<u32>(m_impl->busEffects[index].Size());
    }

    void AudioEngine::StopAll()
    {
        for (usize i = 0; i < m_impl->voices.Size(); ++i)
        {
            if (m_impl->voices[i].state != VoiceState::Free)
            {
                Stop(m_impl->HandleFor(i));
            }
        }
    }

    void AudioEngine::SetPaused(VoiceHandle handle, bool paused)
    {
        VoiceSlot* slot = m_impl->Resolve(handle);
        if (slot == nullptr || slot->state == VoiceState::Stopping)
        {
            return;
        }
        if (paused && slot->state == VoiceState::Playing)
        {
            m_impl->output->Stop(slot->voice, m_impl->FadeMilliseconds());
            slot->state = VoiceState::Paused;
        }
        else if (!paused && slot->state == VoiceState::Paused)
        {
            m_impl->output->Start(slot->voice, m_impl->FadeMilliseconds());
            slot->state = VoiceState::Playing;
        }
    }

    void AudioEngine::SeekVoice(VoiceHandle handle, f32 seconds)
    {
        VoiceSlot* slot = m_impl->Resolve(handle);
        if (slot == nullptr || !slot->voice.IsValid())
        {
            return;
        }
        m_impl->SeekSlot(*slot, seconds);
    }

    bool AudioEngine::IsPlaying(VoiceHandle handle) const
    {
        const VoiceSlot* slot = m_impl->Resolve(handle);
        return slot != nullptr && slot->state == VoiceState::Playing;
    }

    bool AudioEngine::IsValidHandle(VoiceHandle handle) const
    {
        return m_impl->Resolve(handle) != nullptr;
    }

    bool AudioEngine::GetVoiceStatus(VoiceHandle handle, VoiceStatus& out) const
    {
        const VoiceSlot* slot = m_impl->Resolve(handle);
        if (slot == nullptr)
        {
            out = VoiceStatus{};
            return false;
        }
        out.active = true;
        out.playing = slot->state == VoiceState::Playing;
        out.paused = slot->state == VoiceState::Paused;
        out.stopping = slot->state == VoiceState::Stopping;
        out.spatial = slot->spatial;
        out.volume = slot->volume;
        out.pitch = slot->pitch;
        out.bus = slot->bus;
        out.busName = String(slot->customBusName.AsView());
        out.priority = slot->priority;
        out.position = slot->position;
        out.lowpassCutoffHz = slot->lowpassCutoffHz;
        out.cursorSeconds = m_impl->SlotCursorSeconds(*slot);
        out.reverbSend = slot->reverbSend;
        return true;
    }

    void AudioEngine::SetVoiceReverbSend(VoiceHandle handle, f32 send)
    {
        VoiceSlot* slot = m_impl->Resolve(handle);
        if (slot == nullptr || !slot->splitter.IsValid())
        {
            return;
        }
        slot->reverbSend = Clamp(send, 0.0f, 1.0f);
        m_impl->output->SetOutputGain(slot->splitter, 1, slot->reverbSend);
    }

    void AudioEngine::SetVoiceVolume(VoiceHandle handle, f32 volume, f32 seconds)
    {
        if (VoiceSlot* slot = m_impl->Resolve(handle))
        {
            volume = Max(volume, 0.0f);
            if (seconds > 0.0f)
            {
                slot->volumeRamp.Start(slot->volume, volume, seconds);
                return;
            }
            slot->volumeRamp = {};
            slot->volume = volume;
            const AudioClip* clip = slot->clip.Get();
            m_impl->output->SetVolume(slot->voice, volume * (clip != nullptr ? clip->gain : 1.0f));
        }
    }

    void AudioEngine::SetVoicePitch(VoiceHandle handle, f32 pitch, f32 seconds)
    {
        if (VoiceSlot* slot = m_impl->Resolve(handle))
        {
            pitch = Max(pitch, 0.01f); // a rate of 0 would stall the voice for good
            if (seconds > 0.0f)
            {
                slot->pitchRamp.Start(slot->pitch, pitch, seconds);
                return;
            }
            slot->pitchRamp = {};
            slot->pitch = pitch;
            m_impl->output->SetPitch(slot->voice, pitch);
        }
    }

    void AudioEngine::SetVoicePan(VoiceHandle handle, f32 pan)
    {
        if (VoiceSlot* slot = m_impl->Resolve(handle))
        {
            m_impl->output->SetPan(slot->voice, pan);
        }
    }

    void AudioEngine::SetVoiceLooping(VoiceHandle handle, bool loop)
    {
        if (VoiceSlot* slot = m_impl->Resolve(handle))
        {
            m_impl->SetSlotLooping(*slot, loop);
        }
    }

    void AudioEngine::SetVoicePosition(VoiceHandle handle, Float3 position, Float3 velocity)
    {
        if (VoiceSlot* slot = m_impl->Resolve(handle))
        {
            slot->position = position;
            m_impl->output->SetPosition(slot->voice, position, velocity);
        }
    }

    usize AudioEngine::ActiveVoiceCount() const
    {
        usize count = 0;
        for (const VoiceSlot& slot : m_impl->voices)
        {
            if (slot.state != VoiceState::Free)
            {
                ++count;
            }
        }
        return count;
    }

    void AudioEngine::ActiveVoices(Array<VoiceHandle>& out) const
    {
        for (usize i = 0; i < m_impl->voices.Size(); ++i)
        {
            if (m_impl->voices[i].state != VoiceState::Free)
            {
                out.PushBack(m_impl->HandleFor(i));
            }
        }
    }

    usize AudioEngine::DyingVoiceCount() const { return m_impl->dyingVoices.Size(); }

    bool AudioEngine::HasFreeVoiceFor(const RefPtr<AudioClip>& clip) const
    {
        return clip.Get() != nullptr && m_impl->HasFreeSlot(clip->stream);
    }

    bool AudioEngine::HasFreeVoice(bool streamPool) const { return m_impl->HasFreeSlot(streamPool); }

    void AudioEngine::SetListenerTransform(Float3 position, Float3 forward, Float3 up,
                                           Float3 velocity)
    {
        SetListenerTransformIndexed(0, position, forward, up, velocity);
    }

    void AudioEngine::SetListenerTransformIndexed(u32 index, Float3 position, Float3 forward,
                                                  Float3 up, Float3 velocity)
    {
        Impl& impl = *m_impl;
        if (!impl.engineInitialized || index >= impl.output->ListenerCount())
        {
            return;
        }
        // The steal-farthest heuristic and the distance low-pass track listener 0 (primary).
        if (index == 0)
        {
            impl.listenerPosition = position;
        }
        impl.output->SetListener(index, position, forward, up, velocity);
    }

    void AudioEngine::SetListenerEnabled(u32 index, bool enabled)
    {
        Impl& impl = *m_impl;
        if (!impl.engineInitialized || index >= impl.output->ListenerCount())
        {
            return;
        }
        impl.output->SetListenerEnabled(index, enabled);
    }

    u32 AudioEngine::ListenerCount() const
    {
        return m_impl->engineInitialized ? m_impl->output->ListenerCount() : 0;
    }

    void AudioEngine::SetMasterVolume(f32 volume)
    {
        Impl& impl = *m_impl;
        impl.masterVolume = volume < 0.0f ? 0.0f : volume;
        if (impl.engineInitialized)
        {
            impl.output->SetMasterVolume(impl.masterVolume);
        }
    }

    f32 AudioEngine::MasterVolume() const { return m_impl->masterVolume; }

    void AudioEngine::SetBusVolume(AudioBus bus, f32 volume)
    {
        Impl& impl = *m_impl;
        const usize index = static_cast<usize>(bus);
        if (index >= static_cast<usize>(AudioBus::Count))
        {
            return;
        }
        impl.busVolume[index] = volume < 0.0f ? 0.0f : volume;
        if (impl.busGroups[index].IsValid() && !impl.busMuted[index])
        {
            impl.output->SetVolume(impl.busGroups[index], impl.busVolume[index]);
        }
    }

    f32 AudioEngine::BusVolume(AudioBus bus) const
    {
        const usize index = static_cast<usize>(bus);
        return index < static_cast<usize>(AudioBus::Count) ? m_impl->busVolume[index] : 0.0f;
    }

    void AudioEngine::SetBusMuted(AudioBus bus, bool muted)
    {
        Impl& impl = *m_impl;
        const usize index = static_cast<usize>(bus);
        if (index >= static_cast<usize>(AudioBus::Count))
        {
            return;
        }
        impl.busMuted[index] = muted;
        if (impl.busGroups[index].IsValid())
        {
            impl.output->SetVolume(impl.busGroups[index], muted ? 0.0f : impl.busVolume[index]);
        }
    }

    bool AudioEngine::BusMuted(AudioBus bus) const
    {
        const usize index = static_cast<usize>(bus);
        return index < static_cast<usize>(AudioBus::Count) && m_impl->busMuted[index];
    }

    u64 AudioEngine::CreateSceneGroup(u64 runGroup)
    {
        Impl& impl = *m_impl;
        if (!impl.engineInitialized)
        {
            return 0;
        }
        const u64 id = impl.nextSceneGroupId++;
        SceneGroupData* data = impl.allocator->New<SceneGroupData>();
        data->runGroup = (impl.FindRun(runGroup) != nullptr) ? runGroup : 0;
        impl.sceneGroups.InsertOrAssign(id, data);
        return id;
    }

    // ---------------- run groups ----------------

    u64 AudioEngine::CreateRunGroup()
    {
        Impl& impl = *m_impl;
        if (!impl.engineInitialized)
        {
            return 0;
        }
        const u64 id = impl.nextRunGroupId++;
        impl.runGroups.InsertOrAssign(id, impl.allocator->New<RunGroupData>());
        return id;
    }

    void AudioEngine::DestroyRunGroup(u64 runGroup)
    {
        if (runGroup != 0)
        {
            m_impl->DestroyRunGroupData(runGroup);
        }
    }

    void AudioEngine::StopRunGroup(u64 runGroup, f32 fadeSeconds)
    {
        Impl& impl = *m_impl;
        RunGroupData* run = impl.FindRun(runGroup);
        if (run == nullptr)
        {
            return;
        }
        const u64 fadeMs = static_cast<u64>(Max(fadeSeconds, 0.0f) * 1000.0f + 0.5f);
        for (VoiceSlot& slot : impl.voices)
        {
            if (slot.state == VoiceState::Free || slot.runGroup != runGroup)
            {
                continue;
            }
            if (slot.state == VoiceState::Paused)
            {
                impl.ReleaseSlot(slot); // silent already
            }
            else if (slot.state != VoiceState::Stopping)
            {
                impl.output->Stop(slot.voice, fadeMs);
                slot.state = VoiceState::Stopping;
            }
        }
        run->musicVoice = VoiceHandle{};
        // A paused run's group nodes are halted, so its voices' fades would never land: resume
        // the groups (silently, the voices are fading) so the reap can finish.
        if (run->paused)
        {
            SetRunGroupPaused(runGroup, false);
        }
    }

    void AudioEngine::SetRunGroupPaused(u64 runGroup, bool paused)
    {
        Impl& impl = *m_impl;
        RunGroupData* run = impl.FindRun(runGroup);
        if (run == nullptr || run->paused == paused)
        {
            return;
        }
        run->paused = paused;
        for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
        {
            // Halting the run's group freezes every voice beneath it in place, its scenes'
            // included (the same declick as a scene group's pause).
            if (run->group[bus].IsValid())
            {
                impl.SetGroupPaused(run->group[bus], paused);
            }
        }
        // Its children under the custom buses halt the same way.
        for (CustomBusData* bus : impl.customBuses)
        {
            if (const AudioNodeId* child = bus->runChildren.Find(runGroup))
            {
                impl.SetGroupPaused(*child, paused);
            }
        }
    }

    bool AudioEngine::IsRunGroupPaused(u64 runGroup) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        return run != nullptr && run->paused;
    }

    void AudioEngine::SetRunGroupMuted(u64 runGroup, bool muted)
    {
        if (RunGroupData* run = m_impl->FindRun(runGroup))
        {
            run->muted = muted; // Update ramps muteFactor toward it
        }
    }

    bool AudioEngine::IsRunGroupMuted(u64 runGroup) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        return run != nullptr && run->muted;
    }

    void AudioEngine::SetRunGroupVolume(u64 runGroup, f32 volume)
    {
        if (RunGroupData* run = m_impl->FindRun(runGroup))
        {
            run->volume = Max(volume, 0.0f);
            m_impl->ApplyRunGains(runGroup, *run);
        }
    }

    void AudioEngine::SetRunBusVolume(u64 runGroup, AudioBus bus, f32 volume)
    {
        RunGroupData* run = m_impl->FindRun(runGroup);
        if (run == nullptr || static_cast<usize>(bus) >= static_cast<usize>(AudioBus::Count))
        {
            return;
        }
        run->busGain[static_cast<usize>(bus)] = Max(volume, 0.0f);
        m_impl->ApplyRunGains(runGroup, *run);
    }

    f32 AudioEngine::RunBusVolume(u64 runGroup, AudioBus bus) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        if (run == nullptr || static_cast<usize>(bus) >= static_cast<usize>(AudioBus::Count))
        {
            return 1.0f;
        }
        return run->busGain[static_cast<usize>(bus)];
    }

    void AudioEngine::SetRunBusMuted(u64 runGroup, AudioBus bus, bool muted)
    {
        RunGroupData* run = m_impl->FindRun(runGroup);
        if (run == nullptr || static_cast<usize>(bus) >= static_cast<usize>(AudioBus::Count))
        {
            return;
        }
        run->busMuted[static_cast<usize>(bus)] = muted;
        m_impl->ApplyRunGains(runGroup, *run);
    }

    bool AudioEngine::RunBusMuted(u64 runGroup, AudioBus bus) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        return run != nullptr && static_cast<usize>(bus) < static_cast<usize>(AudioBus::Count) &&
               run->busMuted[static_cast<usize>(bus)];
    }

    void AudioEngine::SetRunNamedBusVolume(u64 runGroup, StringView name, f32 volume)
    {
        if (RunGroupData* run = m_impl->FindRun(runGroup))
        {
            run->EnsureNamed(name).gain = Max(volume, 0.0f);
            m_impl->ApplyRunGains(runGroup, *run);
        }
    }

    f32 AudioEngine::RunNamedBusVolume(u64 runGroup, StringView name) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        const RunGroupData::NamedGain* named = run != nullptr ? run->FindNamed(name) : nullptr;
        return named != nullptr ? named->gain : 1.0f;
    }

    void AudioEngine::SetRunNamedBusMuted(u64 runGroup, StringView name, bool muted)
    {
        if (RunGroupData* run = m_impl->FindRun(runGroup))
        {
            run->EnsureNamed(name).muted = muted;
            m_impl->ApplyRunGains(runGroup, *run);
        }
    }

    bool AudioEngine::RunNamedBusMuted(u64 runGroup, StringView name) const
    {
        const RunGroupData* run = m_impl->FindRun(runGroup);
        const RunGroupData::NamedGain* named = run != nullptr ? run->FindNamed(name) : nullptr;
        return named != nullptr && named->muted;
    }

    void AudioEngine::DestroySceneGroup(u64 sceneGroup)
    {
        if (sceneGroup != 0)
        {
            m_impl->DestroySceneGroupData(sceneGroup);
        }
    }

    void AudioEngine::SetSceneGroupPaused(u64 sceneGroup, bool paused)
    {
        Impl& impl = *m_impl;
        SceneGroupData** data = impl.sceneGroups.Find(sceneGroup);
        if (data == nullptr || (*data)->paused == paused)
        {
            return;
        }
        (*data)->paused = paused;
        for (usize bus = 0; bus < static_cast<usize>(AudioBus::Count); ++bus)
        {
            // Halting the scene's group freezes every voice routed through it in place.
            if ((*data)->group[bus].IsValid())
            {
                impl.SetGroupPaused((*data)->group[bus], paused);
            }
        }
        // Its children under the custom buses halt the same way (a voice on a named bus routes
        // through the scene's child of that bus).
        for (CustomBusData* bus : impl.customBuses)
        {
            if (const AudioNodeId* child = bus->sceneChildren.Find(sceneGroup))
            {
                impl.SetGroupPaused(*child, paused);
            }
        }
    }

    bool AudioEngine::IsSceneGroupPaused(u64 sceneGroup) const
    {
        SceneGroupData** data = m_impl->sceneGroups.Find(sceneGroup);
        return data != nullptr && (*data)->paused;
    }

    void AudioEngine::SetSceneReverb(u64 sceneGroup, const AudioReverbParams& params)
    {
        Impl& impl = *m_impl;
        SceneGroupData** found = impl.sceneGroups.Find(sceneGroup);
        if (found == nullptr)
        {
            return;
        }
        SceneGroupData& data = **found;
        if (data.reverb == nullptr)
        {
            if (params.wet <= 0.0f)
            {
                data.reverbWet = 0.0f;
                return;
            } // nothing to build
            // Splice on the scene's Effects child group: the group feeds the reverb, which
            // feeds the Effects bus.
            const AudioNodeId group = impl.GroupFor(sceneGroup, 0, AudioBus::Effects);
            if (!group.IsValid() || group == impl.busGroups[static_cast<usize>(AudioBus::Effects)])
            {
                return; // no per-scene child group available
            }
            data.reverb = impl.CreateReverb(params);
            if (data.reverb == nullptr)
            {
                return;
            }
            (void)impl.output->Connect(data.reverb->node, 0, impl.busGroups[static_cast<usize>(AudioBus::Effects)]);
            (void)impl.output->Connect(group, 0, data.reverb->node);
        }
        else
        {
            data.reverb->state.SetParams(params);
        }
        data.reverbWet = Clamp(params.wet, 0.0f, 1.0f);
        if (data.reverb != nullptr)
        {
            AudioReverbParams applied = params;
            applied.wet = data.reverbWet;
            data.reverb->state.SetParams(applied);
        }
        // The per-voice send reverb shares the room character but stays wet-only and
        // fully open: the send level lives on each voice's splitter.
        if (data.sendReverb != nullptr)
        {
            AudioReverbParams sendParams = params;
            sendParams.wet = 1.0f;
            sendParams.dry = 0.0f;
            data.sendReverb->state.SetParams(sendParams);
        }
    }

    f32 AudioEngine::SceneReverbWet(u64 sceneGroup) const
    {
        SceneGroupData** data = m_impl->sceneGroups.Find(sceneGroup);
        return data != nullptr ? (*data)->reverbWet : 0.0f;
    }

    void AudioEngine::StopSceneGroup(u64 sceneGroup)
    {
        if (sceneGroup == 0)
        {
            return;
        }
        for (usize i = 0; i < m_impl->voices.Size(); ++i)
        {
            if (m_impl->voices[i].state != VoiceState::Free &&
                m_impl->voices[i].sceneGroup == sceneGroup)
            {
                Stop(m_impl->HandleFor(i));
            }
        }
    }
}

namespace foundation::audio
{
    REFLECT_MEMBERS(AudioSettings, "rtti::audio")
    {
        builder.DataVersion(1);
        builder.Property<&AudioSettings::defaultBusLayoutId>("defaultBusLayoutId")
            .PropAttribute(foundation::settings::kSettingLabelAttribute, String(u8"Default bus layout"))
            .PropAttribute(foundation::settings::kSettingAssetTypeAttribute, String(u8"AudioBusLayoutAsset"))
            .PropAttribute(foundation::settings::kSettingEmptyTextAttribute, String(u8"(built-in)"));
    }

    void RegisterAudioSettingsType()
    {
        GlobalTypeRegistry().Register(AudioSettings::StaticType());
        RegisterSerializable<AudioSettings>();
    }
}
