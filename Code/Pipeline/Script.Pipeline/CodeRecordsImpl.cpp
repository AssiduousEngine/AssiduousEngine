// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Script - the records the cook builds a project's code from, made from walking Code/ and
// from the native classes registered (ListCodeRecords).

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

module script.pipeline;

import foundation.core;
import pipeline.core;

using namespace foundation::core;
using namespace foundation::script;

namespace pipeline
{
    namespace
    {
        // Where a native class's declaration goes in the cooked database: its namespaces as folders
        // ("Native/rtti/nativesample/Bobber"), since a product is a file and ':' is no file name
        // character on Windows.
        String NativeProductPath(StringView className)
        {
            String path(u8"Native/");
            for (usize i = 0; i < className.Size(); ++i)
            {
                if (className[i] == u8':' && i + 1 < className.Size() && className[i + 1] == u8':')
                {
                    path.PushBack(u8'/');
                    ++i;
                }
                else
                    path.PushBack(className[i]);
            }
            return path;
        }

        // Every file under `folder` (a path in the sources), as paths within Code/, but for what
        // `passBy` passes.
        void ListCode(foundation::vfs::IEnumerableFileSystem& files, StringView folder, StringView inCode,
                      const Function<bool(StringView, bool)>& passBy, Array<String>& out)
        {
            Array<foundation::vfs::DirEntry> entries;
            if (!files.Enumerate(folder, entries).IsOk())
                return;
            for (const foundation::vfs::DirEntry& entry : entries)
            {
                const String path = PathJoin(folder, entry.name.AsView());
                const String within = inCode.IsEmpty() ? entry.name : PathJoin(inCode, entry.name.AsView());
                if (passBy && passBy(within.AsView(), entry.isDirectory))
                    continue;
                if (entry.isDirectory)
                    ListCode(files, path.AsView(), within.AsView(), passBy, out);
                else
                    out.PushBack(within);
            }
        }

        // Where a record of the file `pathInCode` (or of a class it declares, `name`) puts its product.
        [[nodiscard]] String ProductPath(StringView pathInCode, StringView name)
        {
            const StringView folder = PathParent(pathInCode);
            const String group = folder.IsEmpty() ? String(kCodeGroup) : PathJoin(kCodeGroup, folder);
            return PathJoin(group.AsView(), name);
        }
    }

    Array<CodeRecord> ListCodeRecords(IAllocator& allocator, foundation::vfs::IFileSystem& sources,
                                      const Function<bool(StringView, bool)>& passBy)
    {
        Array<String> files(allocator);
        if (foundation::vfs::IEnumerableFileSystem* enumerable = sources.AsEnumerable())
            ListCode(*enumerable, kCodeGroup, StringView{}, passBy, files);

        Array<CodeRecord> records(allocator);
        // The project files first: a C# class names the assembly of the nearest one above it.
        struct Project
        {
            String language;
            String folder; // within Code/
            Guid id;
        };
        Array<Project> projects(allocator);
        for (const String& file : files)
        {
            const String extension = FileExtensionLower(file.AsView());
            const StringView language = ScriptAssemblyCookRegistry::Get().LanguageOfProject(extension.AsView());
            if (language.IsEmpty())
                continue;
            Project project{String(language), String(PathParent(file.AsView())), Guid{}};
            project.id = ScriptAssemblyId(language, project.folder.AsView());
            RefPtr<ScriptAssemblyCode> asset = MakeRef<ScriptAssemblyCode>(allocator);
            asset->fileName = foundation::vfs::SourcePath(PathJoin(kCodeGroup, file.AsView()).AsView());
            asset->language = project.language;
            records.PushBack(CodeRecord{project.id, ProductPath(file.AsView(), PathFilename(file.AsView())), asset, project.language, String{}});
            projects.PushBack(Move(project));
        }

        AssetBuildContext reading{allocator};
        reading.sources = &sources;
        for (const String& file : files)
        {
            const String extension = FileExtensionLower(file.AsView());
            const ScriptBackendDesc* backend = ScriptBackendRegistry::Get().FindByExtension(extension.AsView());
            if (backend == nullptr)
                continue;
            const StringView language = backend->languageId.AsView();
            const String sourcePath = PathJoin(kCodeGroup, file.AsView());
            IScriptLanguageCook* cook = ScriptLanguageCookRegistry::Get().FindByLanguage(language);
            if (cook != nullptr && cook->BuildsInAssembly())
            {
                // The nearest project of its language whose folder holds it.
                const Project* holder = nullptr;
                for (const Project& project : projects)
                {
                    if (project.language.AsView() != language)
                        continue;
                    const StringView folder = project.folder.AsView();
                    const bool holds = folder.IsEmpty() || (file.Size() > folder.Size() && file.AsView().StartsWith(folder) &&
                                                            file[folder.Size()] == utf8char('/'));
                    if (holds && (holder == nullptr || folder.Size() > holder->folder.Size()))
                        holder = &project;
                }
                String text;
                if (holder != nullptr && DefaultAssetBuilder::ReadSourceText(reading, sourcePath.AsView(), text).IsOk())
                {
                    for (const DeclaredScriptClass& declared : cook->ListClasses(text.AsView()))
                    {
                        const Guid id = BehaviorClassId(language, declared.name.AsView());
                        bool known = false; // a partial class declared in several files: one record
                        for (const CodeRecord& record : records)
                            known = known || record.id == id;
                        if (known)
                            continue;
                        RefPtr<ScriptClassCode> asset = MakeRef<ScriptClassCode>(allocator);
                        asset->fileName = foundation::vfs::SourcePath(sourcePath.AsView());
                        asset->language = String(language);
                        asset->className = declared.name;
                        asset->assembly = holder->id;
                        records.PushBack(CodeRecord{id, ProductPath(file.AsView(), declared.name.AsView()), asset, String(language), declared.name});
                    }
                    continue;
                }
                // No project holds it, or it does not read: a record of the file, whose cook says why.
            }
            RefPtr<ScriptClassCode> asset = MakeRef<ScriptClassCode>(allocator);
            asset->fileName = foundation::vfs::SourcePath(sourcePath.AsView());
            asset->language = String(language);
            records.PushBack(CodeRecord{BehaviorClassId(language, file.AsView()), ProductPath(file.AsView(), PathFilename(file.AsView())),
                                        asset, String(language), file});
        }

        // The native classes the loaded plugins register; the engine's own bases are none.
        for (const TypeInfo* type : GlobalTypeRegistry().All())
        {
            if (NativeBehaviorKindOf(*type) == BehaviorKind::None ||
                StringView(reinterpret_cast<const utf8char*>(type->namespaceName)) ==
                    StringView(reinterpret_cast<const utf8char*>(kNativeBehaviorNamespace)))
                continue;
            RefPtr<NativeBehaviorCode> asset = MakeRef<NativeBehaviorCode>(allocator);
            asset->className = Format(u8"{}::{}", StringView(reinterpret_cast<const utf8char*>(type->namespaceName)),
                                      StringView(reinterpret_cast<const utf8char*>(type->name)));
            const Guid id = BehaviorClassId(kNativeLanguage, asset->className.AsView());
            records.PushBack(CodeRecord{id, NativeProductPath(asset->className.AsView()), asset, String(kNativeLanguage), asset->className});
        }
        return records;
    }
}
