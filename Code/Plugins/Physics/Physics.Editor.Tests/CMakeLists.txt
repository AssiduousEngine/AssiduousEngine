add_executable(Physics.Editor.Tests TestsMain.cpp CollisionShapeEditorTests.cpp PhysicsGizmoTests.cpp)
target_link_libraries(Physics.Editor.Tests PRIVATE
    Plugins::Physics.Editor Editor::App Editor::Core Editor::Scene Plugins::Physics.Engine Foundation::Physics Foundation::Render Plugins::Physics.Foundation Plugins::Physics.Pipeline Foundation::Geometry.Resource
    Foundation::GUI Foundation::GUI.Toolkit
    Foundation::Geometry Foundation::Scene Foundation::Resource Foundation::Content Foundation::VFS doctest::doctest)
target_compile_definitions(Physics.Editor.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    TEST_SOURCE_DIR="${BUILDSYSTEM_TEST_SOURCE_DIR}") # the page's markup the tests load
target_compile_options(Physics.Editor.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Physics.Editor.Tests COMMAND Physics.Editor.Tests)
