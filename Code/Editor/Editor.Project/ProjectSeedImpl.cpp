// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// editor.project - the starter content a new project is seeded with. The editor's New Project and
// the MCP project_create both run this one function, so every new project ships a font (the
// engine's built-in font is not in a dist). And the content an older project gains on its upgrade:
// its first quality level.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

module editor.project;

import foundation.core;
import foundation.vfs;
import foundation.content;
import pipeline.core;
import pipeline.importer;
import fonts.pipeline;
import texture.pipeline;
import render.pipeline; // a quality level (RenderQualityAsset)
import script.pipeline; // the language cooks (a C# class's name in an older project's code assets), ListCodeRecords
import :code_tooling;   // what under Code/ is no code (CodeBuildOutputFolders, IsCodeToolingFile)
import foundation.xml;  // the scenes' and prefabs' text, rewritten in place (NameBehaviorsByKey)
import foundation.script; // kNativeLanguage
import foundation.script.resource; // BehaviorClassKey

using namespace foundation::core;

namespace editor
{
    namespace
    {
        // The group `name` under the project's root group, made if absent.
        foundation::content::Group* GroupNamed(foundation::content::Group* root, StringView name)
        {
            foundation::content::Group* group = root->GetGroup(name);
            return (group != nullptr) ? group : root->CreateGroup(name);
        }
    }

    namespace
    {
        // Every instance under `group`, its subgroups' included.
        void CollectInstances(foundation::content::Group& group, Array<foundation::content::Instance*>& out)
        {
            for (foundation::content::Instance* instance : group.Instances())
                out.PushBack(instance);
            for (foundation::content::Group* child : group.Groups())
                CollectInstances(*child, out);
        }

        // Points `instance`'s asset at `fileName`, keeping everything else it holds.
        bool Repoint(foundation::content::Instance& instance, RefPtr<ISerializable>& object, pipeline::Asset& asset, StringView fileName)
        {
            asset.fileName = foundation::vfs::SourcePath(fileName);
            return instance.WriteObject(*object).IsOk();
        }
    }

    namespace
    {
        // The folder an asset's file belongs in: its group's. Code is no asset: it stays where it is.
        String GroupFolderOf(const foundation::content::Instance& instance) { return instance.OwningGroup().Path(); }

        // `file` in `folder` ("" is the sources' root).
        String InFolder(StringView folder, StringView file) { return folder.IsEmpty() ? String(file) : PathJoin(folder, file); }

        // Removes `folder` (a file's old folder, as a source path) and its parents while they are
        // empty, `diskOf` naming each on disk.
        template <typename DiskOf>
        void RemoveEmptyFolders(StringView folder, DiskOf&& diskOf)
        {
            String at(folder);
            while (!at.IsEmpty() && at.AsView() != pipeline::kCodeGroup)
            {
                const String full = diskOf(at.AsView());
                bool empty = true;
                (void)ListDirectory(full.AsView(), [](void* flag, StringView, bool) { *static_cast<bool*>(flag) = false; }, &empty);
                if (!empty || !DirectoryExists(full.AsView()) || !RemoveDirectory(full.AsView()))
                    return;
                at = String(PathParent(at.AsView()));
            }
        }
    }

