# Foundation::Sprites - `foundation.sprites`: a sprite sheet's frames and clips, the clock that says
# which frame a clip shows and which events it passes, the quad a frame draws as, and the reader of
# a cocos2d sheet's property list. Nothing here knows rendering or resources.
util_add_engine_library(Sprites ALIAS Foundation::Sprites)
target_link_libraries(Sprites
    PUBLIC Foundation::Core Foundation::Json
    PRIVATE Foundation::Xml Foundation::Policy)

target_sources(Sprites
    PRIVATE
        SpritesImpl.cpp
    PUBLIC
        FILE_SET sprites_modules TYPE CXX_MODULES FILES
            SpritesModule.cppm)
