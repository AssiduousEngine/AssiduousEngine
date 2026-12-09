# Physics.Engine (Plugins::Physics.Engine) - `engine.physics`, the physics plugin's runtime: the
# components and their managers, the per-scene world from the active backend, sync, interpolation,
# debug draw and the `scene.physics` facade. Every host loads it.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Foundation::Runtime Foundation::Scene Engine::Scene
           Foundation::Physics Foundation::Resource Foundation::Script
           Foundation::Script.Facades Engine::Render Foundation::Profiler Engine::Domain Foundation::Policy
           Foundation::Heightfield Foundation::Heightfield.Resource
    PRIVATE Engine::Composition) # EnginePluginServices, which takes the domain and the scene managers

target_sources(${PLUGIN_PART}
    PRIVATE
        PhysicsEngine.cpp          # the part's entry
        PhysicsSubsystemImpl.cpp   # implementation unit: the render-frame drive (the render dependency stays out of the interface)
    PUBLIC
        FILE_SET physics_subsystem_modules TYPE CXX_MODULES FILES
            PhysicsSubsystem.cppm
            PhysicsComponents.cppm)