    u32 EditorProject::PlaceInGroupFolders(Span<foundation::content::Instance* const> assets)
    {
        const String ledger = pipeline::ImportLedgerPath(CacheRoot().AsView());
        // Every asset's file and the folder its group asks for, across the whole project: a file
        // moves only when every asset naming it asks for the same folder. Only an asset whose
        // header names a file is read: most (a model's clips, meshes and materials) name none, and
        // reading them all held each open and each group rename for minutes in a large project.
        struct Use
        {
            foundation::content::Instance* instance = nullptr;
            String folder;
        };
        HashMap<String, Array<Use>> uses(*m_allocator);
        Array<foundation::content::Instance*> all(*m_allocator);
        CollectInstances(*SourceDb().RootGroup(), all);
        for (foundation::content::Instance* instance : all)
        {
            if (instance->SourceName().IsEmpty())
                continue;
            RefPtr<ISerializable> object = instance->ReadObject();
            const auto* asset = Cast<pipeline::Asset>(object.Get());
            if (asset == nullptr || asset->fileName.IsEmpty())
                continue;
            const String file(asset->fileName.View());
            Array<Use>* list = uses.Find(file);
            if (list == nullptr)
            {
                uses.InsertOrAssign(file, Array<Use>(*m_allocator));
                list = uses.Find(file);
            }
            list->PushBack(Use{instance, GroupFolderOf(*instance)});
        }

        // Which files are companions (a .gltf's sidecars), and of which files: a companion moves only
        // with the file it belongs to, never on its own (it would leave that file's relative path
        // behind), and a file whose companion another file also names stays where it is (moving
        // the companion would break the other's path).
        HashMap<String, Array<String>> ownersOf(*m_allocator);
        for (auto& entry : uses)
        {
            RefPtr<ISerializable> object = entry.value[0].instance->ReadObject();
            const auto* asset = Cast<pipeline::Asset>(object.Get());
            if (asset == nullptr)
                continue;
            const StringView folder = PathParent(entry.key.AsView());
            for (const String& uri : asset->CompanionFiles(SourceFile(entry.key.AsView()).AsView()))
            {
                const String companion = InFolder(folder, uri.AsView());
                Array<String>* owners = ownersOf.Find(companion);
                if (owners == nullptr)
                {
                    ownersOf.InsertOrAssign(companion, Array<String>(*m_allocator));
                    owners = ownersOf.Find(companion);
                }
                owners->PushBack(entry.key);
            }
        }

        // Repoints every asset that names `from` to `to`, and carries the ledger's origin.
        auto repoint = [&](StringView from, StringView to)
        {
            if (const Array<Use>* list = uses.Find(String(from)))
                for (const Use& use : *list)
                {
                    RefPtr<ISerializable> object = use.instance->ReadObject();
                    if (auto* asset = Cast<pipeline::Asset>(object.Get()))
                        (void)Repoint(*use.instance, object, *asset, to);
                }
            const String origin = pipeline::ImportOriginOf(ledger.AsView(), from);
            if (!origin.IsEmpty())
                pipeline::RecordImportOrigin(ledger.AsView(), to, origin.AsView());
        };

        auto diskOf = [this](StringView sourceName) { return SourceFile(sourceName); };
        u32 moved = 0;
        Array<String> done(*m_allocator);
        for (foundation::content::Instance* instance : assets)
        {
            if (instance->SourceName().IsEmpty())
                continue;
            RefPtr<ISerializable> object = instance->ReadObject();
            const auto* asset = Cast<pipeline::Asset>(object.Get());
            if (asset == nullptr || asset->fileName.IsEmpty())
                continue;
            const String file(asset->fileName.View());
            bool already = false;
            for (const String& d : done)
                already = already || d == file;
            if (already)
                continue;
            done.PushBack(file);
            const Array<Use>* list = uses.Find(file);
            const String folder = GroupFolderOf(*instance);
            bool agreed = list != nullptr;
            if (list != nullptr)
                for (const Use& use : *list)
                    agreed = agreed && use.folder == folder;
            if (!agreed || PathParent(file.AsView()) == folder.AsView())
                continue; // shared across groups, or in its folder already
            if (ownersOf.Find(file) != nullptr)
                continue; // another file's companion: it moves with that file

            const String fromDisk = SourceFile(file.AsView());
            if (!FileExists(fromDisk.AsView()))
                continue; // a missing file: its asset says so, nothing to move
            // Its name in the folder, the next free one when another file has it.
            const StringView stem = pipeline::FileStemOf(pipeline::FileNameOf(file.AsView()));
            const StringView name = pipeline::FileNameOf(file.AsView());
            const StringView extension = name.SubStr(stem.Size(), name.Size() - stem.Size());
            String target = InFolder(folder.AsView(), name);
            for (u32 n = 2; FileExists(SourceFile(target.AsView()).AsView()); ++n)
                target = InFolder(folder.AsView(), Format(u8"{}.{}{}", stem, n, extension).AsView());

            // Its companions, which keep their places relative to it; none may land on a file.
            const StringView oldFolder = PathParent(file.AsView());
            const Array<String> companions = asset->CompanionFiles(fromDisk.AsView());
            bool clear = true;
            bool sharedCompanion = false;
            for (const String& companion : companions)
            {
                clear = clear && !FileExists(SourceFile(InFolder(folder.AsView(), companion.AsView()).AsView()).AsView());
                const Array<String>* owners = ownersOf.Find(InFolder(oldFolder, companion.AsView()));
                sharedCompanion = sharedCompanion || (owners != nullptr && owners->Size() > 1);
            }
            if (sharedCompanion)
            {
                LOG_WARNING(u8"Project", u8"{} stays: a file beside it belongs to another file too", file);
                continue;
            }
            if (!clear)
            {
                LOG_WARNING(u8"Project", u8"{} stays: a file beside it would land on another in {}", file, folder);
                continue;
            }
            const String toDisk = SourceFile(target.AsView());
            (void)CreateDirectories(PathParent(toDisk.AsView()));
            if (!FileMove(fromDisk.AsView(), toDisk.AsView()))
            {
                LOG_ERROR(u8"Project", u8"{} could not be moved to {}", file, target);
                continue;
            }
            repoint(file.AsView(), target.AsView());
            for (const String& companion : companions)
            {
                const String from = InFolder(oldFolder, companion.AsView());
                const String to = InFolder(folder.AsView(), companion.AsView());
                const String companionDisk = SourceFile(from.AsView());
                if (!FileExists(companionDisk.AsView()))
                    continue;
                const String companionTo = SourceFile(to.AsView());
                (void)CreateDirectories(PathParent(companionTo.AsView()));
                if (FileMove(companionDisk.AsView(), companionTo.AsView()))
                {
                    repoint(from.AsView(), to.AsView());
                    done.PushBack(from);
                    RemoveEmptyFolders(PathParent(from.AsView()), diskOf);
                }
            }
            RemoveEmptyFolders(oldFolder, diskOf);
            ++moved;
        }
        return moved;
    }

