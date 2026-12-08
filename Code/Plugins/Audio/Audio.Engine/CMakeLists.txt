# Audio.Engine (Plugins::Audio.Engine) - `engine.audio`, the audio plugin's runtime: the components,
# the per-scene voice groups, transform and listener sync, the run and focus groups, the project's
# mix, the one-shot API, the `Audio` and `scene.audio` facades and the sound sequence track. Every
# host loads it.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Foundation::Runtime Foundation::Scene Engine::Scene
           Foundation::Resource Foundation::Content Foundation::Script
           Foundation::Script.Facades Foundation::Settings Engine::Render Foundation::Profiler Engine::Domain
           Foundation::Policy Foundation::Sequence
    PRIVATE Engine::Composition) # EnginePluginServices, which takes the domain and the scene managers

target_sources(${PLUGIN_PART}
    PRIVATE
        AudioEnginePart.cpp      # the part's entry
        AudioSubsystemImpl.cpp   # implementation unit: listener push and reflection (the render dependency stays out of the interface)
        AudioSequenceImpl.cpp    # the sound track (see AudioSequence.cppm)
    PUBLIC
        FILE_SET audio_subsystem_modules TYPE CXX_MODULES FILES
            AudioSubsystem.cppm
            AudioComponents.cppm
            AudioSequence.cppm)
