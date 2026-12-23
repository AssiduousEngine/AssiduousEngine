add_executable(Editor.App.Tests TestsMain.cpp PropertyNamesTests.cpp EditorWindowToolsTests.cpp EditorInputToolsTests.cpp CodeLanguagesTests.cpp ProblemsListTests.cpp CodeOpenerTests.cpp TextFilePageTests.cpp EditorProfilerToolsTests.cpp
    FontAtlasDiskCacheTests.cpp EditorMcpHostTests.cpp EditorProjectOperationsTests.cpp EditorPageToolsTests.cpp
    EditorSplashTests.cpp UIPageTests.cpp PageActionBarTests.cpp ToolPanelTests.cpp EditorSessionTests.cpp PropertySectionsTests.cpp EditorWindowTests.cpp EditorStatusBarTests.cpp EditorWindowPlaceTests.cpp EditorDockTests.cpp EditorPagesTests.cpp ActionMenusTests.cpp ActionShortcutsTests.cpp CommandPaletteTests.cpp PreferencesDialogTests.cpp ShortcutCaptureTests.cpp ProjectHomeTests.cpp ProjectLauncherTests.cpp EditorLayoutToolsTests.cpp ActionToolsTests.cpp LogViewTests.cpp AssetDragTests.cpp AssetPickerSlotTests.cpp AssetPickerWindowTests.cpp ResourceRefEditorTests.cpp PickerTests.cpp AssetCreateTests.cpp ProjectSettingsTests.cpp TemplatesDialogTests.cpp ExportDialogTests.cpp AssetsViewTests.cpp AssetOperationsTests.cpp AssetImportTests.cpp ImportDialogTests.cpp NativeCodeDialogTests.cpp AboutBoxTests.cpp McpActivityTests.cpp McpPanelTests.cpp EditorExportTests.cpp EditorAssetCreationTests.cpp EditorAppActionsTests.cpp LayoutStoreTests.cpp ImageInspectViewTests.cpp ProfilerPanelTests.cpp EditorThemeDocTests.cpp SampleDownloadsTests.cpp)
target_link_libraries(Editor.App.Tests PRIVATE Foundation::VFS Foundation::Content Pipeline::Importer Pipeline::Core
    Foundation::Net Foundation::Http Foundation::Http.Client Foundation::Json Foundation::Mcp Foundation::Mcp.Http Editor::Mcp # the MCP host over loopback
    Foundation::Graphics.Null Foundation::Shell.Null # windows over the null device: the present mode applied to each
    Editor::App Editor::Core doctest::doctest)
# A script language for the Assets panel's New Script (its test is #ifdef HAS_PLUGIN_LUAU).
if(OPTION_PLUGIN_LUAU)
    target_link_libraries(Editor.App.Tests PRIVATE $<TARGET_NAME_IF_EXISTS:Plugins::Luau.Pipeline> $<TARGET_NAME_IF_EXISTS:Plugins::Luau.Foundation>)
endif()
target_compile_definitions(Editor.App.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS
    TEST_SOURCE_DIR="${BUILDSYSTEM_TEST_SOURCE_DIR}") # the branding files the splash and logo tests read
target_compile_options(Editor.App.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Editor.App.Tests COMMAND Editor.App.Tests)
