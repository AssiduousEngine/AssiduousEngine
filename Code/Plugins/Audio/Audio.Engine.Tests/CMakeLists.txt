add_executable(Audio.Engine.Tests
    TestsMain.cpp
    AudioSceneTests.cpp
    RunAudioTests.cpp
    SoundTrackTests.cpp
    AudioPathTests.cpp)

target_link_libraries(Audio.Engine.Tests PRIVATE
    Plugins::Audio.Engine Plugins::AudioMiniaudio.Foundation Foundation::Scene Foundation::Scene.Resource
    Foundation::Content Foundation::Resource Foundation::VFS Foundation::Runtime
    Foundation::Sequence Engine::Project Foundation::Xml Foundation::Xml.Serialization doctest::doctest)

target_compile_definitions(Audio.Engine.Tests PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)

target_compile_options(Audio.Engine.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")

add_test(NAME Audio.Engine.Tests COMMAND Audio.Engine.Tests)
