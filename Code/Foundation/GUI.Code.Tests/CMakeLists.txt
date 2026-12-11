add_executable(GUI.Code.Tests
    CodeDocumentTests.cpp
    CodeEditorTests.cpp
    CodeLanguageTests.cpp
    CodeEditingTests.cpp
    CodeCompletionTests.cpp
    CodeFoldingTests.cpp
    SharedLanguage.cpp
    TestsMain.cpp)

# The shared language definitions: the engine's, and each plugin package's (a script language's),
# separated by '*': no path holds one, and neither cmd nor a shell reads it in a quoted argument
# ('|' was a pipe to cmd, which Windows clang's dependency scan runs the compile line through).
set(_code_language_folders "${BUILDSYSTEM_TEST_SOURCE_DIR}/Data/Editor/Code")
file(GLOB _plugin_language_folders LIST_DIRECTORIES true CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/Code/Plugins/*/Data/Editor/Code")
foreach(_folder IN LISTS _plugin_language_folders)
    file(RELATIVE_PATH _relative "${CMAKE_SOURCE_DIR}" "${_folder}")
    string(APPEND _code_language_folders "*${BUILDSYSTEM_TEST_SOURCE_DIR}/${_relative}")
endforeach()

target_link_libraries(GUI.Code.Tests PRIVATE Foundation::GUI.Code Foundation::GUI Foundation::Xml.Serialization doctest::doctest)

target_compile_definitions(GUI.Code.Tests PRIVATE
    DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    GUI_CODE_LANGUAGES="${_code_language_folders}")

target_compile_options(GUI.Code.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")

add_test(NAME GUI.Code.Tests COMMAND GUI.Code.Tests)
