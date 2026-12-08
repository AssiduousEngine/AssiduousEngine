# Foundation::Physics - `foundation.physics`: the rigid-body core with no backend in it (the world a
# backend runs, the backends' registry, shapes' geometry and triangles). Jolt's backend is
# Plugins::PhysicsJolt.Foundation.
util_add_engine_library(Physics ALIAS Foundation::Physics)
target_link_libraries(Physics
    PUBLIC Foundation::Core Foundation::Policy)

target_sources(Physics
    PRIVATE
        PhysicsBackendImpl.cpp   # the backend registry
        PhysicsTrianglesImpl.cpp # shapes' triangles, with no backend in them
    PUBLIC
        FILE_SET physics_modules TYPE CXX_MODULES FILES
            PhysicsModule.cppm
            PhysicsWorld.cppm
            PhysicsBackend.cppm)
