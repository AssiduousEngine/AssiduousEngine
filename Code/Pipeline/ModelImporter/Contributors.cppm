// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::ModelImporter - :contributors partition.
//
// What else a model import makes for its meshes, from outside the model importer: a plugin's
// Pipeline part registers a contributor (physics' collision shapes), and the import asks each one
// for its settings, the parts it would make and what they are, and then to make them. What it
// made is recorded in the manifest under its id (ModelMeshExtra), for the scene half
// (scene.pipeline's IModelSceneContributor) to build into the model's prefab. Nothing here names
// a contributor: without one registered, a model imports with no such parts and offers no
// settings for them.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module modelimporter:contributors;

import foundation.core;
import foundation.content;
import foundation.model;
import foundation.model.resource;
import pipeline.importer;

using namespace foundation::core;
namespace content = foundation::content;

export namespace pipeline
{
    /// One mesh of the model being imported, as a contributor sees it.
    struct ContributedMesh
    {
        usize index = 0;      // in the manifest's meshGuids
        Guid guid;            // the mesh asset's
        bool skinned = false; // deformed by the model's skeleton
        String sourceName;    // the mesh's base name in the plan ("Crate"), the key of what is made from it
        String assetName;     // the mesh asset's name as imported (it may differ when renamed)
    };

    /// What a contributor's Import is given.
    struct ModelContribution
    {
        content::Group* group = nullptr;             // the model's own group
        const ImportOptions* options = nullptr;      // the import's options (its selection: which parts are kept, renamed)
        Object* settings = nullptr;                  // the contributor's settings (CreateSettings), or null
        Span<const ContributedMesh> meshes;          // every mesh the model imported, in manifest order
        // An instance named `name` of `type` in the model's group: one an earlier import of this
        // model made (its guid kept), else a new one; null when the name is held by something else.
        Function<content::Instance*(StringView name, const TypeInfo& type)> claim;
        Array<foundation::model::ModelMeshExtra>* extras = nullptr; // where it records what it made
    };

    class IModelImportContributor
    {
    public:
        virtual ~IModelImportContributor() = default;

        /// Stable id, recorded in manifests beside what it made ("physics.collision").
        [[nodiscard]] virtual StringView Id() const = 0;

        /// The kind its parts are in the import's plan (ImportResourceKinds::Register).
        [[nodiscard]] virtual ImportResourceKind Kind() const = 0;

        /// Its settings for one import, a reflected object (defaults set) added to the import's
        /// options under its id; null when it has none.
        [[nodiscard]] virtual RefPtr<Object> CreateSettings(IAllocator& allocator) const = 0;

        /// The parts it would make from `mesh` (`sourceName` its base name in the plan) under
        /// `settings`, their names in the plan; none when its settings make none.
        virtual void PlanMesh(const foundation::model::ModelMesh& mesh, StringView sourceName, bool skinned, const Object* settings,
                              Array<String>& parts) const = 0;

        /// What part `part` (one PlanMesh named for `mesh`) is, a fact each.
        [[nodiscard]] virtual Array<ImportPartFact> DescribePart(const foundation::model::ModelMesh& mesh, StringView sourceName,
                                                                 const Object* settings, StringView part) const = 0;

        /// Makes its parts (those the selection keeps) and records each in `contribution.extras`.
        virtual void Import(ModelContribution& contribution) const = 0;
    };

    /// The contributors registered with model import. Defined in ModelImporterImpl.cpp, not inline:
    /// a plugin's library registers and the importer's reads, one registry in a shared-library build.
    class ModelImportContributors
    {
    public:
        [[nodiscard]] static ModelImportContributors& Get();

        /// Adds `contributor`, replacing one with its id.
        void Register(UniquePtr<IModelImportContributor> contributor);
        /// Removes the contributor `id`; false when there is none.
        bool Unregister(StringView id);
        /// The contributor `id`, or null.
        [[nodiscard]] IModelImportContributor* Find(StringView id) const;
        /// The contributor whose parts are of `kind`, or null.
        [[nodiscard]] IModelImportContributor* ForKind(ImportResourceKind kind) const;
        /// Every contributor, in the order they were registered.
        [[nodiscard]] Array<IModelImportContributor*> All() const;

    private:
        Array<UniquePtr<IModelImportContributor>> m_contributors;
    };
}
