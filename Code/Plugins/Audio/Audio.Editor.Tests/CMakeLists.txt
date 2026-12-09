# Audio.Editor tests: the clip thumbnails and the audio pages (the clip, the sound cue, the bus layout).
add_executable(Audio.Editor.Tests TestsMain.cpp AudioThumbnailTests.cpp AudioClipPageTests.cpp SoundCuePageTests.cpp BusLayoutPageTests.cpp SoundFilePreviewTests.cpp)
target_link_libraries(Audio.Editor.Tests PRIVATE
    Plugins::Audio.Editor Editor::App Editor::Core
    Plugins::Audio.Pipeline Foundation::Content Foundation::VFS Foundation::GUI Foundation::GUI.Toolkit doctest::doctest)
target_compile_definitions(Audio.Editor.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    TEST_SOURCE_DIR="${BUILDSYSTEM_TEST_SOURCE_DIR}") # the page's markup the tests load
target_compile_options(Audio.Editor.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Audio.Editor.Tests COMMAND Audio.Editor.Tests)
