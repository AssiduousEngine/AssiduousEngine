// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor App - :code_asset_page partition
//
// CodeAssetPage: a code page (CodePageOf) over an asset written as code (a shader, a GUI document
// or sheet). The asset names its source file; Save writes the source, then the asset.

module;
#include "Core/Prelude.h"

export module editor.app:code_asset_page;

import foundation.core;
import foundation.content;
import pipeline.core; // Asset: its source file
import editor.core;
import :asset_page;
import :asset_object_page;
import :code_page;

using namespace foundation::core;

export namespace editor::app
{
    class CodeAssetPage : public CodePageOf<AssetObjectPage>
    {
    public:
        CodeAssetPage(EditorContext& context, AssetPageServices services, foundation::content::Instance& instance, const TypeInfo& type,
                      StringView markupPath)
            : CodePageOf<AssetObjectPage>(context, Move(services), instance, type, markupPath)
        {
            const auto* asset = ObjectAs<pipeline::Asset>();
            OpenSource(asset != nullptr ? asset->fileName.View() : StringView{});
        }
    };
}