    Array<pipeline::CodeRecord> EditorProject::ListCode() const
    {
        const Array<String> buildOutput = CodeBuildOutputFolders();
        const auto passBy = [&buildOutput](StringView pathInCode, bool folder)
        {
            if (folder)
                return IsSkippedCodeFolder(PathFilename(pathInCode), Span<const String>{buildOutput.Data(), buildOutput.Size()});
            return IsCodeToolingFile(pathInCode);
        };
        return pipeline::ListCodeRecords(*m_allocator, *m_sourcesMount, passBy);
    }

    void EditorProject::EnableLanguagesInUse(EditorProject& project)
    {
        ProjectSettings& settings = project.m_settings;
        // The sources with Code/ laid in: an older project's scripts may still sit in Sources/,
        // before NameBehaviorsByKey moves them.
        UniquePtr<foundation::vfs::NativeFileSystem> sourceFs;
        for (const ProjectSettings::LanguageBecamePlugin& language : ProjectSettings::kLanguagesBecamePlugins)
        {
            if (!settings.ReadBefore(language.leftAt) || settings.FindPlugin(language.id) != nullptr)
            {
                continue;
            }
            if (!sourceFs)
            {
                sourceFs = MakeUnique<foundation::vfs::NativeFileSystem>(project.Allocator(), project.SourcesRoot().AsView(), project.Allocator());
                project.LinkSourceFolders(*sourceFs);
            }
            // A file of the language, or its project file (C#'s .csproj) before any class is
            // written in it.
            bool used = !pipeline::ListSourcesUnder(*sourceFs, StringView{}, language.sourceExtension).IsEmpty();
            if (!used && !language.projectExtension.IsEmpty())
                used = !pipeline::ListSourcesUnder(*sourceFs, StringView{}, language.projectExtension).IsEmpty();
            if (used)
            {
                foundation::runtime::EnabledPlugin entry;
                entry.id = String(language.id);
                settings.plugins.PushBack(Move(entry));
                LOG_INFO(u8"Project", u8"enabled the {} plugin: the project's scripts use it", language.id);
            }
        }
    }

    void EditorProject::PlaceAllFiles()
    {
        EditorProject& project = *this;
        const StringView code = pipeline::kCodeGroup;
        const String sourcesRoot = project.SourcesRoot();
        Array<foundation::content::Instance*> instances;
        CollectInstances(*project.SourceDb().RootGroup(), instances);

        // A folder Sources/Code from before would be hidden by Code/: renamed first, and the assets
        // naming files in it follow it.
        const String hidden = PathJoin(sourcesRoot.AsView(), code);
        if (DirectoryExists(hidden.AsView()))
        {
            String renamed = Format(u8"{}.moved", code);
            for (u32 n = 2; DirectoryExists(PathJoin(sourcesRoot.AsView(), renamed.AsView()).AsView()); ++n)
                renamed = Format(u8"{}.moved{}", code, n);
            if (!FileMove(hidden.AsView(), PathJoin(sourcesRoot.AsView(), renamed.AsView()).AsView()))
            {
                LOG_ERROR(u8"Project", u8"Sources/{} could not be renamed, so the project's code stays under Sources/ for now", code);
                return;
            }
            LOG_WARNING(u8"Project", u8"Sources/{} is now Sources/{}: Code/ is the project's code folder", code, renamed);
            m_codeFolderRenamedTo = renamed; // the code assets naming files in it are placed as they go (NameBehaviorsByKey)
            for (foundation::content::Instance* instance : instances)
            {
                StringView rest;
                if (!foundation::vfs::AfterFolder(instance->SourceName(), code, rest))
                    continue;
                RefPtr<ISerializable> object = instance->ReadObject();
                auto* asset = Cast<pipeline::Asset>(object.Get());
                if (asset != nullptr && foundation::vfs::AfterFolder(asset->fileName.View(), code, rest))
                    (void)Repoint(*instance, object, *asset, PathJoin(renamed.AsView(), rest).AsView());
            }
        }

        const u32 moved = project.PlaceInGroupFolders(Span<foundation::content::Instance* const>{instances.Data(), instances.Size()});
        if (moved > 0)
            LOG_INFO(u8"Project", u8"moved {} file(s) into their groups' folders", moved);
    }

