// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Project - :project partition.
//
// The project model: a project is a self-contained directory with a fixed layout and an XML
// manifest:
//
//   <root>/Project.xml   shared manifest (committed): ProjectSettings through the XML serializer
//   <root>/Content/      source content DB (XML factory, .xasset): authored, committed
//   <root>/Sources/      raw import sources (.fbx, .png, ...) referenced by Asset::fileName
//                        (mounted as AssetBuildContext.sources at cook time): committed
//   <root>/Cooked/       cooked content DB (binary factory, .rasset): generated, gitignored
//   <root>/Editor/       per-user editor state (dock layout, open pages): gitignored
//   <root>/.cache/       thumbnails and the incremental-cook hash DB: gitignored
//
// EditorProject::Open mounts Content/ and Cooked/ and opens both ContentDatabases, keeping source
// and output in separate databases. Each enabled plugin with content has its Content/ linked into
// the source database's mount as the group Plugins/<id>, and its Sources/ into every sources mount
// at the same path, so its records are read, cooked and referred to as the project's own. The project's own native code is a plugin package under
// Plugins/<Name>, one entry of the manifest's plugins list.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h"

export module editor.project:project;

import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.xml.serialization;
import engine.project;
import foundation.runtime; // PluginPartKind (the game package's parts)
import pipeline.core; // AssetCreatorRegistry (the starter content's primitives)
import pipeline.importer; // ImporterRegistry (new code found under Code/)
import foundation.script; // BehaviorKind (a new script's)
import :export_roots; // the project owns its "Always Export" set (export_roots.xml)

using namespace foundation::core;
using namespace engine::project;
namespace vfs = foundation::vfs;

export namespace editor
{
    // The manifest payload and directory layout live in engine.project, on the runtime side with
    // no editor code, so the player and dist builds read the same manifest without the editor.
    using engine::project::kCookedAssetExtension;
    using engine::project::kEngineVersionString;
    using engine::project::kProjectCacheDir;
    using engine::project::kProjectContentDir;
    using engine::project::kProjectCookedDir;
    using engine::project::kProjectEditorDir;

    /// The picture the launcher shows a project by: its scene view, captured by the editor (when
    /// the default scene opens without one, when it is saved, on Set as Project Thumbnail) or an
    /// image the user chose, in the project's per-machine editor folder (not under git).
    [[nodiscard]] inline String ProjectThumbnailPath(StringView projectDirectory)
    {
        return PathJoin(PathJoin(projectDirectory, kProjectEditorDir).AsView(), u8"launcher-thumbnail.png");
    }
    using engine::project::kProjectManifestFile;
    using engine::project::kProjectSourcesDir;
    using engine::project::kSourceAssetExtension;
    using engine::project::ProjectSettings;

    /// One of the project's quality levels as the editor offers it: its id and its asset's path.
    struct ProjectQualityLevel
    {
        Guid id;
        String name;
    };

    /// The script languages a new project enables unless it is given others: AngelScript, the
    /// language a script with none recorded is written in.
    inline constexpr StringView kNewProjectLanguages[] = {u8"angelscript"};

    /// The plugins every new project enables beside its languages: physics and its Jolt backend, and
    /// audio and its miniaudio backend, so a new game has rigid bodies, colliders and sound as it had
    /// when they were the engine's.
    inline constexpr StringView kNewProjectPlugins[] = {u8"physics_jolt", u8"physics", u8"audio_miniaudio", u8"audio"};

    /// A script language New Project offers: its plugin id and the name its manifest gives it.
    struct ScriptLanguageChoice
    {
        String id;
        String name;
    };

    /// The script languages among the plugins this binary links (the official language plugins, by
    /// their ids), ordered by name: what New Project offers. Empty in a build with no language.
    [[nodiscard]] inline Array<ScriptLanguageChoice> LinkedScriptLanguages(IAllocator& allocator,
                                                                          Span<const foundation::runtime::LinkedPlugin> linked)
    {
        Array<ScriptLanguageChoice> languages(allocator);
        for (const foundation::runtime::LinkedPlugin& plugin : linked)
        {
            const StringView xml{plugin.manifestXml};
            MemoryStream stream(allocator);
            (void)stream.Write(xml.Data(), xml.Size());
            (void)stream.Seek(0, SeekOrigin::Begin);
            foundation::runtime::PluginManifest manifest;
            if (!foundation::runtime::ReadPluginManifest(stream, manifest).IsOk())
            {
                continue;
            }
            for (const ProjectSettings::LanguageBecamePlugin& language : ProjectSettings::kLanguagesBecamePlugins)
            {
                if (manifest.id == language.id)
                {
                    languages.PushBack(ScriptLanguageChoice{Move(manifest.id), Move(manifest.name)});
                    break;
                }
            }
        }
        for (usize i = 1; i < languages.Size(); ++i) // a handful: insertion order by name
        {
            for (usize j = i; j > 0 && languages[j].name.AsView().Compare(languages[j - 1].name.AsView()) < 0; --j)
            {
                Swap(languages[j], languages[j - 1]);
            }
        }
        return languages;
    }

