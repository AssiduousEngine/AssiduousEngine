add_executable(Audio.Foundation.Tests
    TestsMain.cpp
    AudioEngineTests.cpp)

target_link_libraries(Audio.Foundation.Tests PRIVATE
    Plugins::Audio.Foundation Plugins::AudioMiniaudio.Foundation doctest::doctest)

target_compile_definitions(Audio.Foundation.Tests PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)

target_compile_options(Audio.Foundation.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")

add_test(NAME Audio.Foundation.Tests COMMAND Audio.Foundation.Tests)
