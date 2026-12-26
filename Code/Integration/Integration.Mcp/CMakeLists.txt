# Integration.Mcp - golden MCP tool-call flows as an agent makes them (create, open and inspect a
# project, and more), crossing foundation.mcp, editor.mcp, editor.core and VFS/content.

add_executable(Integration.Mcp TestsMain.cpp McpProjectFlowTests.cpp McpSceneFlowTests.cpp McpAssetUsesTests.cpp McpLogToolsTests.cpp McpScriptValidateTests.cpp McpShaderValidateTests.cpp McpGuiValidateTests.cpp McpExportTests.cpp McpFullFlowTests.cpp McpPluginToolsTests.cpp McpSceneReferenceTests.cpp McpSequenceTests.cpp McpSpriteAtlasTests.cpp McpSaveTests.cpp SampleProjectTests.cpp McpCSharpFlowTests.cpp)
target_link_libraries(Integration.Mcp PRIVATE Foundation::VFS
    Editor::Mcp Foundation::Mcp.Reflection Foundation::Mcp Foundation::Json Foundation::Content
    Foundation::Scene Foundation::Scene.Resource Foundation::Net.Replication Engine::Composition
    Foundation::Resource Foundation::Geometry.Resource Pipeline::Materials Pipeline::Texture Plugins::Audio.Pipeline Engine::Render Pipeline::Script Foundation::Script.Resource
    Pipeline::Registration Pipeline::Core Pipeline::Importer
    Foundation::Mcp.Script $<TARGET_NAME_IF_EXISTS:Plugins::AngelScript.Foundation> $<TARGET_NAME_IF_EXISTS:Plugins::AngelScript.Pipeline> $<TARGET_NAME_IF_EXISTS:Plugins::Luau.Foundation> $<TARGET_NAME_IF_EXISTS:Plugins::Luau.Pipeline> $<TARGET_NAME_IF_EXISTS:Plugins::CSharp.Pipeline>
    Engine::Behavior Foundation::Run # the C# flow runs its cooked behaviour in a headless scene
    Foundation::Image Foundation::Image.IO # a sprite sheet's texture, written for the import
    Foundation::Core doctest::doctest)
# The official plugins, as the MCP host links them: the sample projects enable particles.
util_link_plugins(Integration.Mcp ROLE mcp PLUGINS ${UTIL_HOST_PLUGINS})
target_compile_definitions(Integration.Mcp PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
target_compile_options(Integration.Mcp PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
# Cooking the sample projects takes minutes and grows with every sample added: 274 seconds on an
# idle Windows Debug machine, against the battery's 300 second default. That margin is thin enough
# that anything else running on the machine spends it, and the test then fails for being slow
# rather than wrong. 1200 as the GUI sweeps have, which a genuine hang still trips.
add_test(NAME Integration.Mcp COMMAND Integration.Mcp)
set_tests_properties(Integration.Mcp PROPERTIES TIMEOUT 1200)
