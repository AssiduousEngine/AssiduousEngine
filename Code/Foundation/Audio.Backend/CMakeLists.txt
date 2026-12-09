# Foundation::Audio.Backend - `foundation.audio.backend`: what the engine's mixer asks of an audio
# library (IAudioBackend, IAudioOutput's node graph, AudioFeatures) and the registry of backends. No
# library in it: a backend links it, and the audio plugin depends on a backend through its slot.
util_add_engine_library(Audio.Backend ALIAS Foundation::Audio.Backend)
target_link_libraries(Audio.Backend PUBLIC Foundation::Core Foundation::Policy)
target_sources(Audio.Backend
    PRIVATE
        AudioBackendsImpl.cpp # the registry, defined here so a shared build holds one
    PUBLIC
        FILE_SET audio_backend_modules TYPE CXX_MODULES FILES AudioBackend.cppm)
