// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Physics - physics' part of a model import.
//
// The import half makes a CollisionShapeAsset for each static mesh the selection keeps (a convex
// hull or the exact triangles, as the settings say) and records it in the model's manifest. The
// scene half gives each node drawing such a mesh a collider with the cooked shape, and the
// model's root a static body they compound into.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module physics.pipeline;

import foundation.core;
import foundation.content;
import foundation.model;
import foundation.model.resource;
import foundation.scene;
import foundation.physics;
import engine.physics;
import pipeline.importer;
import modelimporter;
import scene.pipeline;

using namespace foundation::core;

namespace pipeline
{
    REFLECT_MEMBERS(CollisionImportSettings, "rtti::pipeline::physics")
    {
        builder.Property<&CollisionImportSettings::generateCollision>("generateCollision")
            .PropAttribute("displayName", String(u8"Generate collision"))
            .PropAttribute("description", String(u8"Cook a collision shape per mesh and add colliders (+ a static rigid body) to the generated prefab"))
            .Property<&CollisionImportSettings::collisionConvex>("collisionConvex")
            .PropAttribute("displayName", String(u8"Convex collision"))
            .PropAttribute("description", String(u8"Simplified convex hulls (dynamic-capable) instead of exact triangle meshes"))
            .PropAttribute("visibleWhen", String(u8"generateCollision"));
    }

    namespace
    {
        // A count with its thousands grouped: "4,992".
        String Grouped(u64 value)
        {
            const String digits = Format(u8"{}", value);
            String out;
            for (usize i = 0; i < digits.Size(); ++i)
            {
                if (i > 0 && (digits.Size() - i) % 3 == 0)
                    out.Append(u8',');
                out.Append(digits[i]);
            }
            return out;
        }

        String PartName(StringView meshName)
        {
            String name(meshName);
            name.Append(u8".collision");
            return name;
        }

        class CollisionImportContributor final : public IModelImportContributor
        {
        public:
            explicit CollisionImportContributor(ImportResourceKind kind) : m_kind(kind) {}

            [[nodiscard]] StringView Id() const override { return kCollisionContributorId; }
            [[nodiscard]] ImportResourceKind Kind() const override { return m_kind; }

            [[nodiscard]] RefPtr<Object> CreateSettings(IAllocator& allocator) const override
            {
                return RefPtr<Object>(MakeRef<CollisionImportSettings>(allocator).Get());
            }

            // A skinned mesh gets none: its shape moves with the skeleton.
            void PlanMesh(const foundation::model::ModelMesh&, StringView sourceName, bool skinned, const Object* settings,
                          Array<String>& parts) const override
            {
                const auto* collision = Cast<CollisionImportSettings>(const_cast<Object*>(settings));
                if (collision != nullptr && collision->generateCollision && !skinned)
                    parts.PushBack(PartName(sourceName));
            }

            [[nodiscard]] Array<ImportPartFact> DescribePart(const foundation::model::ModelMesh& mesh, StringView sourceName, const Object* settings,
                                                             StringView) const override
            {
                const auto* collision = Cast<CollisionImportSettings>(const_cast<Object*>(settings));
                const i32 corners = mesh.indexCount() > 0 ? mesh.indexCount() : mesh.vertexCount();
                Array<ImportPartFact> facts;
                facts.PushBack(ImportPartFact{String(u8"From the mesh"), String(sourceName)});
                facts.PushBack(ImportPartFact{String(u8"Shape"), String(collision != nullptr && collision->collisionConvex ? StringView(u8"Convex hull")
                                                                                                                          : StringView(u8"Triangle mesh"))});
                facts.PushBack(ImportPartFact{String(u8"Triangles"), Grouped(static_cast<u64>(Max(corners, 0)) / 3u)});
                return facts;
            }

