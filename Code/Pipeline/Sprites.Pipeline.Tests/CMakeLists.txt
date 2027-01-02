add_executable(Sprites.Pipeline.Tests TestsMain.cpp SpritesPipelineTests.cpp PropertyListSheetTests.cpp)
target_link_libraries(Sprites.Pipeline.Tests PRIVATE
    Pipeline::Sprites Pipeline::Texture Pipeline::Importer Pipeline::Core
    Foundation::Sprites Foundation::Sprites.Resource Foundation::Texture Foundation::Texture.Resource
    Foundation::Content Foundation::Resource Foundation::VFS Foundation::Json Foundation::Xml Foundation::Xml.Serialization
    Foundation::Core doctest::doctest)
target_compile_definitions(Sprites.Pipeline.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
target_compile_options(Sprites.Pipeline.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Sprites.Pipeline.Tests COMMAND Sprites.Pipeline.Tests)