    namespace
    {
        namespace xml = foundation::xml;
        using foundation::script::BehaviorClassKey;

        // The child element <tag name="name"> of `parent`, null when it has none.
        xml::XmlElement* Child(const xml::XmlElement& parent, StringView tag, StringView name)
        {
            for (xml::XmlElement* child = parent.FirstChildElement(); child != nullptr; child = child->NextSiblingElement())
                if (child->TagName() == tag && child->GetAttribute(u8"name") == name)
                    return child;
            return nullptr;
        }

        String TextOf(const xml::XmlElement& element)
        {
            String text;
            element.GetTextContent(text);
            return text;
        }

        // The version a payload's data versions record (one entry), null when it records none.
        xml::XmlElement* VersionOf(const xml::XmlElement& holder)
        {
            xml::XmlElement* versions = Child(holder, u8"array", u8"dataVersions");
            return versions != nullptr ? Child(*versions, u8"u32", u8"version") : nullptr;
        }

        // Names each behavior a scene's or a prefab's text holds by its key, in the shape it is
        // serialized in: a component record (an entity's, or a prefab instance's override) of type
        // `behavior`, whose behaviors' `class` was an asset's id at version 1, and the
        // `sceneBehavior` settings, whose `class` was one before version 3. Each id becomes its key
        // with its language before it. A record naming an id no key is known for stays as it is.
        struct BehaviorRenamer
        {
            const HashMap<Guid, BehaviorClassKey>& keys;
            Array<String>& unknown;
            xml::XmlDocument& document;

            // Whether every `class` under `holder` names a key (or none).
            [[nodiscard]] bool Known(const xml::XmlElement& holder) const
            {
                for (xml::XmlElement* child = holder.FirstChildElement(); child != nullptr; child = child->NextSiblingElement())
                {
                    if (child->TagName() != StringView(u8"string") || child->GetAttribute(u8"name") != StringView(u8"class"))
                        continue;
                    Guid id;
                    const String text = TextOf(*child);
                    if (!Guid::TryParse(text.AsView(), id) || (!id.IsNil() && keys.Find(id) == nullptr))
                    {
                        unknown.PushBack(text);
                        return false;
                    }
                }
                return true;
            }

            void Rename(xml::XmlElement& holder)
            {
                for (xml::XmlElement* child = holder.FirstChildElement(); child != nullptr; child = child->NextSiblingElement())
                {
                    if (child->TagName() != StringView(u8"string") || child->GetAttribute(u8"name") != StringView(u8"class"))
                        continue;
                    Guid id;
                    (void)Guid::TryParse(TextOf(*child).AsView(), id);
                    const BehaviorClassKey* key = id.IsNil() ? nullptr : keys.Find(id);
                    xml::XmlElement* language = document.CreateElement(u8"string");
                    language->SetAttribute(u8"name", u8"language");
                    language->SetTextContent(key != nullptr ? key->language.AsView() : StringView{});
                    holder.InsertBefore(language, child);
                    child->SetTextContent(key != nullptr ? key->key.AsView() : StringView{});
                }
            }

            // Whether it changed anything at `element` or under it.
            bool Visit(xml::XmlElement& element)
            {
                bool changed = false;
                const xml::XmlElement* type = Child(element, u8"string", u8"type");
                xml::XmlElement* data = Child(element, u8"object", u8"data");
                if (type != nullptr && data != nullptr && TextOf(*type) == StringView(u8"behavior"))
                {
                    xml::XmlElement* version = VersionOf(*data);
                    xml::XmlElement* list = Child(*data, u8"array", u8"behaviors");
                    if (version != nullptr && TextOf(*version) == StringView(u8"1") && (list == nullptr || Known(*list)))
                    {
                        if (list != nullptr)
                            Rename(*list);
                        version->SetTextContent(u8"2");
                        changed = true;
                    }
                }
                const xml::XmlElement* system = Child(element, u8"string", u8"system");
                xml::XmlElement* settings = Child(element, u8"object", u8"settings");
                if (system != nullptr && settings != nullptr && TextOf(*system) == StringView(u8"sceneBehavior"))
                {
                    xml::XmlElement* version = VersionOf(element);
                    if (version != nullptr && TextOf(*version) == StringView(u8"2") && Known(*settings))
                    {
                        Rename(*settings);
                        version->SetTextContent(u8"3");
                        changed = true;
                    }
                }
                for (xml::XmlElement* child = element.FirstChildElement(); child != nullptr; child = child->NextSiblingElement())
                    changed = Visit(*child) || changed;
                return changed;
            }
        };
    }