            // One shape per static mesh the selection keeps, named after the mesh asset (a renamed
            // mesh renames its shape) unless the selection renamed the shape itself.
            void Import(ModelContribution& contribution) const override
            {
                const auto* collision = Cast<CollisionImportSettings>(contribution.settings);
                if (collision == nullptr || !collision->generateCollision)
                    return;
                for (const ContributedMesh& mesh : contribution.meshes)
                {
                    if (mesh.skinned)
                        continue;
                    const String key = PartName(mesh.sourceName.AsView());
                    if (!contribution.options->SelectionEnabled(m_kind, key.AsView()))
                        continue;
                    String name = PartName(mesh.assetName.AsView());
                    const StringView renamed = contribution.options->SelectionName(m_kind, key.AsView());
                    if (renamed != key.AsView())
                        name = String(renamed);
                    foundation::content::Instance* instance = contribution.claim(name.AsView(), CollisionShapeAsset::StaticType());
                    if (instance == nullptr)
                        continue;
                    CollisionShapeAsset asset;
                    asset.sourceMesh = mesh.guid;
                    asset.cook = collision->collisionConvex ? CollisionCookKind::ConvexHull : CollisionCookKind::TriangleMesh;
                    if (!instance->WriteObject(asset).IsOk())
                        continue;
                    contribution.extras->PushBack(foundation::model::ModelMeshExtra{String(kCollisionContributorId), static_cast<i32>(mesh.index), instance->Id()});
                }
            }

        private:
            ImportResourceKind m_kind;
        };

        class CollisionSceneContributor final : public IModelSceneContributor
        {
        public:
            [[nodiscard]] StringView Id() const override { return kCollisionContributorId; }

            // Each node drawing a mesh with a shape gets a collider of it, compounding into one
            // static body on the root.
            void Build(ModelSceneBuild& build, Span<const foundation::model::ModelMeshExtra> mine) const override
            {
                const foundation::model::ModelManifestSource& manifest = *build.manifest;
                auto* colliders = build.scene->AddSystem<engine::physics::ColliderComponentManager>();
                bool any = false;
                for (usize i = 0; i < manifest.nodes.Size() && i < build.nodes.Size(); ++i)
                {
                    const i32 mesh = manifest.nodes[i].meshIndex;
                    if (mesh < 0 || static_cast<usize>(mesh) >= manifest.meshGuids.Size() || manifest.meshGuids[static_cast<usize>(mesh)].IsNil())
                        continue;
                    for (const foundation::model::ModelMeshExtra& extra : mine)
                        if (extra.mesh == mesh && !extra.guid.IsNil())
                        {
                            engine::physics::ColliderComponent& collider = colliders->Add(build.nodes[i]);
                            collider.shape = foundation::physics::ShapeKind::Cooked;
                            collider.collisionShape.SetId(extra.guid);
                            any = true;
                            break;
                        }
                }
                if (!any)
                    return;
                engine::physics::RigidBodyComponent& body = build.scene->AddSystem<engine::physics::RigidBodyComponentManager>()->Add(build.root);
                body.motion = foundation::physics::MotionKind::Static;
                body.layer = foundation::physics::PhysicsLayer::Static;
                // The root body's own shape stays a degenerate box; the real geometry comes from the
                // descendant cooked colliders compounding in.
                body.halfExtents = Float3{0.01f, 0.01f, 0.01f};
            }
        };
    }

    void RegisterPhysicsModelContributors(IAllocator& allocator)
    {
        const ImportResourceKind kind = ImportResourceKinds::Get().Register(kCollisionContributorId, u8"Collision", u8"Collision shape");
        ModelImportContributors::Get().Register(MakeUnique<CollisionImportContributor>(allocator, kind));
        ModelSceneContributors::Get().Register(MakeUnique<CollisionSceneContributor>(allocator));
    }

    void UnregisterPhysicsModelContributors()
    {
        (void)ModelSceneContributors::Get().Unregister(kCollisionContributorId);
        (void)ModelImportContributors::Get().Unregister(kCollisionContributorId);
        (void)ImportResourceKinds::Get().Unregister(kCollisionContributorId);
    }
}