    // An opened project: the manifest and the mounted source and cooked content databases.
    class EditorProject
    {
    public:
        EditorProject(const EditorProject&) = delete;
        EditorProject& operator=(const EditorProject&) = delete;

        // Scaffolds a new project at `directory` (created if absent; its parent must exist):
        // writes the manifest, enabling `plugins` (physics and its backend unless given others) and
        // the script `languages` (their plugin ids), and creates the fixed subdirectories. Fails
        // with AlreadyExists if a manifest is already present.
        [[nodiscard]] static Status Create(IAllocator& allocator, StringView directory,
                                           StringView name,
                                           Span<const StringView> languages = kNewProjectLanguages,
                                           Span<const StringView> plugins = kNewProjectPlugins)
        {
            if (!CreateDirectory(directory))
            {
                return Status{ErrorCode::NotFound};
            }
            vfs::NativeFileSystem root(directory, allocator);
            if (root.Exists(kProjectManifestFile))
            {
                return Status{ErrorCode::AlreadyExists};
            }

            const StringView dirs[] = {kProjectContentDir, kProjectSourcesDir, kProjectCookedDir,
                                       kProjectEditorDir, kProjectCacheDir};
            for (StringView dir : dirs)
            {
                if (!CreateDirectory(PathJoin(directory, dir).AsView()))
                {
                    return Status{ErrorCode::Internal};
                }
            }

            ProjectSettings settings;
            settings.name = String(name);
            for (StringView plugin : plugins)
            {
                foundation::runtime::EnabledPlugin entry;
                entry.id = String(plugin);
                settings.plugins.PushBack(Move(entry));
            }
            for (StringView language : languages)
            {
                foundation::runtime::EnabledPlugin entry;
                entry.id = String(language);
                settings.plugins.PushBack(Move(entry));
            }
            return WriteManifest(root, settings);
        }

        // Opens an existing project: reads the manifest, ensures the fixed subdirectories exist,
        // mounts Content/ and Cooked/, and scans both content databases. `onScanned` hears how
        // many source assets the scan has read, as it reads them.
        [[nodiscard]] static UniquePtr<EditorProject> Open(IAllocator& allocator,
                                                           StringView directory,
                                                           Function<void(usize)> onScanned = {})
        {
            vfs::NativeFileSystem root(directory, allocator);
            ProjectSettings settings;
            if (!engine::project::LoadProjectSettings(root, settings).IsOk())
            {
                // A manifest that is present but unreadable is an error the user must see (the app
                // shell only reflects failure in the status bar); an absent one is the scaffold path.
                if (root.Exists(kProjectManifestFile))
                {
                    LOG_ERROR(u8"Project",
                                       u8"'{}/{}' exists but failed to parse (old or corrupt "
                                       u8"format?) - project not opened",
                                       directory, kProjectManifestFile);
                }
                return UniquePtr<EditorProject>{};
            }

            // Generated directories may be missing on a fresh checkout (Cooked/, Editor/ and .cache/
            // are gitignored); recreate them so mounts and state saves always have a target.
            const StringView dirs[] = {kProjectContentDir, kProjectSourcesDir, kProjectCookedDir,
                                       kProjectEditorDir, kProjectCacheDir};
            for (StringView dir : dirs)
            {
                if (!CreateDirectory(PathJoin(directory, dir).AsView()))
                {
                    return UniquePtr<EditorProject>{};
                }
            }

            if (!settings.engineVersion.IsEmpty() &&
                settings.engineVersion != engine::project::kEngineVersionString)
            {
                // Informational only here; the project manager's open gate
                // (ProjectManager::DecideOpen) is where the user is asked before an upgrade.
                LOG_WARNING(
                    u8"Project", u8"project was last saved by engine {} (this editor is {})",
                    settings.engineVersion, engine::project::kEngineVersionString);
            }
            // Read from the manifest here: the project's own copy of the settings is a serialized
            // one, which carries no count (it is never written).
            const u32 msaaBeforeLevels = settings.msaaSamplesBeforeLevels;
            EditorProject* project = allocator.New<EditorProject>(allocator, directory, settings, static_cast<Function<void(usize)>&&>(onScanned));
            // The project's copy was serialized, so it read no version: the version comes from here.
            project->m_settings.readDataVersion = settings.readDataVersion;
            project->m_settings.runBehaviorIdBeforeKeys = settings.runBehaviorIdBeforeKeys; // never written: not in the copy
            if (msaaBeforeLevels != 0 && project->m_settings.qualityLevelIds.IsEmpty())
            {
                UpgradeToQualityLevels(*project, msaaBeforeLevels);
            }
            // An older project's files go into their groups' folders once the host has registered
            // the types they are read as (PlaceAllFiles): not here, before the pipeline's and the
            // plugins' types are known.
            EnableLanguagesInUse(*project);
            return UniquePtr<EditorProject>(project, allocator);
        }

