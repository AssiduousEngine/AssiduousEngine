# Audio.Pipeline (Plugins::Audio.Pipeline) - `audio.pipeline`: the clip, sound cue and bus layout
# assets, their builders, the wav, ogg, mp3 and flac importer and File > New's creators. The editor
# and the tools load it; a player never does.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Pipeline::Core Pipeline::Importer Foundation::Content Foundation::Policy
    PRIVATE Foundation::Runtime)
target_sources(${PLUGIN_PART}
    PRIVATE
        AudioPipeline.cpp     # the part's entry
        AudioCreatorsImpl.cpp # File > New, asset_create
        AudioAssetImpl.cpp
    PUBLIC FILE_SET audio_pipeline_modules TYPE CXX_MODULES FILES AudioAsset.cppm)
