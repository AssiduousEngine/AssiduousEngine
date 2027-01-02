# Pipeline::Sprites - `sprites.pipeline` (tooling: SpriteAtlasAsset, its builder and the importer of
# a sprite sheet's property list).
util_add_engine_library(Sprites.Pipeline ALIAS Pipeline::Sprites)
target_link_libraries(Sprites.Pipeline PUBLIC
    Foundation::Core Foundation::VFS Pipeline::Core Pipeline::Importer Pipeline::Texture
    Foundation::Sprites Foundation::Sprites.Resource Foundation::Texture.Resource Foundation::Resource
    Foundation::Content Foundation::Json Foundation::Policy
    PRIVATE Foundation::Xml)
target_sources(Sprites.Pipeline
    PRIVATE
        SpritesAssetImpl.cpp
        PropertyListSheetImpl.cpp
    PUBLIC FILE_SET sprites_pipeline_modules TYPE CXX_MODULES FILES SpritesAsset.cppm)
