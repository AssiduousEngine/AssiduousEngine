// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Mcp - :script_create partition
//
// script_create: seed a fresh script file from the chosen backend's own starter (the language
// cook's NewAssetTemplate, never hardcoded text), written to Code/<folder>/<name>.<ext> with the
// behavior's class named after the file (pipeline::CreateScriptFile). A script is its file: there
// is no asset. The agent then edits the file, checks it with script_validate, and attaches it by
// the key the tool answers.

module;
#include "Core/Prelude.h"

export module editor.mcp:script_create;

import foundation.core;
import foundation.json;
import foundation.content;
import foundation.vfs;
import foundation.script;
import foundation.mcp;
import pipeline.core;
import script.pipeline;
import editor.project;
import :session;
import :script_validate; // NoScriptLanguage (the shared refusal)

using namespace foundation::core;
using foundation::json::JsonValue;
namespace content = foundation::content;

namespace editor::mcp::detail
{
    /// Whether a project file of `language` is in `folder` (a path within Code/) or a folder above
    /// it, up to Code/ itself.
    inline bool ProjectFileHolds(const editor::EditorProject& project, StringView language, StringView folder)
    {
        const pipeline::IScriptAssemblyCook* build = pipeline::ScriptAssemblyCookRegistry::Get().FindByLanguage(language);
        if (build == nullptr)
            return false;
        String at(folder);
        for (;;)
        {
            const String inCode = at.IsEmpty() ? String(pipeline::kCodeGroup) : PathJoin(pipeline::kCodeGroup, at.AsView());
            for (const String& file : pipeline::ListSourcesUnder(project.SourcesMount(), inCode.AsView(), build->ProjectExtension()))
                if (PathParent(file.AsView()) == inCode.AsView())
                    return true;
            if (at.IsEmpty())
                return false;
            at = String(PathParent(at.AsView()));
        }
    }

    inline Array<String> BehaviorKindChoices()
    {
        Array<String> choices;
        choices.PushBack(String(u8"entity"));
        choices.PushBack(String(u8"scene"));
        choices.PushBack(String(u8"run"));
        return choices;
    }

    inline foundation::script::BehaviorKind ParseBehaviorKind(StringView name)
    {
        if (name == StringView(u8"scene"))
        {
            return foundation::script::BehaviorKind::Scene;
        }
        if (name == StringView(u8"run"))
        {
            return foundation::script::BehaviorKind::Run;
        }
        return foundation::script::BehaviorKind::Entity;
    }
}

export namespace editor::mcp
{
    // Registers script_create against `server` (it writes into the open project's Code/ folder).
    inline void RegisterScriptCreateTool(foundation::mcp::McpServer& server,
                                         ProjectSession& session)
    {
        using foundation::mcp::SchemaBuilder;
        using foundation::mcp::ToolResult;
        ProjectSession* s = &session;

        server.RegisterTool(
            u8"script_create",
            u8"Create a new script file from the backend's starter: writes "
            u8"Code/<folder>/<name>.<ext> with the starter of a behavior of the kind asked, its "
            u8"class named after the file. Kinds: 'entity' (an EntityBehavior, set on an entity's "
            u8"Behavior component), 'scene' (a SceneBehavior, one per scene), 'run' (a "
            u8"RunBehavior, the project's run behavior). Returns the behavior's key (what "
            u8"behavior_add and the settings name it by) and the file: edit the FILE to write your "
            u8"gameplay code and use script_validate as the loop. No cook is needed to attach it.",
            SchemaBuilder()
                .Str(u8"name", u8"the file's stem, which names the class", true)
                .Str(u8"language", u8"the script language: one whose plugin the project enables "
                                   u8"(angelscript, luau, csharp); an unknown one is refused with the list",
                     true)
                .Enum(u8"kind", detail::BehaviorKindChoices(),
                      u8"the kind of behavior to seed (default entity)")
                .Str(u8"folder", u8"the folder within Code/ to write it in (slash-joined; default "
                                 u8"Code/ itself). A C# class goes in its project's folder")
                .Build(),
                foundation::mcp::ToolAnnotations::Creates(),
            [s](const JsonValue& args) -> ToolResult
            {
                if (!s->project)
                {
                    return Err(String(u8"no project is open (call project_open first)"));
                }
                const String name = args.Get(u8"name").AsString();
                if (name.IsEmpty())
                {
                    return Err(String(u8"name must not be empty"));
                }
                const String language = args.Get(u8"language").AsString();
                const foundation::script::ScriptBackendDesc* backend =
                    foundation::script::ScriptBackendRegistry::Get().FindByLanguage(
                        language.AsView());
                pipeline::IScriptLanguageCook* cook =
                    pipeline::ScriptLanguageCookRegistry::Get().FindByLanguage(language.AsView());
                if (backend == nullptr || backend->fileExtensions.IsEmpty() || cook == nullptr)
                {
                    return Err(detail::NoScriptLanguage(language.AsView()));
                }
                const foundation::script::BehaviorKind kind =
                    detail::ParseBehaviorKind(args.Get(u8"kind").AsString().AsView());
                const String folder = args.Get(u8"folder").AsString();
                if (!folder.IsEmpty() && !PathStaysInside(folder.AsView()))
                {
                    return Err(Format(u8"folder '{}' is not a path within Code/", folder));
                }

                // A language whose classes build together needs a project file holding the script:
                // with none in its folder or one above, one goes at the top of Code/, named for the
                // project.
                String projectFile;
                if (cook->BuildsInAssembly() && !detail::ProjectFileHolds(*s->project, language.AsView(), folder.AsView()))
                {
                    const StringView projectName = PathIsPlainComponent(s->project->Name()) ? s->project->Name() : StringView(u8"Game");
                    projectFile = pipeline::CreateScriptProjectFile(s->project->SourcesMount(), language.AsView(), StringView{}, projectName);
                    if (projectFile.IsEmpty())
                        return Err(Format(u8"could not write a {} project file at the top of '{}' (log_read says why)", language,
                                          s->project->CodeRoot().AsView()));
                }
                const String fileName =
                    pipeline::CreateScriptFile(s->project->SourcesMount(), language.AsView(), folder.AsView(), name.AsView(), kind);
                if (fileName.IsEmpty())
                {
                    return Err(Format(u8"could not create '{}': the name is not one plain file name, or the file under '{}' "
                                      u8"did not write (log_read says which)",
                                      name.AsView(), s->project->CodeRoot().AsView()));
                }
                // The key the code gives it: its path within Code/ for a script, its class's name
                // for a language whose classes build together (none until its project holds it).
                String key;
                for (const pipeline::CodeRecord& record : s->project->ListCode())
                    if (record.asset && record.asset->fileName.View() == fileName.AsView() && !record.key.IsEmpty())
                    {
                        key = record.key;
                        break;
                    }

                JsonValue out = JsonValue::MakeObject();
                out.Set(u8"key", JsonValue::MakeString(key));
                out.Set(u8"language", JsonValue::MakeString(language));
                out.Set(u8"sourceFile", JsonValue::MakeString(s->project->SourceFile(fileName.AsView())));
                out.Set(u8"fileName", JsonValue::MakeString(fileName));
                if (!projectFile.IsEmpty())
                    out.Set(u8"projectFile", JsonValue::MakeString(projectFile));
                return out;
            });
    }
}
