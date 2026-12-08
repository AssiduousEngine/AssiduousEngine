add_executable(Physics.Engine.Tests
    TestsMain.cpp
    PhysicsSceneTests.cpp)

target_link_libraries(Physics.Engine.Tests PRIVATE
    Plugins::Physics.Engine Plugins::PhysicsJolt.Foundation Foundation::Scene Engine::Scene Foundation::Scene.Resource
    Foundation::Script Foundation::Xml Foundation::Xml.Serialization doctest::doctest)

target_compile_definitions(Physics.Engine.Tests PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)

target_compile_options(Physics.Engine.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")

add_test(NAME Physics.Engine.Tests COMMAND Physics.Engine.Tests)
