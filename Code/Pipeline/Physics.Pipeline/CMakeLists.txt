# Pipeline::Physics - `physics.pipeline` (tooling: collision shape and physical material assets and builders).
util_add_engine_library(Physics.Pipeline ALIAS Pipeline::Physics)
target_link_libraries(Physics.Pipeline PUBLIC
    Foundation::Core Pipeline::Core Foundation::Content Foundation::Geometry Pipeline::Geometry
    Foundation::Geometry.Resource Foundation::Physics Foundation::Physics.Resource Foundation::Policy
    Foundation::Model Foundation::Model.Resource Foundation::Scene Pipeline::Importer)
# Physics' part of a model import: the model importer asks it, and its colliders go on the prefab.
target_link_libraries(Physics.Pipeline PRIVATE Pipeline::ModelImporter Pipeline::Scene Engine::Physics)
target_sources(Physics.Pipeline
    PRIVATE
        PhysicsCreatorsImpl.cpp # File > New, asset_create
    PRIVATE
        PhysicsAssetImpl.cpp
        PhysicsModelContributorsImpl.cpp # physics' part of a model import
    PUBLIC FILE_SET physics_editor_modules TYPE CXX_MODULES FILES PhysicsAsset.cppm)

