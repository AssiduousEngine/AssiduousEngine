// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Mcp - :project_health partition
//
// project_health: one call that answers "is this project sound". It sweeps the whole source
// database with the same live machinery the other tools use:
//   - dangling references: every forward edge (the builders' ScanDependencies reads and
//     references; scene and prefab component Refs and prefab instances through the
//     full-manager scan; the ProjectSettings guid fields) whose target no longer exists in the
//     source database;
//   - broken sources: buildable assets whose envelope no longer deserializes (a stale data
//     version or an unknown type) and scenes or prefabs whose stored stream does not load;
//   - cook state: the incremental plan's dirty and up-to-date split, orphaned products, sources
//     with no registered builder, and cook records whose last build failed.
//   - warnings: what an asset's builder flags as a likely mistake though it cooks
//     (IAssetBuilder::Warnings: a sound cue with no clip), which never flip `sound`.
//   - missing behaviors: each behavior a scene, a prefab or a setting names by its key that no
//     file or class of the project's code provides, with the nearest keys that exist.
// `sound` is the verdict: true only when nothing is broken (dirty is a normal workflow state and
// never makes a project unsound; cook it with asset_cook).

module;
#include "Core/Prelude.h"

export module editor.mcp:project_health;

import foundation.core;
import foundation.json;
import foundation.content;
import foundation.vfs;
import foundation.mcp;
import pipeline.core;
import pipeline.cook;
import editor.project;
import foundation.script.resource; // BehaviorUse: the behaviors a scene names
import engine.project; // ForEachSettingAsset (the settings' asset references, by reflection)
import foundation.runtime; // PluginHost: the loaded plugins whose settings name assets too
import :session;
import :asset_uses; // shares the edge machinery (CollectSceneReferences, ContainsGuid)

using namespace foundation::core;
using foundation::json::JsonValue;
namespace content = foundation::content;
namespace vfs = foundation::vfs;

namespace editor::mcp::detail
{
    // One broken forward edge: `from` points at `to`, which is not in the source database.
    struct DanglingRef
    {
        content::Instance* from = nullptr;
        Guid to;
        StringView edge; // "reads" | "references" | "scene-resource" | "prefab-instance"
    };

    struct HealthSweep
    {
        Array<DanglingRef> dangling;
        Array<content::Instance*> undeserializable; // buildable, but ReadObject fails
        Array<content::Instance*> unreadableScenes; // scene/prefab stream does not load
        // What a builder flags as a likely mistake though it cooks (IAssetBuilder::Warnings).
        struct Warning
        {
            content::Instance* asset = nullptr;
            String message;
        };
        Array<Warning> warnings;
        usize unbuildable = 0; // no registered builder (scenes and prefabs excluded: they are staged)
        // Every edge from a plugin's asset (one under Plugins/<id>), for the check of what it may reach.
        struct Edge
        {
            content::Instance* from = nullptr;
            Guid to;
        };
        Array<Edge> pluginEdges;
        Array<editor::NamedBehavior> behaviors; // every behavior a scene or prefab names
    };

    // The plugin whose linked content holds the record at `path` (Plugins/<id>/...), or empty for
    // one of the project's own.
    [[nodiscard]] inline StringView ContentPluginOf(StringView path)
    {
        StringView rest;
        if (!vfs::AfterFolder(path, engine::project::kPluginContentGroup, rest) || rest.IsEmpty())
            return {};
        const usize slash = rest.Find(utf8char('/'));
        return slash == StringView::kNotFound ? StringView{} : rest.SubStr(0, slash);
    }