        /// A project saved before the quality levels (manifest version 11 or before) carried its
        /// scene-pass MSAA count; the count is a quality level's now. Writes the project's first
        /// level, `Quality/Default`, at that count with every effect at High, lists it as the
        /// default and saves the manifest. The antialiasing a scene or profile asked for is not
        /// carried over: their loads say which asked for one, for the level to take it.
        static void UpgradeToQualityLevels(EditorProject& project, u32 msaaSamples);

        /// A project made before its files followed their groups kept them flat in Sources/, its
        /// code among them. Puts every asset's file in its group's folder (PlaceInGroupFolders; its
        /// code goes to Code/ with NameBehaviorsByKey); a folder already at Sources/Code, which
        /// Code/ would hide, is renamed first and the assets naming files in it follow. Nothing to
        /// do once every file is in place.
        ///
        /// A host runs it once after opening, when the types the project's assets are read as are
        /// registered (the pipeline's and the enabled plugins'): an asset of a type not registered
        /// does not read, and its file would stay where it is.
        void PlaceAllFiles();

        /// What NameBehaviorsByKey did.
        struct BehaviorNaming
        {
            u32 sourcesRewritten = 0; // scenes and prefabs
            u32 assetsRemoved = 0;    // code assets whose behaviors are named by key now
            bool runBehaviorNamed = false;
            Array<String> unnamed;    // a code asset whose behavior no key names, or an id no asset has
        };

        /// A project made when its code was assets names each behavior by its language and key
        /// instead of its asset's id: every scene's and prefab's behaviors and scene behavior, and
        /// the run behavior. A code asset records what it named (its file, its C# class, its native
        /// class), read from its envelope's text, which gives the key; a code file not yet under
        /// Code/ goes there first, in its group's folder. The code assets whose behaviors it named
        /// are removed; their files stay, being the code. A payload naming an id no asset gives a
        /// key for is left as it is, and said. Nothing to do once no code asset is left.
        ///
        /// A host runs it once after opening, after PlaceAllFiles.
        BehaviorNaming NameBehaviorsByKey();

        /// Brings forward the assets saved in an older shape whose upgrade needs the sources
        /// (Asset::UpgradeName): each one that needs it is upgraded and written whole. One fresh
        /// object of each type asks for the upgrade's name, so a type with none, or with one the
        /// manifest records as done, is not read at all; plugin content is the plugin's and is
        /// left alone. An upgrade that failed for none of its assets is recorded in the manifest;
        /// a failure is logged and the next open tries again. The number upgraded.
        ///
        /// A host that edits the project runs it once after opening, after PlaceAllFiles: the
        /// editor and the MCP host, never a cook or an export.
        u32 UpgradeAssets();

        /// A project written before a script language became a plugin keeps the languages its
        /// scripts are written in: each one whose files (or project file) it has is enabled, and
        /// no other. The manifest keeps it from the next save.
        static void EnableLanguagesInUse(EditorProject& project);

        /// Puts the files of `assets` in their groups' folders (Sources/<group>/; code is no asset,
        /// and stays where it is): each file not there moves, with its companions (a .gltf's sidecars), and
        /// every asset naming it or a companion follows (ids kept, the import ledger's origins
        /// carried). A file assets in different groups share stays where it is; a name taken in
        /// the folder takes the next free one ("a.2.png"). Folders a move leaves empty go. Run
        /// for the assets a move or a group rename touched, and for all of an older project's at
        /// open. Returns how many files moved.
        u32 PlaceInGroupFolders(Span<foundation::content::Instance* const> assets);


        [[nodiscard]] StringView Name() const noexcept { return m_settings.name.AsView(); }
        [[nodiscard]] StringView Directory() const noexcept { return m_directory.AsView(); }
        /// The allocator the project was opened with, for what its tools build from it.
        [[nodiscard]] IAllocator& Allocator() const noexcept { return *m_allocator; }
        [[nodiscard]] ProjectSettings& Settings() noexcept { return m_settings; }
        [[nodiscard]] const ProjectSettings& Settings() const noexcept { return m_settings; }

        /// Why `name` cannot name an asset (empty, a character a file cannot hold, a space at an end,
        /// a dot at its end); empty when it can. The one rule for a name a file takes.
        [[nodiscard]] static String AssetNameRefusal(StringView name)
        {
            if (name.IsEmpty())
                return String(u8"Enter a name.");
            for (const utf8char c : name)
                for (const utf8char refused : StringView(u8"/\\:*?\"<>|"))
                    if (c == refused)
                        return Format(u8"A name cannot hold {}.", StringView(&c, 1));
            if (name[0] == u8' ' || name[name.Size() - 1] == u8' ' || name[name.Size() - 1] == u8'.')
                return String(u8"A name cannot start or end with a space, or end with a dot.");
            return String{};
        }

