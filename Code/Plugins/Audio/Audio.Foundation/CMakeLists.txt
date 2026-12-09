# Audio.Foundation (Plugins::Audio.Foundation) - the audio plugin's types: the engine's mixer over a
# backend (`foundation.audio`: AudioEngine, clips, cues, the reverb) and the cooked clip, cue and bus
# layout records with their factories (`foundation.audio.resource`). Not a part: every part links it,
# and no host loads it. The backend interface it opens, foundation.audio.backend, and the codec it
# decodes with are the engine's, so a backend plugin needs nothing of this one.
util_add_plugin_library()
target_link_libraries(${PLUGIN_LIBRARY}
    PUBLIC Foundation::Core Foundation::Policy Foundation::Audio.Codec Foundation::Audio.Backend
           Foundation::Resource Foundation::Content Foundation::Settings)

target_sources(${PLUGIN_LIBRARY}
    PRIVATE
        AudioEngineImpl.cpp # the engine's mixer over an IAudioOutput
    PUBLIC
        FILE_SET audio_modules TYPE CXX_MODULES FILES
            AudioModule.cppm
            AudioStream.cppm # internal: a clip decoded ahead of its voice
            AudioClip.cppm
            SoundCue.cppm
            AudioEngine.cppm
            AudioReverb.cppm
            AudioSettings.cppm
            AudioResource.cppm) # foundation.audio.resource
