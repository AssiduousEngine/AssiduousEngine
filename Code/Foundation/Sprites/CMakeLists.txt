# Foundation::Sprites - `foundation.sprites`: a sprite sheet's frames and clips and their stored
# form, the clock that says which frame a clip shows and which events it passes, and the quad a
# frame draws as. Nothing here knows rendering, resources or any foreign sheet format.
util_add_engine_library(Sprites ALIAS Foundation::Sprites)
target_link_libraries(Sprites
    PUBLIC Foundation::Core
    PRIVATE Foundation::Policy)

target_sources(Sprites
    PRIVATE
        SpritesImpl.cpp
    PUBLIC
        FILE_SET sprites_modules TYPE CXX_MODULES FILES
            SpritesModule.cppm)