        /// Renames the asset `id` within its group, its guid kept (everything binds by guid): the
        /// source instance, its cooked product's name, and the default scene's path mirror. Empty
        /// when it was renamed (or already had the name), else why not: no such asset, a name the
        /// rule refuses, one taken in its group, or a failed write.
        [[nodiscard]] String RenameAsset(const Guid& id, StringView name)
        {
            foundation::content::Instance* instance = m_sourceDb->GetInstance(id);
            if (instance == nullptr)
                return Format(u8"no asset with guid {}", id);
            if (instance->Name() == name)
                return String{};
            if (String refused = AssetNameRefusal(name); !refused.IsEmpty())
                return refused;
            if (instance->OwningGroup().GetInstance(name) != nullptr)
                return Format(u8"an asset named '{}' already exists in '{}'", name, instance->OwningGroup().Path());
            const String oldPath = instance->Path();
            if (const Status renamed = m_sourceDb->RenameInstance(id, name); !renamed.IsOk())
                return renamed.Code() == ErrorCode::ReadOnly ? ReadOnlyContent(*instance) : String(u8"the rename failed (the log says why)");
            (void)m_cookedDb->RenameInstance(id, name); // its product keeps step; a product not cooked yet has none
            if (m_settings.defaultSceneId == id || m_settings.defaultScene == oldPath)
            {
                m_settings.defaultSceneId = id;
                m_settings.defaultScene = instance->Path(); // the path mirror follows
                (void)SaveSettings();
            }
            return String{};
        }

        /// What a write refused as read-only says: the record is a plugin's content, read-only in
        /// this editor (an official plugin's in an editor distribution).
        [[nodiscard]] static String ReadOnlyContent(const foundation::content::Instance& instance)
        {
            return Format(u8"'{}' is a plugin's content, read-only in this editor: nothing was changed", instance.Path());
        }

        /// The quality levels the manifest lists, in its order, each named by its asset's path
        /// (by its id when the asset is gone), for the menus that offer them.
        [[nodiscard]] Array<ProjectQualityLevel> QualityLevels()
        {
            Array<ProjectQualityLevel> levels;
            for (const Guid& id : m_settings.qualityLevelIds)
            {
                const foundation::content::Instance* instance = m_sourceDb->GetInstance(id);
                levels.PushBack(ProjectQualityLevel{id, instance != nullptr ? instance->Path() : Format(u8"{}", id)});
            }
            return levels;
        }

        /// The authored source database (XML envelopes), which the editor edits.
        [[nodiscard]] foundation::content::ContentDatabase& SourceDb() noexcept
        {
            return *m_sourceDb;
        }
        /// The Content/ mount the source database reads and writes through: what the Content/
        /// watcher sweeps.
        [[nodiscard]] vfs::NativeFileSystem& ContentMount() noexcept { return *m_contentMount; }

        /// Starts or stops keeping the paths written through the Content/ mount, for the watcher
        /// that must not take the editor's own writes for outside changes. Stopping drops what was
        /// kept; starting begins empty. Any thread.
        void RecordContentWrites(bool record)
        {
            ScopedLock lock(m_contentWritesMutex);
            m_recordContentWrites = record;
            m_contentWrites.Clear();
        }

        /// Moves the paths written since the last take into `out`. Any thread.
        void TakeContentWrites(Array<String>& out)
        {
            ScopedLock lock(m_contentWritesMutex);
            for (String& path : m_contentWrites)
            {
                out.PushBack(Move(path));
            }
            m_contentWrites.Clear();
        }

        /// What the editor's resources read: the cooked products first, and beneath them the
        /// sources, for the authored records the cook never builds (a prefab). It lives with the
        /// two databases it borrows. Nothing falls through until a resource manager gives it its
        /// predicate (LayeredContentDatabase::SetFallthrough), and whoever gives it clears it
        /// before that manager goes.
        [[nodiscard]] foundation::content::LayeredContentDatabase& ResourceDb() noexcept { return *m_resourceDb; }

        /// The project's code as the cook builds it (CookDriver::SetCode): a record of each script,
        /// project assembly, C# class and native class, made from walking Code/ now, each under the
        /// id made from what names it, passing by a language's build output and an outside editor's
        /// files. Reads the registries: the main thread's, before a plan.
        [[nodiscard]] Array<pipeline::CodeRecord> ListCode() const;

        /// A script made in the code (CreateScript): its file (a source path, Code/...), the key its
        /// behavior is named by, and the project file made with it (empty: none); on failure the
        /// file is empty and `problem` says why.
        struct CreatedScript
        {
            String fileName;
            String key;
            String projectFile;
            String problem;
        };
        /// Writes a new script of `language` named `name` in `folder` (a path within Code/; empty:
        /// Code/ itself), seeded from the language cook's starter for a behavior of `kind`, its class
        /// named after the file. A language whose classes build together (C#) also gets a project
        /// file at the top of Code/, named for the project, when none holds the folder.
        [[nodiscard]] CreatedScript CreateScript(StringView language, StringView folder, StringView name,
                                                 foundation::script::BehaviorKind kind) const;
        /// Whether a project file of `language` is in `folder` (a path within Code/) or a folder above
        /// it, up to Code/ itself; false for a language whose classes do not build together.
        [[nodiscard]] bool ProjectFileHolds(StringView language, StringView folder) const;
        /// Writes a project file of `language` named `name` in `folder` (a path within Code/), with
        /// its local files beside it; its source path, or empty when the language builds no project,
        /// the name is not one plain file name or the file is there already.
        [[nodiscard]] String CreateScriptProject(StringView language, StringView folder, StringView name) const;

