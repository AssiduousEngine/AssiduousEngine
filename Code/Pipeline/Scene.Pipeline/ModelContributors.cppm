// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Scene - :model_contributors partition.
//
// The scene half of a model import's contributors (modelimporter's IModelImportContributor):
// when a model's prefab or scene is built, each contributor whose records the manifest holds
// adds the components that use what it made (physics' colliders and the root's static body).
// A manifest's records for a contributor not registered are skipped, and kept in the manifest,
// so the prefab gets them again when it is back.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module scene.pipeline:model_contributors;

import foundation.core;
import foundation.scene;
import foundation.model.resource;

using namespace foundation::core;
namespace scene = foundation::scene;

export namespace pipeline
{
    /// A model's scene as its prefab is being built, for a contributor to add to.
    struct ModelSceneBuild
    {
        scene::Scene* scene = nullptr;
        const foundation::model::ModelManifestSource* manifest = nullptr;
        Span<const scene::EntityHandle> nodes; // an entity per manifest node, in its order
        scene::EntityHandle root;              // the model's root, the nodes' parent
    };

    class IModelSceneContributor
    {
    public:
        virtual ~IModelSceneContributor() = default;

        /// The id of the import contributor whose records it builds from ("physics.collision").
        [[nodiscard]] virtual StringView Id() const = 0;

        /// Adds what uses `mine` (the manifest's records under its id, at least one) to the build.
        virtual void Build(ModelSceneBuild& build, Span<const foundation::model::ModelMeshExtra> mine) const = 0;
    };

    /// The scene contributors registered. Defined in ModelContributorsImpl.cpp, not inline: a
    /// plugin's library registers and the prefab builder's reads, one registry in a shared-library
    /// build.
    class ModelSceneContributors
    {
    public:
        [[nodiscard]] static ModelSceneContributors& Get();

        /// Adds `contributor`, replacing one with its id.
        void Register(UniquePtr<IModelSceneContributor> contributor);
        /// Removes the contributor `id`; false when there is none.
        bool Unregister(StringView id);
        /// The contributor `id`, or null.
        [[nodiscard]] IModelSceneContributor* Find(StringView id) const;

    private:
        Array<UniquePtr<IModelSceneContributor>> m_contributors;
    };

    /// Runs every contributor the manifest has records for over `build`, in the order the records
    /// first name them; the records of one not registered are left as they are.
    inline void BuildModelContributions(ModelSceneBuild& build)
    {
        Array<String> done;
        for (const foundation::model::ModelMeshExtra& first : build.manifest->extras)
        {
            bool seen = false;
            for (const String& id : done)
                seen = seen || id == first.contributor;
            if (seen)
                continue;
            done.PushBack(first.contributor);
            const IModelSceneContributor* contributor = ModelSceneContributors::Get().Find(first.contributor.AsView());
            if (contributor == nullptr)
            {
                LOG_INFO(u8"Import", u8"model prefab: no '{}' here, its parts left out", first.contributor.AsView());
                continue;
            }
            Array<foundation::model::ModelMeshExtra> mine;
            for (const foundation::model::ModelMeshExtra& extra : build.manifest->extras)
                if (extra.contributor == first.contributor)
                    mine.PushBack(extra);
            contributor->Build(build, mine.AsSpan());
        }
    }
}
