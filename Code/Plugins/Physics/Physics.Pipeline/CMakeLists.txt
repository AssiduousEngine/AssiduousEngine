# Physics.Pipeline (Plugins::Physics.Pipeline) - `physics.pipeline`: the collision shape and
# physical material assets, their builders (a collision shape cooked by the active backend) and
# File > New's creators, and physics' part of a model import. The editor and the tools load it; a
# player never does.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Pipeline::Core Foundation::Content Foundation::Geometry Pipeline::Geometry
           Foundation::Geometry.Resource Foundation::Physics Foundation::Policy
           Foundation::Model Foundation::Model.Resource Foundation::Scene Pipeline::Importer
    # Physics' part of a model import: the model importer asks it, and its colliders (the Engine
    # part's components) go on the prefab.
    PRIVATE Pipeline::ModelImporter Pipeline::Scene Plugins::Physics.Engine Foundation::Runtime)

target_sources(${PLUGIN_PART}
    PRIVATE
        PhysicsPipeline.cpp     # the part's entry
        PhysicsCreatorsImpl.cpp # File > New, asset_create
        PhysicsAssetImpl.cpp
        PhysicsModelContributorsImpl.cpp # physics' part of a model import
    PUBLIC
        FILE_SET physics_editor_modules TYPE CXX_MODULES FILES
            PhysicsAsset.cppm)