        /// The cooked output database (binary envelopes), which the runtime loads.
        [[nodiscard]] foundation::content::ContentDatabase& CookedDb() noexcept
        {
            return *m_cookedDb;
        }

        /// Root for raw import sources (mounted as AssetBuildContext.sources at cook time).
        [[nodiscard]] String SourcesRoot() const
        {
            return PathJoin(m_directory.AsView(), kProjectSourcesDir);
        }
        /// The project's code folder, read through the sources mount as its code group (LinkSourceFolders).
        [[nodiscard]] String CodeRoot() const
        {
            return PathJoin(m_directory.AsView(), engine::project::kProjectCodeDir);
        }
        /// The file on disk a source path names (an asset's fileName): under Code/ when it starts
        /// with Code/, in a linked plugin's Sources/ under Plugins/<id>, else under Sources/.
        [[nodiscard]] String SourceFile(StringView sourceName) const { return m_sourcesMount->FullPath(sourceName); }
        /// The source path a file on disk has, the other way from SourceFile: Code/ and its place
        /// under the code folder, or its place under Sources/. Empty when it is under neither.
        /// Either separator may stand in `file` and in the project's folder (Windows paths).
        [[nodiscard]] String SourceNameOf(StringView file) const
        {
            const String path = ForwardSlashes(file);
            StringView rest;
            const String code = ForwardSlashes(CodeRoot().AsView());
            if (foundation::vfs::AfterFolder(path.AsView(), code.AsView(), rest) && !rest.IsEmpty())
                return PathJoin(pipeline::kCodeGroup, rest);
            const String sources = ForwardSlashes(SourcesRoot().AsView());
            if (foundation::vfs::AfterFolder(path.AsView(), sources.AsView(), rest) && !rest.IsEmpty())
                return String(rest);
            return String{};
        }
        /// The project's sources, its code folder laid in as their code group (LinkSourceFolders): what
        /// an import, a creator or a script page writes and reads a source file through.
        [[nodiscard]] vfs::NativeFileSystem& SourcesMount() const { return *m_sourcesMount; }
        /// Makes a mount of SourcesRoot read the code folder as its code group and each linked plugin's
        /// Sources/ at Plugins/<id>: every mount the sources are read through (the cook, an export,
        /// the tools) is given them.
        void LinkSourceFolders(foundation::vfs::NativeFileSystem& sources) const
        {
            sources.Link(pipeline::kCodeGroup, CodeRoot().AsView());
            for (const engine::project::PluginContentLink& link : m_pluginLinks)
                if (!link.sources.IsEmpty())
                    sources.Link(link.path.AsView(), link.sources.AsView(), link.readOnly);
        }

        /// The enabled plugins' content, linked into the source database as Plugins/<id>.
        [[nodiscard]] Span<const engine::project::PluginContentLink> PluginContentLinks() const noexcept
        {
            return Span<const engine::project::PluginContentLink>(m_pluginLinks.Data(), m_pluginLinks.Size());
        }

        /// Counts the changes to the plugin content links: what keeps a copy of them (a sources
        /// mount, the cook's keys) takes them again when it moves.
        [[nodiscard]] u64 PluginLinksRevision() const noexcept { return m_pluginLinksRevision; }

        /// The recipe salt for the plugin content linked now, for CookDriver::SetRecipeSalt: a
        /// linked plugin's version (with the engine's, for an official one) for a record of its
        /// content, 0 for the project's own. Every cook of the project is given it, the editor's and
        /// the tools', so each computes the recipe the others do and none cooks again after another.
        /// It reads a copy taken here, so a cook on another thread may call it while the links change.
        [[nodiscard]] Function<u64(const foundation::content::Instance&)> RecipeSalt(IAllocator& allocator) const;

        /// The plugin whose linked content holds the record at `path` (Plugins/<id>/...), or empty
        /// for one of the project's own.
        [[nodiscard]] static StringView PluginOfContent(StringView path);

        /// Brings the plugin content links in line with the plugins the manifest enables now (one
        /// turned on links its content, one turned off unlinks it), and the source database with
        /// them: the changes are the records that came and went.
        foundation::content::ContentChanges RelinkPluginContent()
        {
            Array<engine::project::PluginContentLink> now = PluginLinksFor(m_directory.AsView(), m_settings, *m_allocator);
            const auto same = [](const engine::project::PluginContentLink& a, const engine::project::PluginContentLink& b)
            { return a.path == b.path && a.content == b.content && a.sources == b.sources && a.readOnly == b.readOnly; };
            const auto holds = [&same](const Array<engine::project::PluginContentLink>& links, const engine::project::PluginContentLink& link)
            {
                for (const engine::project::PluginContentLink& other : links)
                    if (same(other, link))
                        return true;
                return false;
            };
            Array<String> paths(*m_allocator);
            for (const engine::project::PluginContentLink& old : m_pluginLinks)
            {
                if (holds(now, old))
                    continue;
                CollectEnvelopes(old.path.AsView(), paths); // the records it showed, gone once it is unlinked
                (void)m_contentMount->Unlink(old.path.AsView());
            }
            for (const engine::project::PluginContentLink& link : now)
            {
                if (holds(m_pluginLinks, link))
                    continue;
                m_contentMount->Link(link.path.AsView(), link.content.AsView(), link.readOnly);
                CollectEnvelopeFiles(link.path.AsView(), paths);
            }
            if (!paths.IsEmpty() || now.Size() != m_pluginLinks.Size())
                ++m_pluginLinksRevision;
            m_pluginLinks = Move(now);
            m_sourcesMount->UnlinkAll();
            LinkSourceFolders(*m_sourcesMount);
            foundation::content::ContentChanges changes;
            if (!paths.IsEmpty())
                m_sourceDb->Refresh(Span<const String>(paths.Data(), paths.Size()), changes);
            return changes;
        }

