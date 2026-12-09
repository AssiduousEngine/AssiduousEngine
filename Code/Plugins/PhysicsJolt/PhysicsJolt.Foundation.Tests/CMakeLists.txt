add_executable(PhysicsJolt.Foundation.Tests
    TestsMain.cpp
    PhysicsTests.cpp)

target_link_libraries(PhysicsJolt.Foundation.Tests PRIVATE
    Foundation::Physics Plugins::PhysicsJolt.Foundation doctest::doctest)

target_compile_definitions(PhysicsJolt.Foundation.Tests PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)

target_compile_options(PhysicsJolt.Foundation.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")

add_test(NAME PhysicsJolt.Foundation.Tests COMMAND PhysicsJolt.Foundation.Tests)
