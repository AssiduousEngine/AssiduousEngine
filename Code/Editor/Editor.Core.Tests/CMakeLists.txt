# ExportTests is mostly backend-neutral (templates/presets/manifests) and always builds so that
# coverage is never gated on a script backend. Its two export-driver tests cook a startup script
# asset, so the file links each enabled backend's cook (guarded) and the script tests themselves are
# #ifdef'd per backend (HAS_PLUGIN_ANGELSCRIPT / HAS_PLUGIN_LUAU).
set(_editor_core_script_libs Pipeline::Script Foundation::Script Foundation::Script.Resource)
if(OPTION_PLUGIN_ANGELSCRIPT)
    list(APPEND _editor_core_script_libs $<TARGET_NAME_IF_EXISTS:Plugins::AngelScript.Pipeline> $<TARGET_NAME_IF_EXISTS:Plugins::AngelScript.Foundation>)
endif()
if(OPTION_PLUGIN_LUAU)
    list(APPEND _editor_core_script_libs $<TARGET_NAME_IF_EXISTS:Plugins::Luau.Pipeline> $<TARGET_NAME_IF_EXISTS:Plugins::Luau.Foundation>)
endif()
add_executable(Editor.Core.Tests TestsMain.cpp CommandTests.cpp ActionsTests.cpp ProjectTests.cpp CookServiceTests.cpp CodeTreeTests.cpp
    ProjectRegistryTests.cpp
    McpFoldersTests.cpp
    ExportTests.cpp ThumbnailServiceTests.cpp ContextTests.cpp LogBufferTests.cpp
    EditorResourcesTests.cpp ContentWatcherTests.cpp AuthoredResourceNotifyTests.cpp CodeEditorTests.cpp CodeToolingTests.cpp)
target_link_libraries(Editor.Core.Tests PRIVATE Editor::Core Pipeline::Geometry Foundation::Geometry.Resource
    Pipeline::Shaders Foundation::Shaders.Resource
    Engine::Render Pipeline::Render Foundation::Scene.Resource Foundation::VFS.Pak Engine::Project Foundation::Content Foundation::VFS Foundation::Settings
    ${_editor_core_script_libs} doctest::doctest)
target_compile_definitions(Editor.Core.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
target_compile_options(Editor.Core.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Editor.Core.Tests COMMAND Editor.Core.Tests)
# The editor's largest suite (projects, cooks, exports): 2 to 3 minutes on Linux, 4 to 5 on CI's
# Windows Debug jobs, past the 300 seconds ctest's --timeout gives each suite there. 900 as its
# own, which a genuine hang still trips.
set_tests_properties(Editor.Core.Tests PROPERTIES TIMEOUT 900)

target_compile_definitions(Editor.Core.Tests PRIVATE TEST_SOURCE_DIR="${BUILDSYSTEM_TEST_SOURCE_DIR}")