        /// Why plugin `id` may not be enabled in this project, or empty: its content would be linked
        /// as Plugins/<id>, and the project has a content group of its own named Plugins, which must
        /// be renamed first (nothing is moved for the user). `packagePath` is a project package's
        /// folder, empty for an official plugin.
        [[nodiscard]] String PluginEnableRefusal(StringView id, StringView packagePath) const
        {
            if (!HasOwnPluginContentGroup(m_directory.AsView()))
                return String();
            engine::project::ProjectSettings probe;
            foundation::runtime::EnabledPlugin entry;
            entry.id = String(id);
            entry.path = String(packagePath);
            probe.plugins.PushBack(Move(entry));
            if (engine::project::FindPluginContentLinks(m_directory.AsView(), probe, foundation::vfs::FindDataRoot(), *m_allocator).IsEmpty())
                return String();
            return Format(u8"plugin '{}' has content, which is shown in the group '{}', and the project has a group of its "
                          u8"own named '{}': rename it first",
                          id, engine::project::kPluginContentGroup, engine::project::kPluginContentGroup);
        }
        /// Per-user editor state directory (dock layout, open pages).
        [[nodiscard]] String EditorStateRoot() const
        {
            return PathJoin(m_directory.AsView(), kProjectEditorDir);
        }
        /// Cache directory (thumbnails, cook hashes).
        [[nodiscard]] String CacheRoot() const
        {
            return PathJoin(m_directory.AsView(), kProjectCacheDir);
        }

        // Saves the manifest (settings changed in the editor).
        [[nodiscard]] Status SaveSettings()
        {
            vfs::NativeFileSystem root(m_directory.AsView(), *m_allocator);
            return WriteManifest(root, m_settings);
        }

        /// The project's explicit "Always Export" roots (export_roots.xml). Loaded on Open; the
        /// export driver seeds these as Flag and Group roots.
        [[nodiscard]] ExportRootsSet& ExportRoots() noexcept { return m_exportRoots; }
        [[nodiscard]] const ExportRootsSet& ExportRoots() const noexcept { return m_exportRoots; }

        // Saves the export roots to <project>/export_roots.xml (the editor calls this after a
        // right-click "Always Export" toggle changes the set).
        [[nodiscard]] Status SaveExportRoots()
        {
            vfs::NativeFileSystem root(m_directory.AsView(), *m_allocator);
            vfs::IWritableFileSystem* writable = root.AsWritable();
            if (writable == nullptr)
            {
                return Status{ErrorCode::NotSupported};
            }
            return editor::SaveExportRoots(*writable, m_exportRoots);
        }

        // The sources' scan reads each envelope's header alone, not the payload after it. Of two
        // records with one guid, the project's own answers over a plugin's, and of two plugins'
        // the one the manifest lists first.
        [[nodiscard]] static foundation::content::ContentScanOptions SourceScanOptions(Function<void(usize)> onScanned,
                                                                                       const ProjectSettings& settings)
        {
            foundation::content::ContentScanOptions options;
            options.headerFactory = foundation::xml::XmlLeadingSerializerFactory(foundation::content::ContentDatabase::kHeaderKeyCount);
            options.onScanned = static_cast<Function<void(usize)>&&>(onScanned);
            options.keepsIdentity = engine::project::KeepsContentIdentity(settings);
            return options;
        }

