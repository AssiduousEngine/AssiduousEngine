add_executable(Sprites.Resource.Tests TestsMain.cpp SpritesResourceTests.cpp)
target_link_libraries(Sprites.Resource.Tests PRIVATE
    Foundation::Sprites.Resource Foundation::Sprites Foundation::Resource Foundation::Content Foundation::VFS
    Foundation::Core doctest::doctest)
target_compile_definitions(Sprites.Resource.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
target_compile_options(Sprites.Resource.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings>" "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Sprites.Resource.Tests COMMAND Sprites.Resource.Tests)
