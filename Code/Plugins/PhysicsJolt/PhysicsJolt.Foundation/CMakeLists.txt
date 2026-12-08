# PhysicsJolt.Foundation (Plugins::PhysicsJolt.Foundation) - `foundation.physics.jolt`: the Jolt
# backend (its world, its cook). The only library that links Jolt; JPH types never cross the module
# surface. Not a part: the Engine part registers the backend.
util_add_plugin_library()
target_link_libraries(${PLUGIN_LIBRARY}
    PUBLIC Foundation::Core Foundation::Physics
    PRIVATE ThirdParty::Jolt)

target_sources(${PLUGIN_LIBRARY}
    PRIVATE
        JoltWorldImpl.cpp   # module implementation unit: all Jolt contact (see PhysicsJolt.cppm)
        JoltBackendImpl.cpp # the backend that offers Jolt's worlds and cook
    PUBLIC
        FILE_SET physics_jolt_modules TYPE CXX_MODULES FILES
            PhysicsJolt.cppm)
