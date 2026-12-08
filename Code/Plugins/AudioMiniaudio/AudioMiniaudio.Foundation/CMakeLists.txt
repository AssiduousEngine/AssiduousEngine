# AudioMiniaudio.Foundation (Plugins::AudioMiniaudio.Foundation) - `foundation.audio.miniaudio`: the
# miniaudio audio backend, an IAudioOutput over an ma_engine. Not a part: the Engine part registers it. The engine decodes every clip (foundation.audio.codec), so this
# miniaudio is built without its decoders, encoders or resource manager. miniaudio is private.
util_add_plugin_library()
target_link_libraries(${PLUGIN_LIBRARY}
    PUBLIC Foundation::Core Foundation::Policy Foundation::Audio.Backend
    PRIVATE ThirdParty::Miniaudio)
# Both units see the same miniaudio: its structs differ with these.
target_compile_definitions(${PLUGIN_LIBRARY} PRIVATE MA_NO_DECODING MA_NO_ENCODING MA_NO_RESOURCE_MANAGER MA_NO_GENERATION)

target_sources(${PLUGIN_LIBRARY}
    PRIVATE
        MiniaudioBackend.cpp # the backend: all of the mixer's miniaudio contact
        MiniaudioImpl.cpp    # plain TU: MINIAUDIO_IMPLEMENTATION, compiled once
    PUBLIC
        FILE_SET audio_miniaudio_modules TYPE CXX_MODULES FILES AudioMiniaudio.cppm)

# Vendored implementation code builds without our -Werror strictness. Spelled per compiler:
# passing the GNU-style flag to cl gets it read as /Wno-error and rejected outright
# (D8021: invalid numeric argument), which fails the TU instead of relaxing it.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set_source_files_properties(MiniaudioImpl.cpp PROPERTIES COMPILE_OPTIONS "-Wno-error")
elseif(MSVC)
    set_source_files_properties(MiniaudioImpl.cpp PROPERTIES COMPILE_OPTIONS "/WX-")
endif()
