// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Physics.Editor's entry. Load adds the collision shape page to the editor's page registry and its
// thumbnails to the thumbnail service, where the editor offers its context and page services, and
// what physics adds to the scene editor (the collider gizmos, the collision groups section and
// physics' notes in the inspector); Unload removes them all, since they run this part's code.

#include "Core/Prelude.h"
#include "Runtime/PluginEntry.h"

import foundation.core;
import foundation.runtime;
import editor.core;
import editor.app;
import editor.physics;

namespace
{
    foundation::core::u64 g_page = 0;                                // the page factory's key while loaded
    const editor::ISceneThumbnailGenerator* g_thumbnails = nullptr; // the generator, while loaded

    void Load(foundation::runtime::PluginContext& context)
    {
        editor::EditorContext* editor = context.Find<editor::EditorContext>();
        editor::app::AssetPageServicesSource* services = context.Find<editor::app::AssetPageServicesSource>();
        if (editor == nullptr || services == nullptr)
        {
            return;
        }
        g_page = editor::RegisterCollisionShapeEditor(*editor, *services);
        if (editor::ThumbnailService* thumbnails = editor->Thumbnails())
        {
            foundation::core::UniquePtr<editor::ISceneThumbnailGenerator> generator = editor::CreateCollisionThumbnailGenerator();
            g_thumbnails = generator.Get();
            thumbnails->RegisterSceneGenerator(foundation::core::Move(generator));
        }
        editor::RegisterPhysicsSceneEditor();
    }

    void Unload(foundation::runtime::PluginContext& context)
    {
        editor::UnregisterPhysicsSceneEditor();
        if (editor::EditorContext* editor = context.Find<editor::EditorContext>())
        {
            if (g_page != 0)
            {
                editor->RemovePageFactory(g_page);
            }
            if (g_thumbnails != nullptr && editor->Thumbnails() != nullptr)
            {
                editor->Thumbnails()->RemoveSceneGenerator(g_thumbnails);
            }
        }
        g_page = 0;
        g_thumbnails = nullptr;
    }
}

PLUGIN_PART(&Load, &Unload)
