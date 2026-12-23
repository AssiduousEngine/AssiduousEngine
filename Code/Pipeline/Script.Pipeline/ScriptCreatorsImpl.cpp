// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Script.Pipeline - new code: a script seeded from its language cook's starter for a behavior kind,
// and a project file for a language whose classes build together, written under Code/.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module script.pipeline;

import foundation.core;
import foundation.content;
import foundation.script;
import foundation.vfs; // NativeFileSystem: where a new script is written
import pipeline.core;

using namespace foundation::core;

namespace pipeline
{
    String CreateScriptFile(const foundation::vfs::NativeFileSystem& sources, StringView languageId, StringView folder, StringView name,
                            foundation::script::BehaviorKind kind)
    {
        IScriptLanguageCook* cook = ScriptLanguageCookRegistry::Get().FindByLanguage(languageId);
        const foundation::script::ScriptBackendDesc* backend = foundation::script::ScriptBackendRegistry::Get().FindByLanguage(languageId);
        if (cook == nullptr || backend == nullptr || backend->fileExtensions.IsEmpty() || !PathIsPlainComponent(name))
        {
            return String{};
        }
        const String inCode = folder.IsEmpty() ? String(kCodeGroup) : PathJoin(kCodeGroup, folder);
        const StringView extension = backend->fileExtensions[0].AsView();
        String fileName = PathJoin(inCode.AsView(), Format(u8"{}.{}", name, extension).AsView());
        String path = sources.FullPath(fileName.AsView());
        for (u32 n = 2; FileExists(path.AsView()); ++n)
        {
            fileName = PathJoin(inCode.AsView(), Format(u8"{}.{}.{}", name, n, extension).AsView());
            path = sources.FullPath(fileName.AsView());
        }
        const String className = ClassNameFor(name, BehaviorBaseName(kind));
        const String starter = cook->NewAssetTemplate(kind, className.AsView());
        (void)CreateDirectories(PathParent(path.AsView()));
        if (!WriteFile(path.AsView(), Span<const byte>(reinterpret_cast<const byte*>(starter.Data()), starter.Size())).IsOk())
        {
            return String{};
        }
        return fileName;
    }

    String CreateScriptProjectFile(const foundation::vfs::NativeFileSystem& sources, StringView languageId, StringView folder,
                                   StringView name)
    {
        IScriptAssemblyCook* cook = ScriptAssemblyCookRegistry::Get().FindByLanguage(languageId);
        if (cook == nullptr || !PathIsPlainComponent(name))
        {
            return String{};
        }
        const String inCode = folder.IsEmpty() ? String(kCodeGroup) : PathJoin(kCodeGroup, folder);
        const String fileName = PathJoin(inCode.AsView(), Format(u8"{}.{}", name, cook->ProjectExtension()).AsView());
        const String path = sources.FullPath(fileName.AsView());
        if (FileExists(path.AsView()))
        {
            return String{};
        }
        const String project = cook->NewProjectTemplate(ClassNameFor(name, u8"Game").AsView());
        (void)CreateDirectories(PathParent(path.AsView()));
        if (!WriteFile(path.AsView(), Span<const byte>(reinterpret_cast<const byte*>(project.Data()), project.Size())).IsOk())
        {
            return String{};
        }
        // Its local files go beside it, so the project opens in an IDE at once rather than after its
        // first cook.
        const String beside(PathParent(path.AsView()));
        for (const ScriptAssemblyFile& file : cook->LocalFiles())
        {
            const String local = PathJoin(beside.AsView(), file.path.AsView());
            (void)CreateDirectories(PathParent(local.AsView()));
            (void)WriteFile(local.AsView(), Span<const byte>(reinterpret_cast<const byte*>(file.text.Data()), file.text.Size()));
        }
        return fileName;
    }
}