        // Internal (public for allocator New); use Create/Open. Fields are moved out of
        // `settings` one by one (ISerializable's deleted copy suppresses the implicit move).
        EditorProject(IAllocator& allocator, StringView directory, ProjectSettings& settings, Function<void(usize)> onScanned = {})
            : m_allocator(&allocator), m_directory(directory),
              m_pluginLinks(PluginLinksFor(directory, settings, allocator)),
              m_contentMount(ContentMountFor(*m_allocator, directory,
                                             Span<const engine::project::PluginContentLink>(m_pluginLinks.Data(), m_pluginLinks.Size()))),
              m_cookedMount(MakeUnique<vfs::NativeFileSystem>(
                  (*m_allocator), PathJoin(directory, kProjectCookedDir).AsView(),
                  (*m_allocator))),
              m_sourceDb(MakeUnique<foundation::content::ContentDatabase>(
                  (*m_allocator), (*m_allocator), *m_contentMount,
                  foundation::xml::XmlSerializerFactory(), kSourceAssetExtension,
                  SourceScanOptions(static_cast<Function<void(usize)>&&>(onScanned), settings))),
              m_cookedDb(MakeUnique<foundation::content::ContentDatabase>(
                  (*m_allocator), (*m_allocator), *m_cookedMount,
                  BinarySerializerFactory(), kCookedAssetExtension)),
              m_resourceDb(MakeUnique<foundation::content::LayeredContentDatabase>((*m_allocator), *m_cookedDb, m_sourceDb.Get()))
        {
            // The manifest's one copy (ISerializable deletes copy and move) goes through its
            // Serialize body, so no field can be left behind.
            (void)engine::project::CopyProjectSettings(settings, m_settings);

            // The "Always Export" set is a separate committed sidecar (export_roots.xml). Absent
            // means no explicit roots (the empty set), the common case; only a project that has
            // flagged assets carries the file. A file that is present but unreadable leaves the set
            // empty and never blocks Open; the export then includes too much, which is safe, rather
            // than pruning wrongly.
            {
                vfs::NativeFileSystem root(directory, (*m_allocator));
                (void)LoadExportRoots(root, m_exportRoots);
            }

            m_sourcesMount = MakeUnique<vfs::NativeFileSystem>(*m_allocator, SourcesRoot().AsView(), *m_allocator);
            LinkSourceFolders(*m_sourcesMount);

            // Every write into Content/ goes through this mount (the source database's records,
            // data streams, renames, moves and deletes, a group's folder); it names each path, and
            // the project keeps them while a watcher listens. The project holds the list, not the
            // watcher: a write on a worker can land while the watcher goes, and the mount must
            // never reach a freed listener.
            EditorProject* self = this;
            m_contentMount->OnWritten = [self](StringView path) { self->NoteContentWrite(path); };
        }

    private:
        [[nodiscard]] static String ForwardSlashes(StringView path)
        {
            String out(path);
            (void)out.Replace(utf8char('\\'), utf8char('/'));
            return out;
        }

        // Whether the project's Content/ has a folder of its own named Plugins, where the plugins'
        // content would be shown.
        [[nodiscard]] static bool HasOwnPluginContentGroup(StringView directory)
        {
            return DirectoryExists(PathJoin(PathJoin(directory, kProjectContentDir).AsView(), engine::project::kPluginContentGroup).AsView());
        }

        // The content links of the plugins `settings` enables; none while the project has its own
        // Plugins group (an older project), which is said once.
        [[nodiscard]] static Array<engine::project::PluginContentLink> PluginLinksFor(StringView directory, const ProjectSettings& settings,
                                                                                     IAllocator& allocator)
        {
            Array<engine::project::PluginContentLink> links =
                engine::project::FindPluginContentLinks(directory, settings, foundation::vfs::FindDataRoot(), allocator);
            if (!links.IsEmpty() && HasOwnPluginContentGroup(directory))
            {
                LOG_WARNING(u8"Project", u8"the plugins' content is not linked: the project has a content group of its own named '{}' "
                                         u8"(rename it to see the plugins' content there)",
                            engine::project::kPluginContentGroup);
                links.Clear();
            }
            return links;
        }

        // The Content/ mount, with the plugins' content linked into it before the database scans it.
        [[nodiscard]] static UniquePtr<vfs::NativeFileSystem> ContentMountFor(IAllocator& allocator, StringView directory,
                                                                             Span<const engine::project::PluginContentLink> links)
        {
            UniquePtr<vfs::NativeFileSystem> mount =
                MakeUnique<vfs::NativeFileSystem>(allocator, PathJoin(directory, kProjectContentDir).AsView(), allocator);
            for (const engine::project::PluginContentLink& link : links)
                mount->Link(link.path.AsView(), link.content.AsView(), link.readOnly);
            return mount;
        }

        // The envelope paths of the records the database holds under the group at `path`.
        void CollectEnvelopes(StringView path, Array<String>& out) const
        {
            foundation::content::Group* group = m_sourceDb->RootGroup();
            usize start = 0;
            for (usize i = 0; i <= path.Size() && group != nullptr; ++i)
            {
                if (i < path.Size() && path[i] != utf8char('/'))
                    continue;
                group = group->GetGroup(path.SubStr(start, i - start));
                start = i + 1;
            }
            if (group != nullptr)
                CollectGroupEnvelopes(*group, out);
        }
        static void CollectGroupEnvelopes(const foundation::content::Group& group, Array<String>& out)
        {
            for (const foundation::content::Instance* instance : group.Instances())
                out.PushBack(Format(u8"{}{}", instance->Path(), kSourceAssetExtension));
            for (const foundation::content::Group* child : group.Groups())
                CollectGroupEnvelopes(*child, out);
        }