    // Whether plugin `from`'s assets may refer to plugin `to`'s: its own, and those of the plugins it
    // depends on (by id, or as a provider of a slot it depends on).
    [[nodiscard]] inline bool PluginMayReach(const foundation::runtime::PluginHost* plugins, StringView from, StringView to)
    {
        if (from == to)
            return true;
        const foundation::runtime::PluginManifest* manifest = plugins != nullptr ? plugins->Manifest(from) : nullptr;
        const foundation::runtime::PluginManifest* target = plugins != nullptr ? plugins->Manifest(to) : nullptr;
        if (manifest == nullptr || to.IsEmpty())
            return false;
        for (const foundation::runtime::PluginDependency& dependency : manifest->dependsOn)
        {
            if (!dependency.IsSlot() && dependency.id.AsView() == to)
                return true;
            if (dependency.IsSlot() && target != nullptr)
                for (const String& slot : target->provides)
                    if (slot == dependency.slot)
                        return true;
        }
        return false;
    }

    inline void AppendPluginEdges(content::Instance* from, const Array<Guid>& targets, HealthSweep& out)
    {
        if (ContentPluginOf(from->Path().AsView()).IsEmpty())
            return;
        for (const Guid& id : targets)
            if (!id.IsNil())
                out.pluginEdges.PushBack(HealthSweep::Edge{from, id});
    }

    inline void AppendDangling(content::Instance* from, const Array<Guid>& targets,
                               StringView edge, content::ContentDatabase& db, HealthSweep& out)
    {
        for (const Guid& id : targets)
        {
            if (!id.IsNil() && db.GetInstance(id) == nullptr)
            {
                out.dangling.PushBack(DanglingRef{from, id, edge});
            }
        }
    }

    // Depth-first sweep of every source instance's forward edges and deserializability.
    inline void SweepHealth(content::Group* group, content::ContentDatabase& db,
                            pipeline::BuilderRegistry& builders, vfs::IFileSystem& sourcesMount,
                            HealthSweep& out)
    {
        if (group == nullptr)
        {
            return;
        }
        for (content::Instance* inst : group->Instances())
        {
            const bool isScene = inst->TypeName() == StringView(u8"SceneDocument");
            const bool isPrefab = inst->TypeName() == StringView(u8"PrefabDocument");
            if (isScene || isPrefab)
            {
                editor::SceneReferences references;
                if (!CollectSceneReferences(*inst, db, references))
                {
                    out.unreadableScenes.PushBack(inst);
                    continue;
                }
                const Array<Guid>& resources = references.resources;
                const Array<Guid>& prefabs = references.prefabs;
                const String path = inst->Path();
                for (const foundation::script::BehaviorUse& use : references.behaviors)
                    out.behaviors.PushBack(editor::NamedBehavior{editor::BehaviorPlace(path.AsView(), use), use.key});
                AppendDangling(inst, resources, u8"scene-resource", db, out);
                AppendDangling(inst, prefabs, u8"prefab-instance", db, out);
                AppendPluginEdges(inst, resources, out);
                AppendPluginEdges(inst, prefabs, out);
                continue;
            }
            pipeline::IAssetBuilder* builder = builders.FindByTypeName(inst->TypeName());
            if (builder == nullptr)
            {
                ++out.unbuildable;
                continue;
            }
            RefPtr<ISerializable> object = inst->ReadObject();
            pipeline::Asset* asset = Cast<pipeline::Asset>(object.Get());
            if (asset == nullptr)
            {
                out.undeserializable.PushBack(inst);
                continue;
            }
            // What its builder flags (a warning, not a break: the asset cooks).
            Array<String> flagged;
            builder->Warnings(*asset, flagged);
            for (String& message : flagged)
            {
                out.warnings.PushBack(HealthSweep::Warning{inst, Move(message)});
            }
            pipeline::AssetBuildContext ctx{editor::EditorRootAllocator()};
            ctx.sources = &sourcesMount;
            ctx.source = inst;
            ctx.db = &db;
            pipeline::AssetDependencies deps;
            builder->ScanDependencies(*asset, ctx, deps);
            AppendDangling(inst, deps.reads, u8"reads", db, out);
            AppendDangling(inst, deps.references, u8"references", db, out);
            AppendPluginEdges(inst, deps.reads, out);
            AppendPluginEdges(inst, deps.references, out);
        }
        for (content::Group* sub : group->Groups())
        {
            SweepHealth(sub, db, builders, sourcesMount, out);
        }
    }

