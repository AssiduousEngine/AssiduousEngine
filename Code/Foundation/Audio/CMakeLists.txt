# Foundation::Audio - `foundation.audio`: the engine's mixer over an audio backend
# (foundation.audio.backend, whose active backend it opens), clips, cues and the reverb. No library
# in it: a backend (foundation.audio.miniaudio) plays it, and the codec decodes its clips.
util_add_engine_library(Audio ALIAS Foundation::Audio)
target_link_libraries(Audio
    PUBLIC Foundation::Core Foundation::Policy Foundation::Audio.Codec Foundation::Audio.Backend)

target_sources(Audio
    PRIVATE
        AudioEngineImpl.cpp # the engine's mixer over an IAudioOutput
    PUBLIC
        FILE_SET audio_modules TYPE CXX_MODULES FILES
            AudioModule.cppm
            AudioStream.cppm # internal: a clip decoded ahead of its voice
            AudioClip.cppm
            SoundCue.cppm
            AudioEngine.cppm
            AudioReverb.cppm)