    namespace
    {
        // What an older project's code asset recorded: its file, its language and its class.
        struct CodeEnvelope
        {
            String fileName;
            String language;
            String className;
        };

        // Reads a code asset's envelope as text: its payload's strings by name.
        bool ReadCodeEnvelope(IAllocator& allocator, const foundation::content::Instance& instance, CodeEnvelope& out)
        {
            UniquePtr<IStream> stream = instance.OpenEnvelope();
            if (!stream)
                return false;
            Array<byte> bytes(allocator);
            bytes.Resize(static_cast<usize>(stream->Size()));
            if (stream->Read(bytes.Data(), bytes.Size()) != bytes.Size())
                return false;
            xml::XmlDocument document(allocator);
            if (document.Parse(StringView(reinterpret_cast<const utf8char*>(bytes.Data()), bytes.Size())) != xml::XmlResult::Ok ||
                document.RootElement() == nullptr)
                return false;
            const xml::XmlElement* payload = Child(*document.RootElement(), u8"object", u8"payload");
            if (payload == nullptr)
                return false;
            const auto field = [payload](StringView name)
            {
                const xml::XmlElement* element = Child(*payload, u8"string", name);
                return element != nullptr ? TextOf(*element) : String{};
            };
            out.fileName = field(u8"fileName");
            out.language = field(u8"language");
            // A script's record named a C# class by its full name from version 3; version 1 held a
            // short name, which names nothing now. A native record's has always been its name.
            const xml::XmlElement* version = VersionOf(*document.RootElement());
            const bool script = instance.TypeName() == StringView(u8"ScriptClassAsset");
            if (!script || (version != nullptr && TextOf(*version) == StringView(u8"3")))
                out.className = field(u8"className");
            return true;
        }
    }

    String EditorProject::PlaceOldCode(const foundation::content::Instance& instance, StringView fileName)
    {
        // A project from before Code/ kept its code among the other files, in its group's folder,
        // or in a Sources/Code that PlaceAllFiles renamed: the file goes to Code/, in its group's
        // folder there, as the last thing its asset does.
        const StringView code = pipeline::kCodeGroup;
        StringView rest;
        const bool inCode = foundation::vfs::AfterFolder(fileName, code, rest) && !rest.IsEmpty();
        if (fileName.IsEmpty() || (inCode && FileExists(m_sourcesMount->FullPath(fileName).AsView())))
            return String(fileName);
        String from = m_sourcesMount->FullPath(fileName);
        if (inCode && !m_codeFolderRenamedTo.IsEmpty())
            from = PathJoin(PathJoin(SourcesRoot().AsView(), m_codeFolderRenamedTo.AsView()).AsView(), rest);
        if (!FileExists(from.AsView()))
            return String(fileName); // gone: what names it is reported missing
        const String group = instance.OwningGroup().Path();
        const String folder = group.IsEmpty() ? String(code) : PathJoin(code, group.AsView());
        const String placed = PathJoin(folder.AsView(), PathFilename(fileName));
        const String to = m_sourcesMount->FullPath(placed.AsView());
        if (FileExists(to.AsView()))
        {
            LOG_WARNING(u8"Project", u8"'{}' stays where it is: {} holds a file of its name", fileName, folder);
            return String(fileName);
        }
        (void)CreateDirectories(PathParent(to.AsView()));
        if (!FileMove(from.AsView(), to.AsView()))
        {
            LOG_ERROR(u8"Project", u8"'{}' could not move into {}", fileName, folder);
            return String(fileName);
        }
        // The folders it leaves empty go, as a group's move leaves none.
        const StringView restFolder = PathParent(rest);
        const String left = !inCode                ? String(PathParent(fileName))
                            : restFolder.IsEmpty() ? m_codeFolderRenamedTo
                                                   : PathJoin(m_codeFolderRenamedTo.AsView(), restFolder);
        const String sourcesRoot = SourcesRoot();
        RemoveEmptyFolders(left.AsView(), [&sourcesRoot](StringView at) { return PathJoin(sourcesRoot.AsView(), at); });
        return placed;
    }