    inline JsonValue InstanceToJson(content::Instance* inst)
    {
        JsonValue e = JsonValue::MakeObject();
        e.Set(u8"guid", GuidToJson(inst->Id()));
        e.Set(u8"name", JsonValue::MakeString(String(inst->Name())));
        e.Set(u8"type", JsonValue::MakeString(String(inst->TypeName())));
        return e;
    }
}

export namespace editor::mcp
{
    // Registers project_health against `server`. `builders` is the host's registry (populated
    // once from Pipeline::Registration) and must outlive the server.
    inline void RegisterProjectHealthTool(foundation::mcp::McpServer& server,
                                          ProjectSession& session,
                                          pipeline::BuilderRegistry& builders)
    {
        using foundation::mcp::SchemaBuilder;
        using foundation::mcp::ToolResult;
        ProjectSession* s = &session;
        pipeline::BuilderRegistry* bld = &builders;

        server.RegisterTool(
            u8"project_health",
            u8"Full project soundness sweep: dangling references (any asset/scene/settings edge "
            u8"whose target is missing from the source database), sources that no longer "
            u8"deserialize, scenes/prefabs that no longer load, plus the cook state (dirty vs "
            u8"up-to-date, orphaned products, sources with no builder, last-cook failures). Also "
            u8"lists warnings (without flipping sound): what an asset's builder flags as a likely mistake "
            u8"though it cooks, such as a sound cue with no clip. A plugin's content (Plugins/<id>) adds "
            u8"pluginIdClashes, a guid its record shares with another (answering: the one a reference "
            u8"reaches), and pluginReferences, its asset referring to one outside its plugin and those it "
            u8"depends on. missingBehaviors lists each behavior a scene, a prefab or a setting names "
            u8"that no file or class of the project's code provides ({where, language, class, nearest}: "
            u8"the keys closest to it, as what was likely meant). "
            u8"Returns sound=true only when nothing is broken; a dirty count alone is normal - "
            u8"run asset_cook to clear it. Call after destructive changes (delete/rename) or "
            u8"before an export to catch breakage early; fix dangling refs by re-pointing or "
            u8"restoring the missing asset (asset_uses on the missing guid's users shows impact).",
            SchemaBuilder().Build(),
            foundation::mcp::ToolAnnotations::ReadOnly(),
            [s, bld](const JsonValue& /*args*/) -> ToolResult
            {
                if (!s->project)
                {
                    return Err(String(u8"no project is open (call project_open first)"));
                }
                content::ContentDatabase& db = s->project->SourceDb();
                vfs::NativeFileSystem sourcesMount(s->project->SourcesRoot().AsView(), editor::EditorRootAllocator());
                s->project->LinkSourceFolders(sourcesMount);
                // The reference and deserializability sweep.
                detail::HealthSweep sweep;
                detail::SweepHealth(db.RootGroup(), db, *bld, sourcesMount, sweep);

                // Settings edges: manifest fields pointing at instances that no longer exist, each by
                // the setting's name, as project_info and project_settings_set know it, and a loaded
                // plugin's as `<plugin>.<setting>`.
                JsonValue settingsDangling = JsonValue::MakeArray();
                const PropertyInfo* last = nullptr;
                engine::project::ForEachSettingAsset(
                    s->project->Settings(),
                    [&](const PropertyInfo& property, const Guid& named)
                    {
                        if (db.GetInstance(named) == nullptr && &property != last) // a list is named once
                        {
                            settingsDangling.Add(JsonValue::MakeString(
                                String(StringView(reinterpret_cast<const utf8char*>(property.name)))));
                            last = &property;
                        }
                    });
                if (s->plugins != nullptr)
                {
                    engine::project::ForEachPluginSettingAsset(
                        *s->plugins,
                        [&](StringView plugin, const PropertyInfo& property, const Guid& named)
                        {
                            if (db.GetInstance(named) == nullptr && &property != last)
                            {
                                settingsDangling.Add(JsonValue::MakeString(Format(
                                    u8"{}.{}", plugin, StringView(reinterpret_cast<const utf8char*>(property.name)))));
                                last = &property;
                            }
                        });
                }

                // Behaviors named where no file or class provides them: the scenes' and the settings'.
                editor::CollectSettingBehaviors(*s->project, s->plugins, sweep.behaviors);
                const Array<editor::MissingBehavior> missing =
                    editor::FindMissingBehaviors(*s->project, Span<const editor::NamedBehavior>(sweep.behaviors.Data(), sweep.behaviors.Size()));
                JsonValue missingBehaviors = JsonValue::MakeArray();
                for (const editor::MissingBehavior& entry : missing)
                {
                    JsonValue e = JsonValue::MakeObject();
                    e.Set(u8"where", JsonValue::MakeString(entry.where));
                    e.Set(u8"language", JsonValue::MakeString(entry.key.language));
                    e.Set(u8"class", JsonValue::MakeString(entry.key.key));
                    JsonValue nearest = JsonValue::MakeArray();
                    for (const String& key : entry.nearest)
                        nearest.Add(JsonValue::MakeString(key));
                    e.Set(u8"nearest", Move(nearest));
                    missingBehaviors.Add(Move(e));
                }

                // Cook state: plan only (no build), and the persisted records' failure flags.
                const String sourcesRoot = s->project->SourcesRoot();
                const String cacheRoot = s->project->CacheRoot();
                vfs::NativeFileSystem planSources(sourcesRoot.AsView(), editor::EditorRootAllocator());
                s->project->LinkSourceFolders(planSources);
                vfs::NativeFileSystem cacheMount(cacheRoot.AsView(), editor::EditorRootAllocator());
                pipeline::CookDriver driver(editor::EditorRootAllocator(), db,
                                            s->project->CookedDb(), *bld, &planSources,
                                            &cacheMount, nullptr);
                driver.SetCode(s->project->ListCode());
                driver.SetRecipeSalt(s->project->RecipeSalt(editor::EditorRootAllocator()));
                pipeline::CookPlan plan = driver.Plan(/*force=*/false);
                usize failedCooks = 0;
                driver.Db().ForEach(
                    [&failedCooks](const pipeline::CookRecord& record)
                    {
                        if (record.failed)
                        {
                            ++failedCooks;
                        }
                    });

                JsonValue dangling = JsonValue::MakeArray();
                for (const detail::DanglingRef& d : sweep.dangling)
                {
                    JsonValue e = JsonValue::MakeObject();
                    e.Set(u8"from", detail::InstanceToJson(d.from));
                    e.Set(u8"to", detail::GuidToJson(d.to));
                    e.Set(u8"edge", JsonValue::MakeString(String(d.edge)));
                    dangling.Add(Move(e));
                }
                JsonValue undeserializable = JsonValue::MakeArray();
                for (content::Instance* inst : sweep.undeserializable)
                {
                    undeserializable.Add(detail::InstanceToJson(inst));
                }
                JsonValue unreadableScenes = JsonValue::MakeArray();
                for (content::Instance* inst : sweep.unreadableScenes)
                {
                    unreadableScenes.Add(detail::InstanceToJson(inst));
                }
                // Warnings do not flip `sound` (an empty cue is a valid, buildable draft).
                JsonValue warnings = JsonValue::MakeArray();
                for (const detail::HealthSweep::Warning& warning : sweep.warnings)
                {
                    JsonValue entry = detail::InstanceToJson(warning.asset);
                    entry.Set(u8"message", JsonValue::MakeString(String(warning.message.AsView())));
                    warnings.Add(Move(entry));
                }

                // The plugins' content: a guid a plugin's record shares with the project or another
                // plugin (the one that answers named first), and a plugin's asset referring to one
                // neither its own plugin nor one it depends on holds.
                JsonValue idClashes = JsonValue::MakeArray();
                for (const content::ContentDatabase::DuplicateId& duplicate : db.DuplicateIds())
                {
                    if (detail::ContentPluginOf(duplicate.answering.AsView()).IsEmpty() &&
                        detail::ContentPluginOf(duplicate.other.AsView()).IsEmpty())
                        continue;
                    JsonValue e = JsonValue::MakeObject();
                    e.Set(u8"guid", detail::GuidToJson(duplicate.id));
                    e.Set(u8"answering", JsonValue::MakeString(String(duplicate.answering.AsView())));
                    e.Set(u8"other", JsonValue::MakeString(String(duplicate.other.AsView())));
                    idClashes.Add(Move(e));
                }
                JsonValue pluginReferences = JsonValue::MakeArray();
                for (const detail::HealthSweep::Edge& edge : sweep.pluginEdges)
                {
                    content::Instance* target = db.GetInstance(edge.to);
                    if (target == nullptr)
                        continue; // dangling, said above
                    // The paths outlive the plugin ids, which are views into them.
                    const String fromPath = edge.from->Path();
                    const String toPath = target->Path();
                    const StringView from = detail::ContentPluginOf(fromPath.AsView());
                    const StringView to = detail::ContentPluginOf(toPath.AsView());
                    if (detail::PluginMayReach(s->plugins, from, to))
                        continue;
                    JsonValue e = JsonValue::MakeObject();
                    e.Set(u8"from", detail::InstanceToJson(edge.from));
                    e.Set(u8"to", detail::InstanceToJson(target));
                    e.Set(u8"plugin", JsonValue::MakeString(String(from)));
                    e.Set(u8"reason", JsonValue::MakeString(to.IsEmpty() ? Format(u8"plugin '{}' refers to the project's own asset", from)
                                                                          : Format(u8"plugin '{}' refers to plugin '{}', which it does not depend on", from, to)));
                    pluginReferences.Add(Move(e));
                }

                const bool sound = sweep.dangling.IsEmpty() && sweep.undeserializable.IsEmpty() &&
                                   sweep.unreadableScenes.IsEmpty() &&
                                   settingsDangling.Count() == 0 && plan.orphans.IsEmpty() &&
                                   failedCooks == 0 && idClashes.Count() == 0 && pluginReferences.Count() == 0 && missing.IsEmpty();

                JsonValue out = JsonValue::MakeObject();
                out.Set(u8"sound", JsonValue::MakeBool(sound));
                out.Set(u8"danglingRefs", Move(dangling));
                out.Set(u8"projectSettingsDangling", Move(settingsDangling));
                out.Set(u8"missingBehaviors", Move(missingBehaviors));
                out.Set(u8"undeserializable", Move(undeserializable));
                out.Set(u8"unreadableScenes", Move(unreadableScenes));
                out.Set(u8"warnings", Move(warnings)); // likely mistakes that still cook
                out.Set(u8"pluginIdClashes", Move(idClashes));
                out.Set(u8"pluginReferences", Move(pluginReferences));
                out.Set(u8"dirty", JsonValue::MakeNumber(static_cast<f64>(plan.dirty.Size())));
                out.Set(u8"upToDate", JsonValue::MakeNumber(static_cast<f64>(plan.upToDate)));
                out.Set(u8"orphans", JsonValue::MakeNumber(static_cast<f64>(plan.orphans.Size())));
                out.Set(u8"unbuildable",
                        JsonValue::MakeNumber(static_cast<f64>(sweep.unbuildable)));
                out.Set(u8"failedCooks", JsonValue::MakeNumber(static_cast<f64>(failedCooks)));
                return out;
            });
    }
}
