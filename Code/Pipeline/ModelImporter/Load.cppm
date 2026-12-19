// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Pipeline::ModelImporter:load - load a model file, and load and cook one in one call.
///
/// Every load makes its own glTF and FBX loaders and picks one by the file's extension,
/// without the process-wide registry. A loader holds the file it is reading until it is
/// destroyed, so a loader reached through the registry could be picked by a load on another
/// thread and freed or reset under that load. Loads run on import workers, previews and tools
/// at once, and none of them can share a loader. An app drives import through this, which
/// keeps the loader dependency inside the importer library.

module;
#include "Core/Prelude.h"

export module modelimporter:load;

import foundation.core;
import foundation.model;
import foundation.model.io;
import foundation.model.gltf;
import foundation.model.fbx;
import foundation.content;
import :cook;

using namespace foundation::core;
namespace model = foundation::model;
namespace content = foundation::content;

export namespace pipeline
{

    // Load a glTF, GLB, FBX or OBJ file into `model`, its bounds calculated on success.
    [[nodiscard]] inline model::ModelLoadResult LoadModelFile(StringView path, model::Model& model)
    {
        model::gltf::GltfLoader gltf;
        model::fbx::FbxLoader fbx;
        const StringView extension = model::io::detail::getExtension(path);
        model::io::ModelLoader* loader = nullptr;
        if (gltf.supportsExtension(extension))
            loader = &gltf;
        else if (fbx.supportsExtension(extension))
            loader = &fbx;
        if (loader == nullptr)
            return model::ModelLoadResult::UnsupportedFormat;
        const model::ModelLoadResult loaded = loader->load(path, model);
        if (loaded == model::ModelLoadResult::Ok)
            model.calculateBounds();
        return loaded;
    }

    // Load a glTF, GLB, FBX or OBJ file and cook it into `db`. `prefix` namespaces the created
    // content instances. Returns the load result (Ok on success); on a load failure the
    // cook is skipped. On Ok, `outModelGuid` is the cooked manifest (ModelResource) Guid to
    // Bind at runtime; it pulls in the model's meshes through dependency edges.
    [[nodiscard]] inline model::ModelLoadResult LoadAndCook(StringView path,
                                                            content::ContentDatabase& db,
                                                            StringView prefix, Guid& outModelGuid)
    {
        model::Model model;
        const model::ModelLoadResult r = LoadModelFile(path, model);
        if (r != model::ModelLoadResult::Ok)
        {
            return r;
        }

        const Status s = CookModel(model, db, prefix, outModelGuid);
        return s.IsOk() ? model::ModelLoadResult::Ok : model::ModelLoadResult::InvalidData;
    }

} // namespace pipeline
