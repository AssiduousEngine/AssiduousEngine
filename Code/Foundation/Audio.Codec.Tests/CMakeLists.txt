add_executable(Audio.Codec.Tests TestsMain.cpp AudioCodecTests.cpp)
target_link_libraries(Audio.Codec.Tests PRIVATE Foundation::Audio.Codec Foundation::Core doctest::doctest)
target_compile_definitions(Audio.Codec.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    TEST_SOURCE_DIR="${BUILDSYSTEM_TEST_SOURCE_DIR}")
target_compile_options(Audio.Codec.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Audio.Codec.Tests COMMAND Audio.Codec.Tests)
