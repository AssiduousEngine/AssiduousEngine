# Foundation::Audio.Codec - `foundation.audio.codec`: reading and writing audio containers (wav, ogg,
# mp3, flac) with no device: probe, decode to PCM, write WAV, waveform peaks. The cook, the editor's
# previews and every audio backend decode through it, so all hear the same samples. miniaudio's
# decoders are compiled privately here (MA_API static), so a backend's own miniaudio cannot clash
# with them; this library holds the one stb_vorbis.
util_add_engine_library(Audio.Codec ALIAS Foundation::Audio.Codec)
target_link_libraries(Audio.Codec
    PUBLIC Foundation::Core Foundation::Policy
    PRIVATE ThirdParty::Miniaudio)

target_sources(Audio.Codec
    PRIVATE
        AudioCodecImpl.cpp  # module implementation unit over the decoders below
        MiniaudioDecoders.cpp # plain TU: miniaudio's decoders and stb_vorbis, compiled once, private
    PUBLIC
        FILE_SET audio_codec_modules TYPE CXX_MODULES FILES AudioCodec.cppm)

target_include_directories(Audio.Codec PRIVATE ${CMAKE_SOURCE_DIR}/ThirdParty/stb ${CMAKE_CURRENT_SOURCE_DIR})

# Vendored implementation code builds without our -Werror strictness (spelled per compiler, as
# Foundation::Audio does for its miniaudio unit).
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set_source_files_properties(MiniaudioDecoders.cpp PROPERTIES COMPILE_OPTIONS "-Wno-error")
elseif(MSVC)
    set_source_files_properties(MiniaudioDecoders.cpp PROPERTIES COMPILE_OPTIONS "/WX-")
endif()