        // The envelope files on disk under `folder` of the Content/ mount.
        void CollectEnvelopeFiles(StringView folder, Array<String>& out) const
        {
            Array<vfs::DirEntry> entries(*m_allocator);
            if (!m_contentMount->Enumerate(folder, entries).IsOk())
                return;
            for (const vfs::DirEntry& entry : entries)
            {
                const String path = Format(u8"{}/{}", folder, entry.name);
                if (entry.isDirectory)
                    CollectEnvelopeFiles(path.AsView(), out);
                else if (path.AsView().EndsWith(kSourceAssetExtension))
                    out.PushBack(path);
            }
        }

        void NoteContentWrite(StringView path)
        {
            ScopedLock lock(m_contentWritesMutex);
            if (m_recordContentWrites)
            {
                m_contentWrites.PushBack(String(path));
            }
        }

        [[nodiscard]] static Status WriteManifest(vfs::NativeFileSystem& root,
                                                  ProjectSettings& settings)
        {
            vfs::IWritableFileSystem* writable = root.AsWritable();
            if (writable == nullptr)
            {
                return Status{ErrorCode::NotSupported};
            }
            // One manifest format through engine.project's helpers (versioned payload included),
            // so the player reads the same file with no editor code.
            return engine::project::SaveProjectSettings(*writable, settings);
        }
        IAllocator* m_allocator;

        String m_directory;
        ProjectSettings m_settings;
        ExportRootsSet m_exportRoots; // "Always Export" set (export_roots.xml); empty when absent
        Array<engine::project::PluginContentLink> m_pluginLinks; // the plugins' content, linked into the mounts
        u64 m_pluginLinksRevision = 0;                              // PluginLinksRevision
        UniquePtr<vfs::NativeFileSystem> m_contentMount;
        UniquePtr<vfs::NativeFileSystem> m_cookedMount;
        UniquePtr<vfs::NativeFileSystem> m_sourcesMount; // Sources/ with Code/ and the plugins' Sources/ linked (SourcesMount)
        String m_codeFolderRenamedTo; // what PlaceAllFiles renamed an older Sources/Code to, for the code in it
        // Moves an older code asset's file (`fileName`, as it recorded it) into Code/, in its group's
        // folder, unless it is there; answers where it is now.
        String PlaceOldCode(const foundation::content::Instance& instance, StringView fileName);
        UniquePtr<foundation::content::ContentDatabase> m_sourceDb;
        UniquePtr<foundation::content::ContentDatabase> m_cookedDb;
        UniquePtr<foundation::content::LayeredContentDatabase> m_resourceDb; // the cooked over the sources (ResourceDb)
        // The paths written through the Content/ mount while a watcher listens
        // (RecordContentWrites), from whichever thread wrote, until it takes them.
        Mutex m_contentWritesMutex;
        Array<String> m_contentWrites;
        bool m_recordContentWrites = false;
    };

    // --- Native-code scaffolding --------------------------------

    // A CMake-safe target name from the project name ("My Game 2!" gives "MyGame2"; "Native" when
    // nothing survives).
    [[nodiscard]] String NativeTargetNameFromProjectName(StringView projectName);

    // The game's package (<project>/Plugins/<Game>, its name from the project's): its id, name,
    // path and the parts its manifest lists, in load order.
    struct GamePackage
    {
        String id;
        String name;
        String path; // relative to the project
        Array<foundation::runtime::PluginPartKind> parts;
    };

    // The game's package when its Plugin.xml is there; none otherwise. Defined in
    // ProjectScaffoldImpl.cpp.
    [[nodiscard]] Optional<GamePackage> FindGamePackage(const EditorProject& project);

    // "Add Native Code": generates the game's plugin package, <project>/Plugins/<Game>, with the
    // `parts` asked for (each <Game>.<Kind>/ with its CMakeLists and <Game><Kind>.cpp, the
    // NativeSample shape with the name filled in), or adds to the package there the parts it lacks;
    // lists them in its Plugin.xml in load order, adds the project's entry for it when there is none
    // and saves the manifest. AlreadyExists when every part asked for is there, or the folder or
    // the entry is not this package's, so it never overwrites user code. Defined in
    // ProjectScaffoldImpl.cpp.
    [[nodiscard]] Status ScaffoldGamePackage(EditorProject& project, Span<const foundation::runtime::PluginPartKind> parts);

    // The folders of the project's own packages: each entry with a path whose folder holds a
    // Plugin.xml, as absolute paths. Defined in ProjectScaffoldImpl.cpp.
    [[nodiscard]] Array<String> ProjectPackageDirs(const EditorProject& project);

    // The starter content a new project is seeded with, whether made by the editor's New Project
    // or the MCP project_create: Roboto as a distance-field font set as the manifest's default UI
    // font (what a shipped game's text draws with), a 1K Poly Haven sky (CC0) as the default sky,
    // and every primitive (File > New > Primitives) through `creators`. Payload files come from `dataRoot` (the font under Engine/, the sky under
    // Templates/). The caller saves the settings and the source database. Defined in
    // ProjectSeedImpl.cpp.
    void SeedStarterContent(IAllocator& allocator, EditorProject& project,
                            const pipeline::AssetCreatorRegistry& creators, StringView dataRoot);

}
