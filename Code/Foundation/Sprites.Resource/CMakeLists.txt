# Foundation::Sprites.Resource - `foundation.sprites.resource`: the cooked sprite atlas as a runtime
# resource (a SpriteAtlasSource, through its factory, becomes a SpriteAtlas holding its sheet's
# texture).
util_add_engine_library(Sprites.Resource ALIAS Foundation::Sprites.Resource)
target_link_libraries(Sprites.Resource
    PUBLIC Foundation::Core Foundation::Resource Foundation::Content Foundation::Sprites Foundation::Texture.Resource
    PRIVATE Foundation::Policy)

target_sources(Sprites.Resource
    PRIVATE
        SpritesResourceImpl.cpp
    PUBLIC
        FILE_SET sprites_resource_modules TYPE CXX_MODULES FILES
            SpritesResource.cppm)
