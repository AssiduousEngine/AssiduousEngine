# Engine::GUI - `engine.gui`: the engine's GUI on foundation.gui:
# one GUI for the application, a screen tier and a scene tier, drawn into the engine's overlay
# passes; the resource provider answering asset guids; the domain.
util_add_engine_library(Engine.GUI ALIAS Engine::GUI)
target_link_libraries(Engine.GUI
    PUBLIC Foundation::Core Foundation::Runtime Foundation::Scene Engine::Scene Engine::Domain
           Foundation::Resource Foundation::Content Foundation::RHI Foundation::VFS Foundation::Image
           Foundation::Fonts Foundation::Fonts.TrueType Foundation::Fonts.Resource Foundation::Fonts.HarfBuzz Foundation::Fonts.Bidi
           Foundation::VG Foundation::VG.SVG Foundation::VG.Renderer Foundation::VG.Resource Foundation::Texture.Resource Foundation::Sprites Foundation::Sprites.Resource
           Foundation::Render Engine::Render Foundation::Shell Foundation::Input Engine::Input
           Foundation::GUI Foundation::GUI.Shell Foundation::GUI.Gamekit Foundation::GUI.Resources Foundation::GUI.Hosting
           Foundation::Script Foundation::Script.Facades Foundation::Profiler Foundation::Policy)
# The built-in font, carried in the library so every host has it with no data file to ship (an
# exported game's data folder holds only the shader pack): a project that names no default font
# draws with it. Roboto, Apache-2.0, in the third-party notices.
set(_builtin_font "${CMAKE_SOURCE_DIR}/Data/Engine/Fonts/roboto/Roboto-Regular.ttf")
set(_builtin_font_src "${CMAKE_CURRENT_BINARY_DIR}/EmbeddedGuiFont.cpp")
add_custom_command(
    OUTPUT "${_builtin_font_src}"
    COMMAND ${CMAKE_COMMAND}
        -DIN=${_builtin_font}
        -DOUT=${_builtin_font_src}
        -DSYMBOL=g_embeddedGuiFont
        -P ${CMAKE_SOURCE_DIR}/cmake/EmbedBinary.cmake
    DEPENDS "${_builtin_font}" "${CMAKE_SOURCE_DIR}/cmake/EmbedBinary.cmake"
    COMMENT "Embedding the GUI's built-in font")

target_sources(Engine.GUI
    PRIVATE
        GuiSubsystemImpl.cpp   # implementation unit: the renderer, the shaders, the textures
        "${_builtin_font_src}"
    PUBLIC
        FILE_SET engine_gui_modules TYPE CXX_MODULES FILES
            GuiSubsystem.cppm)
