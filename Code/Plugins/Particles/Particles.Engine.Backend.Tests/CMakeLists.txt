# Particles.Engine's pixel probes on a real backend (distorting billboards and ribbons).
add_executable(Particles.Engine.Backend.Tests TestsMain.cpp ParticleDistortionProbeTests.cpp)
target_link_libraries(Particles.Engine.Backend.Tests PRIVATE
    Plugins::Particles.Engine Foundation::Render Foundation::RenderGraph
    Foundation::Materials.PipelineCache Foundation::Geometry Foundation::Materials
    Foundation::Shaders Foundation::Shaders.System
    Foundation::RHI.TestSupport Foundation::RHI.Vulkan
    doctest::doctest)
target_compile_definitions(Particles.Engine.Backend.Tests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
target_compile_options(Particles.Engine.Backend.Tests PRIVATE
    "$<$<CXX_COMPILER_ID:Clang>:-Wno-error=#warnings;-Wno-error=c2y-extensions>"
    "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=cpp>")
add_test(NAME Particles.Engine.Backend.Tests COMMAND Particles.Engine.Backend.Tests)
