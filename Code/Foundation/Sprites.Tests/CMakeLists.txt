add_executable(Sprites.Tests TestsMain.cpp SpritesTests.cpp SpriteFrameListTests.cpp)
target_link_libraries(Sprites.Tests PRIVATE Foundation::Sprites Foundation::Json Foundation::Xml Foundation::Xml.Serialization Foundation::Core
    doctest::doctest)
target_compile_definitions(Sprites.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
target_compile_options(Sprites.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Sprites.Tests COMMAND Sprites.Tests)
