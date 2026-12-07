# Foundation::Physics.Jolt - `foundation.physics.jolt`: the Jolt backend (its world, its cook).
# Jolt is private: JPH types never cross the module surface.
util_add_engine_library(Physics.Jolt ALIAS Foundation::Physics.Jolt)
target_link_libraries(Physics.Jolt
    PUBLIC Foundation::Core Foundation::Physics
    PRIVATE ThirdParty::Jolt)

target_sources(Physics.Jolt
    PRIVATE
        JoltWorldImpl.cpp   # module implementation unit: all Jolt contact (see PhysicsJolt.cppm)
        JoltBackendImpl.cpp # the backend that offers Jolt's worlds and cook
    PUBLIC
        FILE_SET physics_jolt_modules TYPE CXX_MODULES FILES
            PhysicsJolt.cppm)
