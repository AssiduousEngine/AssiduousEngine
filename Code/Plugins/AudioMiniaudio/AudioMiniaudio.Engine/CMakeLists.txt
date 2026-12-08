# AudioMiniaudio.Engine (Plugins::AudioMiniaudio.Engine) - the miniaudio backend's entry: registers
# the backend as the host loads it, in every host, and takes it out as it unloads.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Foundation::Runtime Foundation::Audio.Backend)
target_sources(${PLUGIN_PART}
    PRIVATE
        AudioMiniaudioEngine.cpp # the part's entry
)
