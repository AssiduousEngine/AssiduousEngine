// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// editor.project - new code: a script seeded from its language's starter, and the project file a
// language whose classes build together needs. The Assets panel's New Script and script_create
// both make code here.

module;
#include "Core/Prelude.h"

module editor.project;

import foundation.core;
import foundation.script;
import pipeline.core;
import script.pipeline; // CreateScriptFile, CreateScriptProjectFile, the language cooks

using namespace foundation::core;

namespace editor
{
    bool EditorProject::ProjectFileHolds(StringView language, StringView folder) const
    {
        const pipeline::IScriptAssemblyCook* build = pipeline::ScriptAssemblyCookRegistry::Get().FindByLanguage(language);
        if (build == nullptr)
            return false;
        String at(folder);
        for (;;)
        {
            const String inCode = at.IsEmpty() ? String(pipeline::kCodeGroup) : PathJoin(pipeline::kCodeGroup, at.AsView());
            for (const String& file : pipeline::ListSourcesUnder(SourcesMount(), inCode.AsView(), build->ProjectExtension()))
                if (PathParent(file.AsView()) == inCode.AsView())
                    return true;
            if (at.IsEmpty())
                return false;
            at = String(PathParent(at.AsView()));
        }
    }

    String EditorProject::CreateScriptProject(StringView language, StringView folder, StringView name) const
    {
        return pipeline::CreateScriptProjectFile(SourcesMount(), language, folder, name);
    }

    EditorProject::CreatedScript EditorProject::CreateScript(StringView language, StringView folder, StringView name,
                                                             foundation::script::BehaviorKind kind) const
    {
        CreatedScript made;
        const pipeline::IScriptLanguageCook* cook = pipeline::ScriptLanguageCookRegistry::Get().FindByLanguage(language);
        if (cook == nullptr)
        {
            made.problem = Format(u8"no cook for the language '{}' is loaded", language);
            return made;
        }
        if (!folder.IsEmpty() && !PathStaysInside(folder))
        {
            made.problem = Format(u8"folder '{}' is not a path within Code/", folder);
            return made;
        }
        // Its classes build in a project: with none holding the folder, one goes at the top of Code/.
        if (cook->BuildsInAssembly() && !ProjectFileHolds(language, folder))
        {
            const StringView projectName = PathIsPlainComponent(Name()) ? Name() : StringView(u8"Game");
            made.projectFile = CreateScriptProject(language, StringView{}, projectName);
            if (made.projectFile.IsEmpty())
            {
                made.problem = Format(u8"could not write a {} project file at the top of '{}'", language, CodeRoot());
                return made;
            }
        }
        made.fileName = pipeline::CreateScriptFile(SourcesMount(), language, folder, name, kind);
        if (made.fileName.IsEmpty())
        {
            made.problem = Format(u8"could not create '{}': the name is not one plain file name, or the file under '{}' did not write", name,
                                  CodeRoot());
            return made;
        }
        // The key the code gives it: its path within Code/ for a script, its class's name for a
        // language whose classes build together.
        for (const pipeline::CodeRecord& record : ListCode())
            if (record.asset && record.asset->fileName.View() == made.fileName.AsView() && !record.key.IsEmpty())
            {
                made.key = record.key;
                break;
            }
        return made;
    }
}
