# Physics.Editor (Plugins::Physics.Editor) - `editor.physics`: the collision shape page (the cooked
# outline beside the asset's rows) and its thumbnails, and what physics adds to the scene editor:
# the collider gizmos, the collision groups section and physics' notes in the inspector.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Foundation::Content Foundation::Runtime Foundation::Runtime.Client
           Foundation::Resource Foundation::Render Foundation::Graphics
           Foundation::Scene Engine::Scene Engine::Render Foundation::Geometry Foundation::Materials
           Foundation::GUI Foundation::GUI.Toolkit
           Editor::Core Editor::App Editor::Preview Editor::Scene
           Foundation::Physics Foundation::Heightfield
           Foundation::Policy)

target_sources(${PLUGIN_PART}
    PRIVATE
        PhysicsEditor.cpp       # the part's entry
        CollisionShapePageImpl.cpp
        CollisionThumbnailImpl.cpp
        PhysicsSceneEditorImpl.cpp
    PUBLIC
        FILE_SET editor_physics_modules TYPE CXX_MODULES FILES
            CollisionShapePage.cppm CollisionThumbnail.cppm PhysicsSceneEditor.cppm)