    u32 EditorProject::UpgradeAssets()
    {
        foundation::content::ContentDatabase& db = SourceDb();
        Array<foundation::content::Instance*> instances(*m_allocator);
        CollectInstances(*db.RootGroup(), instances);

        // One fresh object of each type names its upgrade: empty for a type with none or one done.
        HashMap<String, String> upgradeOfType(*m_allocator);
        HashSet<String> failed(*m_allocator);
        const auto upgradeOf = [&](const foundation::content::Instance& instance) -> StringView
        {
            const String key = Format(u8"{}::{}", instance.TypeNamespace(), instance.TypeName());
            if (const String* known = upgradeOfType.Find(key))
                return known->AsView();
            String name;
            const String space(instance.TypeNamespace());
            const String typeName(instance.TypeName());
            const TypeInfo* type = db.Types().FindByName(reinterpret_cast<const char*>(space.CStr()),
                                                         reinterpret_cast<const char*>(typeName.CStr()));
            RefPtr<ISerializable> probe = type != nullptr ? db.Serializables().Create(type->id) : RefPtr<ISerializable>{};
            if (const auto* asset = Cast<pipeline::Asset>(probe.Get()))
            {
                name = String(asset->UpgradeName());
                for (const String& done : m_settings.assetUpgrades)
                    if (done == name)
                        name.Clear();
            }
            return upgradeOfType.InsertOrAssign(key, name).AsView();
        };

        u32 upgraded = 0;
        for (foundation::content::Instance* instance : instances)
        {
            if (!PluginOfContent(instance->Path().AsView()).IsEmpty())
                continue; // the plugin's, not the project's to rewrite
            const String name(upgradeOf(*instance));
            if (name.IsEmpty())
                continue;
            RefPtr<ISerializable> object = instance->ReadObject();
            auto* asset = Cast<pipeline::Asset>(object.Get());
            if (asset == nullptr || !asset->NeedsUpgrade())
                continue;
            Status status = asset->Upgrade(*m_allocator, SourcesMount());
            if (status.IsOk())
                status = instance->WriteObject(*object);
            if (!status.IsOk())
            {
                LOG_WARNING(u8"Project", u8"{}: upgrade {} failed (error {})", instance->Path(), name, static_cast<u32>(status.Code()));
                failed.Insert(name);
                continue;
            }
            ++upgraded;
        }

        bool recorded = false;
        for (const auto& entry : upgradeOfType)
        {
            if (entry.value.IsEmpty() || failed.Contains(entry.value))
                continue;
            bool listed = false;
            for (const String& done : m_settings.assetUpgrades)
                listed = listed || done == entry.value;
            if (!listed)
            {
                m_settings.assetUpgrades.PushBack(entry.value);
                recorded = true;
            }
        }
        if (upgraded > 0)
            LOG_INFO(u8"Project", u8"upgraded {} assets", upgraded);
        if (recorded && !SaveSettings().IsOk())
            LOG_WARNING(u8"Project", u8"the manifest was not saved: its asset upgrades run again next open");
        return upgraded;
    }

