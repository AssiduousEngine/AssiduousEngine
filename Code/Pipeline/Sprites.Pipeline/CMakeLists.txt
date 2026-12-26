# Pipeline::Sprites - `sprites.pipeline` (tooling: SpriteAtlasAsset, its builder and the cocos2d
# sheet importer).
util_add_engine_library(Sprites.Pipeline ALIAS Pipeline::Sprites)
target_link_libraries(Sprites.Pipeline PUBLIC
    Foundation::Core Foundation::VFS Pipeline::Core Pipeline::Importer Pipeline::Texture
    Foundation::Sprites Foundation::Sprites.Resource Foundation::Texture.Resource Foundation::Resource
    Foundation::Content Foundation::Policy)
target_sources(Sprites.Pipeline
    PRIVATE
        SpritesAssetImpl.cpp
    PUBLIC FILE_SET sprites_pipeline_modules TYPE CXX_MODULES FILES SpritesAsset.cppm)
