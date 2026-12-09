# Physics.Foundation (Plugins::Physics.Foundation) - the physics plugin's types: the cooked collision
# shape and physical material with their factories (`foundation.physics.resource`). Not a part:
# every part links it, and no host loads it. The world interface it builds on, foundation.physics,
# is the engine's, so a backend plugin needs nothing of this one.
util_add_plugin_library()
target_link_libraries(${PLUGIN_LIBRARY}
    PUBLIC Foundation::Core Foundation::Resource Foundation::Content Foundation::Policy Foundation::Physics)

target_sources(${PLUGIN_LIBRARY}
    PUBLIC
        FILE_SET physics_resource_modules TYPE CXX_MODULES FILES
            PhysicsResource.cppm)