    EditorProject::BehaviorNaming EditorProject::NameBehaviorsByKey()
    {
        BehaviorNaming naming;
        Array<foundation::content::Instance*> all(*m_allocator);
        CollectInstances(*m_sourceDb->RootGroup(), all);

        // What each code asset names, from what its envelope records: read as text, since the types
        // that wrote them are gone.
        const StringView scriptType = u8"ScriptClassAsset";
        const StringView nativeType = u8"NativeBehaviorAsset";
        const StringView assemblyType = u8"ScriptAssemblyAsset";
        HashMap<Guid, BehaviorClassKey> keys;
        Array<foundation::content::Instance*> named(*m_allocator);
        struct OldAssembly
        {
            foundation::content::Instance* instance = nullptr;
            String language;
        };
        Array<OldAssembly> assemblies(*m_allocator);
        HashSet<String> languagesUnnamed; // a language some class asset of which no key names
        pipeline::AssetBuildContext reading{*m_allocator};
        reading.sources = m_sourcesMount.Get();
        for (foundation::content::Instance* instance : all)
        {
            const StringView type = instance->TypeName();
            if (type != scriptType && type != nativeType && type != assemblyType)
                continue;
            CodeEnvelope envelope;
            if (!ReadCodeEnvelope(*m_allocator, *instance, envelope))
            {
                naming.unnamed.PushBack(Format(u8"{} (its record does not read)", instance->Path()));
                continue;
            }
            if (type != nativeType)
                envelope.fileName = PlaceOldCode(*instance, envelope.fileName.AsView());
            if (type == assemblyType)
            {
                assemblies.PushBack(OldAssembly{instance, Move(envelope.language)});
                continue;
            }
            if (type == nativeType)
            {
                keys.InsertOrAssign(instance->Id(), BehaviorClassKey{String(foundation::script::kNativeLanguage), envelope.className});
                named.PushBack(instance);
                continue;
            }
            const String language = envelope.language.IsEmpty() ? String(u8"angelscript") : envelope.language; // as an asset without one played
            const StringView file = envelope.fileName.AsView();
            const String codePrefix = Format(u8"{}/", pipeline::kCodeGroup);
            String key;
            const pipeline::IScriptLanguageCook* cook = pipeline::ScriptLanguageCookRegistry::Get().FindByLanguage(language.AsView());
            if (cook != nullptr && cook->BuildsInAssembly())
            {
                // A class built into an assembly is named by its full type name: the one its record
                // gives, else the one class its file declares deriving from a kind.
                key = envelope.className;
                String text;
                if (key.IsEmpty() && pipeline::DefaultAssetBuilder::ReadSourceText(reading, file, text).IsOk())
                {
                    usize behaviors = 0;
                    for (const pipeline::DeclaredScriptClass& declared : cook->ListClasses(text.AsView()))
                    {
                        if (declared.kind == foundation::script::BehaviorKind::None)
                            continue;
                        key = declared.name;
                        ++behaviors;
                    }
                    if (behaviors == 0)
                    {
                        // A file of helpers declares no behavior, so nothing names its asset: it goes.
                        named.PushBack(instance);
                        continue;
                    }
                    if (behaviors != 1)
                        key = String{};
                }
            }
            else if (file.StartsWith(codePrefix.AsView()))
            {
                key = String(file.SubStr(codePrefix.Size(), file.Size() - codePrefix.Size()));
            }
            if (key.IsEmpty())
            {
                naming.unnamed.PushBack(Format(u8"{} ({})", instance->Path(), file));
                languagesUnnamed.Insert(language);
                continue;
            }
            keys.InsertOrAssign(instance->Id(), BehaviorClassKey{language, Move(key)});
            named.PushBack(instance);
        }
        if (named.IsEmpty() && assemblies.IsEmpty() && m_settings.runBehaviorIdBeforeKeys.IsNil())
            return naming;

        // The scenes' and prefabs' text, rewritten where it names a behavior by its asset.
        Array<String> unknown(*m_allocator);
        for (foundation::content::Instance* instance : all)
        {
            if (instance->TypeName() != StringView(u8"SceneDocument") && instance->TypeName() != StringView(u8"PrefabDocument"))
                continue;
            UniquePtr<IStream> stream = instance->ReadData(u8"scene");
            if (!stream)
                continue;
            Array<byte> bytes(*m_allocator);
            bytes.Resize(static_cast<usize>(stream->Size()));
            if (stream->Read(bytes.Data(), bytes.Size()) != bytes.Size())
                continue;
            xml::XmlDocument document(*m_allocator);
            if (document.Parse(StringView(reinterpret_cast<const utf8char*>(bytes.Data()), bytes.Size())) != xml::XmlResult::Ok ||
                document.RootElement() == nullptr)
                continue; // a binary stream, or one that does not read: the scene's load says why
            BehaviorRenamer renamer{keys, unknown, document};
            if (!renamer.Visit(*document.RootElement()))
                continue;
            xml::XmlWriteSettings write = xml::XmlWriteSettings::Default();
            write.OmitDeclaration = true; // as the scene serializer writes it
            String text;
            document.WriteTo(text, write);
            if (!instance->WriteData(u8"scene", Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size()),
                                     foundation::content::StreamEncoding::Text)
                     .IsOk())
            {
                LOG_ERROR(u8"Project", u8"'{}' names its behaviors by their assets still: it did not write", instance->Path());
                continue;
            }
            ++naming.sourcesRewritten;
        }
        for (const String& id : unknown)
            naming.unnamed.PushBack(Format(u8"{} (named by a scene or prefab; no asset has it)", id));

        // The run behavior.
        if (!m_settings.runBehaviorIdBeforeKeys.IsNil())
        {
            if (const BehaviorClassKey* key = keys.Find(m_settings.runBehaviorIdBeforeKeys))
            {
                m_settings.runBehaviorLanguage = key->language;
                m_settings.runBehaviorClass = key->key;
                naming.runBehaviorNamed = true;
            }
            else
            {
                naming.unnamed.PushBack(String(u8"the run behavior (its asset is gone): pick it again in the project settings"));
            }
            m_settings.runBehaviorIdBeforeKeys = Guid{};
            if (!SaveSettings().IsOk())
                LOG_ERROR(u8"Project", u8"the run behavior is named by its key now, but the manifest did not save");
        }

