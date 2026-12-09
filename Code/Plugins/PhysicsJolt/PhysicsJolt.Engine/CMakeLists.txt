# PhysicsJolt.Engine (Plugins::PhysicsJolt.Engine) - the Jolt backend's entry: registers the backend
# (its worlds and its cook) as the host loads it, in every host, and takes it out as it unloads.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Foundation::Runtime Foundation::Physics)

target_sources(${PLUGIN_PART}
    PRIVATE
        PhysicsJoltEngine.cpp # the part's entry
)