        // The assets whose behaviors are named by key go, their files staying: they are the code.
        // A project's assembly asset goes with its language's classes, unless one of them stays.
        for (const OldAssembly& assembly : assemblies)
            if (!languagesUnnamed.Contains(assembly.language))
                named.PushBack(assembly.instance);
        for (foundation::content::Instance* instance : named)
        {
            const String path = instance->Path();
            if (m_sourceDb->DeleteInstance(instance->Id()).IsOk())
                ++naming.assetsRemoved;
            else
                LOG_ERROR(u8"Project", u8"the code asset '{}' did not go", path);
        }
        LOG_INFO(u8"Project", u8"behaviors are named by their keys now: {} scene(s) and prefab(s) rewritten, {} code asset(s) removed",
                 naming.sourcesRewritten, naming.assetsRemoved);
        for (const String& left : naming.unnamed)
            LOG_WARNING(u8"Project", u8"not named by a key: {}", left);
        return naming;
    }

    void EditorProject::UpgradeToQualityLevels(EditorProject& project, u32 msaa)
    {
        ProjectSettings& settings = project.Settings();
        foundation::content::Group* group = GroupNamed(project.SourceDb().RootGroup(), u8"Quality");
        foundation::content::Instance* instance = group != nullptr ? group->GetInstance(u8"Default") : nullptr;
        if (instance == nullptr && group != nullptr)
        {
            instance = group->CreateInstance(u8"Default", pipeline::RenderQualityAsset::StaticType());
        }
        pipeline::RenderQualityAsset asset;
        asset.values.label = String(u8"Default");
        asset.values.msaaSamples = msaa;
        if (instance == nullptr || instance->TypeName() != StringView(u8"RenderQualityAsset") ||
            !instance->WriteObject(asset).IsOk())
        {
            LOG_ERROR(u8"Project", u8"the upgrade to quality levels could not write Quality/Default: the project "
                                   u8"runs at the engine's own highest level until it lists one");
            return;
        }
        settings.qualityLevelIds.PushBack(instance->Id());
        settings.defaultQualityId = instance->Id();
        if (!project.SaveSettings().IsOk())
        {
            LOG_ERROR(u8"Project", u8"the upgrade to quality levels wrote Quality/Default but not the manifest");
            return;
        }
        LOG_INFO(u8"Project",
                 u8"upgraded to quality levels: Quality/Default at {}x MSAA is the game's level; antialiasing "
                 u8"is the level's now, so give it the one the scenes asked for (their loads say which)",
                 msaa);
    }

    void SeedStarterContent(IAllocator& allocator, EditorProject& project,
                            const pipeline::AssetCreatorRegistry& creators, StringView dataRoot)
    {
        foundation::content::Group* root = project.SourceDb().RootGroup();
        pipeline::ImportContext import{allocator, project.SourcesMount()};

        // 1. The UI font: Roboto as a font asset, set as the manifest's default (the font a
        //    shipped game binds; the built-in one is not in a dist). A distance-field font, so a
        //    72 px title and a 14 px caption both draw clean from its one bake.
        {
            const String source =
                foundation::vfs::DataPath(dataRoot, u8"Engine/Fonts/roboto/Roboto-Regular.ttf");
            import.folder = String(u8"Fonts"); // in the group it is added to
            Result<String> copied = pipeline::CopyIntoSources(import, source.AsView());
            if (copied.HasValue())
            {
                if (foundation::content::Instance* instance = GroupNamed(root, u8"Fonts")->CreateInstance(
                        u8"Roboto", pipeline::FontAsset::StaticType()))
                {
                    pipeline::FontAsset asset;
                    asset.fileName = foundation::vfs::SourcePath(copied.Value().AsView());
                    asset.family = String(u8"Roboto");
                    asset.mode = pipeline::FontBakeMode::DistanceField;
                    if (instance->WriteObject(asset).IsOk())
                    {
                        project.Settings().defaultUiFontId = instance->Id();
                    }
                }
            }
            else
            {
                LOG_WARNING(u8"Editor", u8"starter font missing ({}) - new project has no default UI font",
                            source);
            }
        }

        // 2. The default sky: Poly Haven's Kloofendal 48d Partly Cloudy (Pure Sky) at 1K, CC0 (its
        //    licence beside it), an equirectangular skybox texture. It is a 1024 x 512 HDR of 1.4 MB,
        //    small enough to cook quickly, which is all a starting sky needs.
        {
            const String source = foundation::vfs::DataPath(
                dataRoot, u8"Templates/kloofendal_48d_partly_cloudy_puresky/kloofendal_48d_partly_cloudy_puresky_1k.hdr");
            import.folder = String(u8"Environment"); // in the group it is added to
            Result<String> copied = pipeline::CopyIntoSources(import, source.AsView());
            if (copied.HasValue())
            {
                if (foundation::content::Instance* instance = GroupNamed(root, u8"Environment")->CreateInstance(
                        u8"Sky", pipeline::TextureAsset::StaticType()))
                {
                    pipeline::TextureAsset asset;
                    asset.fileName = foundation::vfs::SourcePath(copied.Value().AsView());
                    asset.SetupForEquirectangularSkybox();
                    (void)instance->WriteObject(asset);
                }
            }
        }

        // 3. Primitive meshes: every creator File > New > Primitives runs.
        for (const pipeline::AssetCreator& creator : creators.All())
        {
            if (creator.category.AsView() != StringView(u8"Primitives"))
            {
                continue;
            }
            (void)creator.Create(nullptr, root, &project.SourcesMount());
        }

        LOG_INFO(u8"Editor", u8"starter content seeded (font/sky/primitives)");
    }
}
