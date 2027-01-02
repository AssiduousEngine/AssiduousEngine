// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::Project - the `engine.project` module.
//
// The runtime-side project definition: the manifest payload (ProjectSettings), the fixed
// directory layout, and manifest load and save over a VFS root. Kept apart from the editor so
// shipping binaries (Player, dist builds) carry no editor code; the editor's
// EditorProject builds on top of this (mounts, DBs and per-user state stay editor-side).

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Core/Reflection/Reflect.h"

export module engine.project;

import foundation.core;
import foundation.settings; // the settings attributes (label, assetType, ...)
import foundation.vfs;
import foundation.xml.serialization;
import foundation.runtime; // the plugins' entries

using namespace foundation::core;
using namespace foundation;
namespace vfs = foundation::vfs;

export namespace engine::project
{
    // The engine version (distinct from per-type data versions): stamped into every saved
    // project manifest so tooling knows which engine authored a project and can route or migrate
    // it. Derived from the CMake project(VERSION) through the ENGINE_VERSION_* defines (the single
    // source of truth), so bumping the version is a one-line change in the root CMakeLists.
#ifndef ENGINE_VERSION_STRING
#define ENGINE_VERSION_MAJOR 0
#define ENGINE_VERSION_MINOR 0
#define ENGINE_VERSION_PATCH 0
#define ENGINE_VERSION_STRING u8"0.0.0-dev" // built without the policy defines (should not happen)
#endif
    inline constexpr u32 kEngineVersionMajor = ENGINE_VERSION_MAJOR;
    inline constexpr u32 kEngineVersionMinor = ENGINE_VERSION_MINOR;
    inline constexpr u32 kEngineVersionPatch = ENGINE_VERSION_PATCH;
    inline constexpr StringView kEngineVersionString = ENGINE_VERSION_STRING;
    // The version's label ("dev" on master between releases, "beta" for a pre-release, empty for a
    // final release), and the version a person reads: kEngineVersionString with the label
    // (0.1.0-dev, 0.1.0-beta). Compatibility checks compare kEngineVersionString alone.
    inline constexpr StringView kEngineVersionLabel = ENGINE_VERSION_LABEL;
    // The engine's name as a person reads it (ENGINE_PRODUCT_NAME in the root CMakeLists).
    inline constexpr StringView kEngineProductName = ENGINE_PRODUCT_NAME;
    inline constexpr StringView kEngineVersionDisplay = ENGINE_VERSION_DISPLAY;

    /// How a build names itself to a person: the version, then the build number CI stamped on it
    /// (`buildNumber`, 0 for a local build) and `stamp` (the git hash, dirty or not, and when it was
    /// built: BuildStamp()). "0.1.0-beta (build 412, 2b685ef30 @ 2026-11-04 15:03)", or "0.1.0-beta
    /// (local build, 2b685ef30-dirty.95ccb0c3 @ 2026-11-04 15:03)". The About box shows it and copies
    /// it, and the startup log line writes it, so a report names the exact build.
    [[nodiscard]] inline String BuildIdentity(StringView stamp, u32 buildNumber)
    {
        return buildNumber == 0 ? Format(u8"{} (local build, {})", kEngineVersionDisplay, stamp)
                                : Format(u8"{} (build {}, {})", kEngineVersionDisplay, buildNumber, stamp);
    }

    // The GitHub repository (owner/name) whose releases carry what this engine downloads for its
    // own version, such as the sample games: ENGINE_RELEASE_REPOSITORY in the root CMakeLists.
#ifndef ENGINE_RELEASE_REPOSITORY
#define ENGINE_RELEASE_REPOSITORY u8"AssiduousEngine/AssiduousEngine"
#endif
    inline constexpr StringView kEngineReleaseRepository = ENGINE_RELEASE_REPOSITORY;

    /// Where `file` attached to this engine's own release is downloaded from: release
    /// v<version> of the release repository, the version with its label (the release's tag,
    /// v0.1.0-beta). A build between releases (0.1.0-dev) names a release that does not exist, and
    /// what asks says so (the Samples tab: not published).
    [[nodiscard]] inline String EngineReleaseDownloadUrl(StringView file)
    {
        return Format(u8"https://github.com/{}/releases/download/v{}/{}", kEngineReleaseRepository, kEngineVersionDisplay, file);
    }

    inline constexpr StringView kProjectManifestFile = u8"Project.xml";
    inline constexpr StringView kProjectContentDir = u8"Content";
    inline constexpr StringView kProjectSourcesDir = u8"Sources";
    /// A project's code (scripts and their project files), beside Sources/: the editor lays it into
    /// the sources mount as their code group, so a source path starting Code/ names a file here.
    inline constexpr StringView kProjectCodeDir = u8"Code";
    inline constexpr StringView kProjectCookedDir = u8"Cooked";
    inline constexpr StringView kProjectEditorDir = u8"Editor";
    inline constexpr StringView kProjectCacheDir = u8".cache";
    inline constexpr StringView kProjectDistDir = u8"Dist"; // where the editor's exports go

    /// Whether a project's top-level folder `name` is one the editor, a cook or an export writes
    /// (Cooked and each target's Cooked-<target>, Editor, .cache, Dist): generated, never a file of
    /// the project's own to pick.
    [[nodiscard]] inline bool IsProjectOutputFolder(StringView name) noexcept
    {
        return name == kProjectCookedDir || name.StartsWith(u8"Cooked-") || name == kProjectEditorDir ||
               name == kProjectCacheDir || name == kProjectDistDir;
    }
    // A project's own plugin packages (its game code, project-local plugins): Plugins/<Name>/, each a
    // Plugin.xml and its parts, built for development as shared libraries in a shared-engine tree
    // under the cache, which lists each part's library in kPluginLibrariesFile.
    inline constexpr StringView kProjectPluginsDir = u8"Plugins";
    inline constexpr StringView kProjectPluginsBuildDir = u8".cache/plugins-dev";
    inline constexpr StringView kPluginLibrariesFile = u8"plugin-libraries.txt";
    inline constexpr StringView kSourceAssetExtension = u8".xasset"; // readable, diffable envelopes
    inline constexpr StringView kCookedAssetExtension = u8".rasset"; // binary envelopes

    // Distribution layout (what the export CLI stages; the player detects dist by the pak).
    inline constexpr StringView kDistContentPak = u8"Content.pak";
    inline constexpr StringView kDistManifestFile = u8"player.xml";

    // A game's saves folder: `<project>.saves`, holding its global store and its slots, which the
    // player keeps in the user data directory and play in editor in the project's Editor/ folder.
    [[nodiscard]] inline String SavesFolder(StringView projectName, IAllocator& allocator)
    {
        String name(projectName.IsEmpty() ? StringView(u8"project") : projectName, allocator);
        name.Append(u8".saves");
        return name;
    }

    // ProjectSettings reflects the settings the Project Settings dialog edits (and the MCP
    // project_settings_set sets), shown by foundation.settings' attributes (foundation::settings::kSettingLabelAttribute
    // and the rest). The engine stamp and the path mirrors are not settings.

    /// A plugin id from a package's name ("NativeSample" gives "nativesample"): lower case, anything
    /// but letters, digits and underscores an underscore, prefixed when it does not start with a
    /// letter, so it is always a valid id.
    [[nodiscard]] inline String PluginIdFromName(StringView name)
    {
        String id;
        for (char8_t c : name)
        {
            const char8_t lower = (c >= u8'A' && c <= u8'Z') ? static_cast<char8_t>(c - u8'A' + u8'a') : c;
            const bool ok = (lower >= u8'a' && lower <= u8'z') || (lower >= u8'0' && lower <= u8'9') || lower == u8'_';
            id.PushBack(ok ? lower : u8'_');
        }
        if (id.IsEmpty() || !(id[0] >= u8'a' && id[0] <= u8'z'))
        {
            id = Format(u8"game_{}", id);
        }
        return id;
    }

    /// How the player's window takes the screen.
    enum class WindowMode : u8
    {
        Windowed,   // a normal window of the configured size
        Fullscreen, // exclusive fullscreen at the configured size
        Borderless, // a borderless window covering the whole display, at the display's own size
    };

    /// How the player's window presents its frames.
    enum class PresentMode : u8
    {
        Vsync,     // waits for the display: a frame each refresh at most, no tearing
        Mailbox,   // does not wait: the newest frame shows at the next refresh, no tearing
        Immediate, // does not wait: a frame shows at once, and may tear
    };

    // The shared, committed part of a project (the Project.xml payload), and also the dist
    // manifest (player.xml), which is the same shape without editor-only concerns.
    class ProjectSettings final : public ISerializable
    {
        RTTI_OBJECT(ProjectSettings, ISerializable)
    public:
        String name;
        String engineVersion; // engine that last saved this project (launcher and migration routing)
        Guid defaultSceneId;  // authoritative startup-scene reference (survives rename and move)
        String defaultScene;  // its source-DB path: the human-readable mirror, and the
                              // fallback when the guid does not resolve
        // The run behavior (a class deriving from RunBehavior) the player and play in editor start,
        // by its language and key: a script's path within Code/, a C# or native class's name. Its
        // cooked class is the one under the id the two make. An empty key: none.
        String runBehaviorLanguage;
        String runBehaviorClass;
        // What a manifest before version 22 named the run behavior by: its asset's id, for the
        // editor to name by its key (never written).
        Guid runBehaviorIdBeforeKeys;
        Guid defaultInputMapId; // the input map the player binds at startup (nil: none)
        Guid defaultUiFontId; // the cooked FontResource the game UI defaults to (nil: the dev
                              // TTF fallback path)
        Array<Guid> uiFontIds; // cooked fonts the game UI loads beside the default one, each its
                               // own family a label picks by font-family (a title face beside
                               // the body text). Appended: a manifest saved before it reads none.

        // The engine GUI's sheets (foundation.gui's), in order over its built-in theme, each over
        // those before it (a game's own over a shared one). Appended: a manifest saved before it
        // reads none. Its fonts are the UI's (above).
        Array<Guid> guiStyleSheetIds;
        // The size the game's screens (the screen GUI, outside any scene) are written for: they
        // scale with the window as a reference-resolution canvas does, apart from the render
        // resolution. Zero on either axis lays them out in the window's own pixels. Appended.
        u32 guiReferenceWidth = 0;
        u32 guiReferenceHeight = 0;
        // The cooked GuiDocument the player's boot splash shows through the engine GUI while the
        // default scene loads (nil = the engine's own loading screen); its load progress
        // the GUI's data value `bootProgress` (0 to 1). Appended.
        Guid guiLoadingDocumentId;

        // The display (appended: a manifest saved before them reads these defaults).
        // The resolution the game draws at, fitted into whatever shows it (the player's window,
        // the editor's Game tab) by renderFit. Nought on either axis draws at the output's own
        // size, which is what a game that adapts to any size wants.
        u32 renderWidth = 0;
        u32 renderHeight = 0;
        FitMode renderFit = FitMode::Letterbox; // how a fixed resolution fits another shape
        // The player's window: its size (ignored by Borderless, which takes the display's), how
        // it takes the screen, and whether the user may resize it. An export preset overrides
        // these per platform.
        u32 windowWidth = 1280;
        u32 windowHeight = 720;
        WindowMode windowMode = WindowMode::Windowed;
        bool windowResizable = true;
        // How the window presents. A game's options menu changes it (Display.setPresentMode), and
        // the player keeps that choice over this one. Appended: a manifest saved before it reads
        // vsync.
        PresentMode presentMode = PresentMode::Vsync;
        // The shape the game is made for: Any takes the window's; Landscape or Portrait is
        // presented turned on a window of the other shape (a landscape game on a phone held
        // upright).
        ScreenOrientation orientation = ScreenOrientation::Any;

        // The plugins the project enables, in order, each with its platforms and settings. An entry
        // whose plugin is missing is kept as read and written back unchanged. Appended: a manifest
        // saved before it reads none.
        Array<foundation::runtime::EnabledPlugin> plugins;
        // The entries of plugins turned off, kept with their platforms and settings so turning one on
        // again brings its configuration back. Nothing loads or exports them. Appended: a manifest
        // saved before it reads none.
        Array<foundation::runtime::EnabledPlugin> disabledPlugins;

        // The game's quality levels (Render Quality assets), in the order an options menu lists
        // them, and the one it starts at where no export preset picks another (play-in-editor, a run
        // from the project folder): nil is the list's last level, and a project with no list runs at
        // the engine's own highest. An export preset picks its own among these. Appended: a manifest
        // saved before them reads none.
        Array<Guid> qualityLevelIds;
        Guid defaultQualityId;

        // Folders outside the project its MCP tools work in (a game's sources beside it, "../Game"),
        // relative to the project's folder. Listing one grants nothing by itself: a host lets its
        // tools reach a listed folder only once the user has approved it for this project, a record
        // kept in the user's data, never in the project. Appended: a manifest saved before it reads
        // none.
        Array<String> mcpFolders;

        // The asset upgrades (Asset::UpgradeName) every asset of the project has had, so a later
        // open reads none of them again. Not a setting: the editor and the MCP host record them.
        // Appended: a manifest saved before it reads none, and the upgrades run once.
        Array<String> assetUpgrades;

        // The scene-pass MSAA count a manifest of version 11 or before carried, before the count
        // was a quality level's: what the editor's upgrade gives the project's first level. Read
        // from such a manifest alone, never written (so a copy of the settings carries none); 0
        // when the manifest has none.
        u32 msaaSamplesBeforeLevels = 0;

        // The data version the manifest was read at: 0 when it carried none (a type unregistered
        // where it was written). Never written, so a serialized copy of the settings reads 0 and
        // its owner carries it over. A project open asks it to enable what an older project used
        // (EditorProject::EnableLanguagesInUse).
        u32 readDataVersion = 0;

        /// The project's entry for plugin `id`, or null when it enables no such plugin.
        [[nodiscard]] foundation::runtime::EnabledPlugin* FindPlugin(StringView id) noexcept
        {
            for (foundation::runtime::EnabledPlugin& entry : plugins)
            {
                if (entry.id.AsView() == id)
                {
                    return &entry;
                }
            }
            return nullptr;
        }

        /// The entry kept for plugin `id` while it is turned off, or null.
        [[nodiscard]] foundation::runtime::EnabledPlugin* FindDisabledPlugin(StringView id) noexcept
        {
            for (foundation::runtime::EnabledPlugin& entry : disabledPlugins)
            {
                if (entry.id.AsView() == id)
                    return &entry;
            }
            return nullptr;
        }

        /// Turns plugin `id` off: its entry moves to disabledPlugins, settings and all, over any
        /// entry kept there for it before. False when the project enables no such plugin.
        bool DisablePlugin(StringView id)
        {
            for (usize i = 0; i < plugins.Size(); ++i)
            {
                if (plugins[i].id.AsView() != id)
                    continue;
                foundation::runtime::EnabledPlugin entry = Move(plugins[i]);
                plugins.RemoveAt(i);
                ForgetDisabledPlugin(id);
                disabledPlugins.PushBack(Move(entry));
                return true;
            }
            return false;
        }

        /// Turns plugin `id` on and answers its entry: the enabled one when there is one, else the
        /// entry kept when it was turned off (its settings back), else a new entry with defaults.
        foundation::runtime::EnabledPlugin& EnablePlugin(StringView id)
        {
            if (foundation::runtime::EnabledPlugin* entry = FindPlugin(id))
                return *entry;
            for (usize i = 0; i < disabledPlugins.Size(); ++i)
            {
                if (disabledPlugins[i].id.AsView() == id)
                {
                    plugins.PushBack(Move(disabledPlugins[i]));
                    disabledPlugins.RemoveAt(i);
                    return plugins[plugins.Size() - 1];
                }
            }
            foundation::runtime::EnabledPlugin entry;
            entry.id = String(id);
            plugins.PushBack(Move(entry));
            return plugins[plugins.Size() - 1];
        }

        /// Drops the entry kept for plugin `id` while it was off, if any.
        void ForgetDisabledPlugin(StringView id)
        {
            for (usize i = disabledPlugins.Size(); i-- > 0;)
            {
                if (disabledPlugins[i].id.AsView() == id)
                    disabledPlugins.RemoveAt(i);
            }
        }

        /// The player's window in a few words: "1280 × 720, windowed", "1280 × 720, fullscreen",
        /// or "borderless, the display's size".
        [[nodiscard]] String WindowSummary() const
        {
            if (windowMode == WindowMode::Borderless)
                return String(u8"borderless, the display's size");
            return Format(u8"{} × {}, {}", windowWidth, windowHeight, windowMode == WindowMode::Fullscreen ? u8"fullscreen" : u8"windowed");
        }

        /// Whether the game draws at a fixed resolution rather than at its output's size.
        [[nodiscard]] bool HasRenderResolution() const noexcept { return renderWidth > 0 && renderHeight > 0; }

        /// Whether `id` is one of the game's quality levels, the only ones a default or a preset
        /// may start at (an options menu offers the list alone).
        [[nodiscard]] bool IsQualityLevel(const Guid& id) const noexcept
        {
            for (const Guid& level : qualityLevelIds)
            {
                if (level == id)
                {
                    return true;
                }
            }
            return false;
        }

        /// The quality level the game starts at: the player's own choice (`saved`, a level the game
        /// saved for it) when it is still one of the game's levels, else the manifest's default (a
        /// dist's is its export preset's) when it is one, else the list's last. Nil when the game
        /// lists none, which runs at the engine's own highest level.
        [[nodiscard]] Guid StartupQuality(const Guid& saved) const noexcept
        {
            if (!saved.IsNil() && IsQualityLevel(saved))
            {
                return saved;
            }
            if (!defaultQualityId.IsNil() && IsQualityLevel(defaultQualityId))
            {
                return defaultQualityId;
            }
            return qualityLevelIds.IsEmpty() ? Guid{} : qualityLevelIds[qualityLevelIds.Size() - 1];
        }

        /// Re-derives the human-readable path mirror (defaultScene) from its guid after a change:
        /// `pathOf` answers an asset's source-DB path, empty when unknown.
        void RefreshPathMirrors(const Function<String(const Guid&)>& pathOf)
        {
            defaultScene = defaultSceneId.IsNil() ? String() : pathOf(defaultSceneId);
        }

        // The current data version's layout (REFLECT_MEMBERS' DataVersion, 13). Versions 9 to 12
        // still read: they name the run behavior startupScript and startupScriptId; 9 to 11 also
        // carry the scene-pass MSAA count the quality levels now hold (msaaSamplesBeforeLevels); 9
        // and 10 name the native game module by its library path (nativeModule), which becomes the
        // entry of the game's package (NativeModulePackageEntry); version 9 also carries a theme and
        // loading document for a UI library the engine no longer has, read and dropped. Older
        // versions are refused by the versioned-payload reader; outside a payload
        // (CopyProjectSettings) the version reads 0, the current layout.
        void Serialize(ISerializer& ar) override
        {
            const bool reading = ar.Mode() == SerializeMode::Read;
            if (reading)
            {
                readDataVersion = ar.Version();
            }
            const bool v9 = reading && ar.Version() == 9;
            const bool hasNativeModule = reading && (ar.Version() == 9 || ar.Version() == 10);
            const bool startupScriptKeys = reading && ar.Version() >= 9 && ar.Version() <= 12;
            // Before 22 the run behavior was its asset's id and a path mirror; it is a key since.
            const bool runBehaviorAsset = reading && ar.Version() >= 9 && ar.Version() < 22;
            String runBehaviorPath; // read past
            Guid dropped;
            String nativeModule;
            foundation::core::Serialize(ar, "name", name);
            foundation::core::Serialize(ar, "engineVersion", engineVersion);
            ar.Key("defaultSceneId");
            ar.GuidValue(defaultSceneId);
            foundation::core::Serialize(ar, "defaultScene", defaultScene);
            if (runBehaviorAsset)
            {
                foundation::core::Serialize(ar, startupScriptKeys ? "startupScript" : "runBehavior", runBehaviorPath);
            }
            else
            {
                foundation::core::Serialize(ar, "runBehaviorLanguage", runBehaviorLanguage);
                foundation::core::Serialize(ar, "runBehaviorClass", runBehaviorClass);
            }
            if (hasNativeModule)
            {
                foundation::core::Serialize(ar, "nativeModule", nativeModule);
            }
            ar.Key("defaultInputMapId");
            ar.GuidValue(defaultInputMapId);
            Guid formerBusLayout; // the audio plugin's now (MoveBusLayoutIntoAudio)
            if (reading && ar.Version() >= 9 && ar.Version() < 21 && ar.HasKey("defaultBusLayoutId"))
            {
                ar.Key("defaultBusLayoutId");
                ar.GuidValue(formerBusLayout);
            }
            if (v9)
            {
                ar.Key("defaultUiThemeId");
                ar.GuidValue(dropped);
            }
            if (runBehaviorAsset)
            {
                ar.Key(startupScriptKeys ? "startupScriptId" : "runBehaviorId");
                ar.GuidValue(runBehaviorIdBeforeKeys);
            }
            ar.Key("defaultUiFontId");
            ar.GuidValue(defaultUiFontId);
            if (v9)
            {
                ar.Key("loadingDocumentId");
                ar.GuidValue(dropped);
            }
            if (reading && ar.Version() >= 9 && ar.Version() <= 11)
            {
                foundation::core::Serialize(ar, "renderMsaaSamples", msaaSamplesBeforeLevels);
            }
            SerializeAppended(ar, "uiFontIds", uiFontIds);
            SerializeAppended(ar, "renderWidth", renderWidth);
            SerializeAppended(ar, "renderHeight", renderHeight);
            SerializeAppended(ar, "renderFit", renderFit);
            SerializeAppended(ar, "windowWidth", windowWidth);
            SerializeAppended(ar, "windowHeight", windowHeight);
            SerializeAppended(ar, "windowMode", windowMode);
            SerializeAppended(ar, "windowResizable", windowResizable);
            SerializeAppended(ar, "orientation", orientation);
            SerializeAppended(ar, "guiStyleSheetIds", guiStyleSheetIds);
            SerializeAppended(ar, "guiReferenceWidth", guiReferenceWidth);
            SerializeAppended(ar, "guiReferenceHeight", guiReferenceHeight);
            if (ar.Mode() != SerializeMode::Read || ar.HasKey("guiLoadingDocumentId")) // appended
            {
                ar.Key("guiLoadingDocumentId");
                ar.GuidValue(guiLoadingDocumentId);
            }
            SerializeAppended(ar, "plugins", plugins);
            SerializeAppended(ar, "qualityLevelIds", qualityLevelIds);
            if (ar.Mode() != SerializeMode::Read || ar.HasKey("defaultQualityId")) // appended
            {
                ar.Key("defaultQualityId");
                ar.GuidValue(defaultQualityId);
            }
            SerializeAppended(ar, "mcpFolders", mcpFolders);
            SerializeAppended(ar, "presentMode", presentMode);
            SerializeAppended(ar, "disabledPlugins", disabledPlugins);
            SerializeAppended(ar, "assetUpgrades", assetUpgrades);
            if (!nativeModule.IsEmpty())
            {
                foundation::runtime::EnabledPlugin entry = NativeModulePackageEntry(nativeModule.AsView());
                if (!entry.id.IsEmpty() && FindPlugin(entry.id.AsView()) == nullptr)
                {
                    plugins.PushBack(Move(entry));
                }
            }
            // A system that left the engine for an official plugin stays on in a project written
            // before it left: whatever the project did with it still works. Version 0 is a read
            // with no version recorded (the type unregistered where it was written), never an old one.
            for (const FormerlyBuiltIn& former : kFormerlyBuiltIn)
            {
                if (reading && ar.Version() >= 9 && ar.Version() < former.leftAt && FindPlugin(former.id) == nullptr)
                {
                    foundation::runtime::EnabledPlugin entry;
                    entry.id = String(former.id);
                    plugins.PushBack(Move(entry));
                }
            }
            if (!formerBusLayout.IsNil())
            {
                MoveBusLayoutIntoAudio(formerBusLayout);
            }
        }

        /// A project written before audio was a plugin kept its bus layout here: it becomes the
        /// audio plugin's setting (foundation::audio::AudioSettings, whose namespace and name make
        /// the type id its settings are written under), on an entry that has none of its own.
        void MoveBusLayoutIntoAudio(const Guid& layout)
        {
            foundation::runtime::EnabledPlugin* audio = nullptr;
            for (foundation::runtime::EnabledPlugin& entry : plugins)
            {
                audio = entry.id.AsView() == StringView(u8"audio") ? &entry : audio;
            }
            if (audio == nullptr || !audio->settings.IsEmpty())
            {
                return;
            }
            utf8char text[37];
            layout.ToChars(text);
            const String xml = Format(u8"<array name=\"dataVersions\" count=\"1\"><u64 name=\"type\">{}</u64>"
                                      u8"<u32 name=\"version\">1</u32></array>"
                                      u8"<string name=\"defaultBusLayoutId\">{}</string>",
                                      foundation::core::ComputeTypeId("rtti::audio", "AudioSettings"), StringView(text, 36));
            for (const utf8char c : xml.AsView())
            {
                audio->settings.PushBack(static_cast<u8>(c));
            }
        }

        /// The engine's systems that became official plugins, each with the project data version
        /// it left at: a project read at an older version enables it.
        struct FormerlyBuiltIn
        {
            StringView id;
            u32 leftAt;
        };
        static constexpr FormerlyBuiltIn kFormerlyBuiltIn[] = {{u8"particles", 14},       {u8"terrain", 15},
                                                               {u8"navigation", 16},      {u8"physics_jolt", 20},
                                                               {u8"physics", 20},         {u8"audio_miniaudio", 21},
                                                               {u8"audio", 21}};

        /// A script language that became an official plugin: its language id (its plugin's id), the
        /// project data version it left at, the extension of its source files, the extension of its
        /// project file when its classes build together as one (C#'s .csproj), else empty, and the
        /// engine build's option that builds it (a player built for a project builds the languages
        /// the project enables, and no other).
        struct LanguageBecamePlugin
        {
            StringView id;
            u32 leftAt;
            StringView sourceExtension;
            StringView projectExtension;
            StringView buildOption;
        };
        /// A project read at an older version enables the ones whose files it has, and no other.
        /// The extensions are written here because the languages' plugins, which know them, have
        /// not loaded when a project opens.
        static constexpr LanguageBecamePlugin kLanguagesBecamePlugins[] = {
            {u8"luau", 17, u8"luau", {}, u8"OPTION_PLUGIN_LUAU"},
            {u8"angelscript", 18, u8"as", {}, u8"OPTION_PLUGIN_ANGELSCRIPT"},
            {u8"csharp", 19, u8"cs", u8"csproj", u8"OPTION_PLUGIN_CSHARP"}};

        /// Whether the manifest was read at a version older than `version` (and recorded one).
        [[nodiscard]] bool ReadBefore(u32 version) const noexcept { return readDataVersion >= 9 && readDataVersion < version; }

        /// The entry a project before version 11 means by its nativeModule (a library path such as
        /// "Native/libGame.so" or "Native/Game.dll"): the game's package, Plugins/<Game>, its id the
        /// name in lower case. The package's own files are the game's to port; until they are there,
        /// the entry is missing. Empty when the path names no library.
        [[nodiscard]] static foundation::runtime::EnabledPlugin NativeModulePackageEntry(StringView nativeModule)
        {
            foundation::runtime::EnabledPlugin entry;
            StringView name = PathFilename(nativeModule);
            const usize dot = name.FindLast(u8'.');
            if (dot != StringView::kNotFound)
            {
                const StringView extension = name.SubStr(dot + 1, name.Size() - dot - 1);
                name = name.SubStr(0, dot);
                if (extension == StringView(u8"so") && name.StartsWith(u8"lib"))
                {
                    name = name.SubStr(3, name.Size() - 3);
                }
            }
            if (name.IsEmpty())
            {
                return entry;
            }
            entry.id = PluginIdFromName(name);
            entry.path = Format(u8"{}/{}", kProjectPluginsDir, name);
            return entry;
        }
    };

    /// A setting property's string attribute (foundation.settings' kSettingLabelAttribute,
    /// kSettingAssetTypeAttribute and the rest); null when the property has none.
    [[nodiscard]] inline const String* SettingAttribute(const PropertyInfo& property,
                                                        const char* key) noexcept
    {
        const Attribute* found =
            FindAttribute(property, StringView(reinterpret_cast<const utf8char*>(key)));
        return found != nullptr ? found->value.TryGet<String>() : nullptr;
    }

    /// The group a setting shows in: its `category`, or "General" when it names none.
    [[nodiscard]] inline StringView SettingCategory(const PropertyInfo& property) noexcept
    {
        const String* category = SettingAttribute(property, foundation::settings::kSettingCategoryAttribute);
        return category != nullptr ? category->AsView() : foundation::settings::kSettingDefaultCategory;
    }

    /// An asset setting: a Guid property naming one asset of its `assetType`.
    [[nodiscard]] inline bool IsAssetSetting(const PropertyInfo& property) noexcept
    {
        return property.type == &TypeOf<Guid>() &&
               SettingAttribute(property, foundation::settings::kSettingAssetTypeAttribute) != nullptr;
    }

    /// An asset list setting: an Array<Guid> property naming assets of its `assetType`, in order.
    [[nodiscard]] inline bool IsAssetListSetting(const PropertyInfo& property) noexcept
    {
        return property.type == &TypeOf<Array<Guid>>() &&
               SettingAttribute(property, foundation::settings::kSettingAssetTypeAttribute) != nullptr;
    }

    /// Every asset a reflected settings object names, each with the setting that names it (a list
    /// setting once per entry); unset (nil) ones are skipped.
    inline void ForEachSettingAsset(const Instance& settings,
                                    const Function<void(const PropertyInfo&, const Guid&)>& visit)
    {
        for (const PropertyInfo& property : Properties(*settings.Type()))
        {
            if (IsAssetSetting(property))
            {
                const Guid& id = *static_cast<const Guid*>(property.address(settings));
                if (!id.IsNil())
                {
                    visit(property, id);
                }
            }
            else if (IsAssetListSetting(property))
            {
                for (const Guid& id : *static_cast<const Array<Guid>*>(property.address(settings)))
                {
                    if (!id.IsNil())
                    {
                        visit(property, id);
                    }
                }
            }
        }
    }

    /// Every behavior a reflected settings object names: a text setting with the behaviorLanguage
    /// attribute holds the behavior's key, and the setting that attribute names its language
    /// (empty when the settings have no such setting). Unset ones are skipped.
    inline void ForEachSettingBehavior(const Instance& settings,
                                       const Function<void(const PropertyInfo&, StringView language, StringView key)>& visit)
    {
        for (const PropertyInfo& property : Properties(*settings.Type()))
        {
            const String* languageSetting = SettingAttribute(property, foundation::settings::kSettingBehaviorLanguageAttribute);
            if (languageSetting == nullptr || property.type != &TypeOf<String>())
                continue;
            const String& key = *static_cast<const String*>(property.address(settings));
            if (key.IsEmpty())
                continue;
            StringView language;
            for (const PropertyInfo& other : Properties(*settings.Type()))
                if (other.type == &TypeOf<String>() && StringView(reinterpret_cast<const utf8char*>(other.name)) == languageSetting->AsView())
                    language = static_cast<const String*>(other.address(settings))->AsView();
            visit(property, language, key.AsView());
        }
    }

    /// Every asset the project's settings name. Export roots, asset_uses and project_health walk
    /// this and ForEachPluginSettingAsset, so a new asset setting reaches all three by being
    /// reflected.
    inline void ForEachSettingAsset(const ProjectSettings& settings,
                                    const Function<void(const PropertyInfo&, const Guid&)>& visit)
    {
        ForEachSettingAsset(Instance(const_cast<ProjectSettings*>(&settings), &ProjectSettings::StaticType()), visit);
    }

    /// Every asset the settings of the plugins `host` loaded name, each with its plugin's id and
    /// the setting that names it. A plugin that is not loaded is skipped: its settings are bytes
    /// no type here reads.
    inline void ForEachPluginSettingAsset(const foundation::runtime::PluginHost& host,
                                          const Function<void(StringView, const PropertyInfo&, const Guid&)>& visit)
    {
        for (const String& id : host.Loaded())
        {
            ISerializable* settings = host.Settings(id.AsView());
            if (settings == nullptr)
            {
                continue;
            }
            ForEachSettingAsset(Instance(settings, settings->GetType()),
                                [&](const PropertyInfo& property, const Guid& named) { visit(id.AsView(), property, named); });
        }
    }

    /// What became of a project's plugin entry in a host.
    enum class PluginState : u8
    {
        Loaded,
        NotEnabled, // not enabled on the host's platform: absent, as the entry asks
        Refused,    // known, and refused (the reason says why)
        Missing,    // not in this host: its entry and settings are kept as written
        Pending,    // in this host, enabled since it opened the project: it loads when the project next opens
    };

    [[nodiscard]] constexpr StringView PluginStateName(PluginState state) noexcept
    {
        switch (state)
        {
        case PluginState::Loaded: return u8"loaded";
        case PluginState::NotEnabled: return u8"notEnabled";
        case PluginState::Refused: return u8"refused";
        case PluginState::Missing: return u8"missing";
        case PluginState::Pending: return u8"pending";
        }
        return u8"";
    }

    struct PluginStatus
    {
        PluginState state = PluginState::Missing;
        String reason;                    // why it is not loaded; empty when it is
        Array<String> unsupportedPlatforms; // platforms the entry names that its manifest lacks
    };

    /// The status of `entry` in `host`, the process's plugin host after it loaded the project's
    /// entries; a null host is one that loads no plugins, where every entry is missing.
    [[nodiscard]] inline PluginStatus PluginStatusOf(const foundation::runtime::EnabledPlugin& entry,
                                                     const foundation::runtime::PluginHost* host,
                                                     IAllocator& allocator)
    {
        PluginStatus status;
        const StringView id = entry.id.AsView();
        if (host == nullptr)
        {
            status.reason = Format(u8"plugin '{}' is not loaded: this host loads no plugins", id);
            return status;
        }
        if (const foundation::runtime::PluginManifest* manifest = host->Manifest(id); manifest != nullptr)
        {
            status.unsupportedPlatforms = foundation::runtime::UnsupportedPlatforms(entry, *manifest, allocator);
        }
        if (host->IsLoaded(id))
        {
            status.state = PluginState::Loaded;
            return status;
        }
        const foundation::runtime::PluginLoadReport& report = host->Report();
        for (const String& absent : report.notEnabled)
        {
            if (absent.AsView() == id)
            {
                status.state = PluginState::NotEnabled;
                status.reason = Format(u8"plugin '{}' is not enabled on {}", id, host->Platform());
                return status;
            }
        }
        if (const foundation::runtime::PluginRefusal* refusal = report.FindRefusal(id);
            refusal != nullptr && host->Knows(id))
        {
            status.state = PluginState::Refused;
            status.reason = refusal->reason;
            return status;
        }
        if (host->Knows(id) && report.FindRefusal(id) == nullptr)
        {
            // The host offers it, but did not load the project's plugins with it enabled.
            status.state = PluginState::Pending;
            status.reason = Format(u8"plugin '{}' was enabled after the project opened: it loads when the project next opens", id);
            return status;
        }
        status.reason = Format(u8"plugin '{}' is not in this build", id);
        return status;
    }

    /// One built part of a project's package, as the development build lists it.
    struct BuiltPluginPart
    {
        String id;
        foundation::runtime::PluginPartKind kind = foundation::runtime::PluginPartKind::Engine;
        String library; // the shared library's path
    };

    /// The parts a project's development build made (<project>/.cache/plugins-dev/plugin-libraries.txt,
    /// one `id|Kind|library` line each); empty when the project has never been built.
    [[nodiscard]] inline Array<BuiltPluginPart> ReadBuiltPluginParts(StringView projectDir, IAllocator& allocator)
    {
        Array<BuiltPluginPart> parts(allocator);
        const String listPath = PathJoin(PathJoin(projectDir, kProjectPluginsBuildDir, allocator).AsView(), kPluginLibrariesFile, allocator);
        Result<Array<byte>> bytes = ReadFile(listPath.AsView(), allocator);
        if (!bytes.HasValue())
        {
            return parts;
        }
        const StringView text(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size());
        usize start = 0;
        for (usize i = 0; i <= text.Size(); ++i)
        {
            if (i < text.Size() && text[i] != u8'\n')
            {
                continue;
            }
            const StringView line = Trim(text.SubStr(start, i - start));
            start = i + 1;
            const usize first = line.Find(u8'|');
            const usize second = first == StringView::kNotFound ? StringView::kNotFound : line.Find(u8'|', first + 1);
            if (second == StringView::kNotFound)
            {
                continue;
            }
            const Optional<foundation::runtime::PluginPartKind> kind =
                foundation::runtime::ParsePluginPartKind(line.SubStr(first + 1, second - first - 1));
            if (!kind)
            {
                continue;
            }
            parts.PushBack(BuiltPluginPart{String(line.SubStr(0, first), allocator), *kind,
                                           String(line.SubStr(second + 1, line.Size() - second - 1), allocator)});
        }
        return parts;
    }

    /// Adds the project's own packages (the entries with a path) to `host` as development packages:
    /// each package's manifest, and the shared libraries its development build made of the parts
    /// the host's role loads. `stage` gives the path to load a library from (the editor loads a
    /// fresh copy at each reload); none loads it where it was built. A package with no manifest is
    /// left out, so its entry stays missing, and a part never built is refused when it loads. A
    /// plugin this binary links wins over its package.
    inline void AddProjectPackages(foundation::runtime::PluginHost& host, StringView projectDir, const ProjectSettings& settings,
                                   IAllocator& allocator, const Function<String(StringView)>& stage = {})
    {
        const Array<BuiltPluginPart> built = ReadBuiltPluginParts(projectDir, allocator);
        for (const foundation::runtime::EnabledPlugin& entry : settings.plugins)
        {
            if (entry.path.IsEmpty())
            {
                continue;
            }
            UniquePtr<foundation::runtime::PluginManifest> manifest = MakeUnique<foundation::runtime::PluginManifest>(allocator);
            const String packageDir = PathJoin(projectDir, entry.path.AsView(), allocator);
            if (!foundation::runtime::LoadPluginManifest(packageDir.AsView(), *manifest, allocator).IsOk() || manifest->id != entry.id)
            {
                LOG_WARNING(u8"Plugins", u8"plugin '{}': '{}' holds no Plugin.xml of that id", entry.id, entry.path);
                continue;
            }
            Array<foundation::runtime::PluginLibrary> libraries(allocator);
            for (const BuiltPluginPart& part : built)
            {
                if (part.id != entry.id || !foundation::runtime::RoleLoads(host.Role(), part.kind))
                {
                    continue;
                }
                String path = stage ? stage(part.library.AsView()) : String(part.library.AsView(), allocator);
                if (!path.IsEmpty())
                {
                    libraries.PushBack(foundation::runtime::PluginLibrary{part.kind, Move(path)});
                }
            }
            host.AddShared(Move(manifest), Span<const foundation::runtime::PluginLibrary>(libraries.Data(), libraries.Size()));
        }
    }

    /// A plugin a project could enable and does not: a package in its Plugins folder that no entry
    /// names, or a plugin the binary links that no entry enables. `problem` says why one is not
    /// offered (its manifest does not read or does not suit this engine, or its id is taken), empty
    /// when it is.
    struct AvailablePlugin
    {
        String id;
        String path; // the package's folder from the project ("Plugins/<Name>"); empty for a linked plugin
        String name;
        String version;
        Array<String> parts;     // the part kinds its manifest lists
        Array<String> platforms; // the platforms it supports
        String problem;
    };

    /// What a project could enable (DiscoverPlugins), its packages first, by folder name.
    [[nodiscard]] inline Array<AvailablePlugin> DiscoverPlugins(StringView projectDir, const ProjectSettings& settings,
                                                                Span<const foundation::runtime::LinkedPlugin> linked,
                                                                IAllocator& allocator)
    {
        Array<AvailablePlugin> found(allocator);
        const auto describe = [&allocator](const foundation::runtime::PluginManifest& manifest, AvailablePlugin& out)
        {
            out.id = String(manifest.id.AsView(), allocator);
            out.name = String(manifest.name.AsView(), allocator);
            out.version = String(manifest.version.AsView(), allocator);
            for (const foundation::runtime::PluginManifestPart& part : manifest.parts)
            {
                out.parts.PushBack(String(part.kind.AsView(), allocator));
            }
            for (const foundation::runtime::PluginPlatform& platform : manifest.platforms)
            {
                out.platforms.PushBack(String(platform.platform.AsView(), allocator));
            }
        };
        const auto entryWithId = [&settings](StringView id) -> const foundation::runtime::EnabledPlugin*
        {
            for (const foundation::runtime::EnabledPlugin& entry : settings.plugins)
            {
                if (entry.id == id)
                {
                    return &entry;
                }
            }
            return nullptr;
        };
        Array<UniquePtr<foundation::runtime::PluginManifest>> linkedManifests(allocator);
        for (const foundation::runtime::LinkedPlugin& plugin : linked)
        {
            UniquePtr<foundation::runtime::PluginManifest> manifest = MakeUnique<foundation::runtime::PluginManifest>(allocator);
            MemoryStream stream;
            const StringView xml{plugin.manifestXml};
            (void)stream.Write(xml.Data(), xml.Size());
            (void)stream.Seek(0, SeekOrigin::Begin);
            if (foundation::runtime::ReadPluginManifest(stream, *manifest).IsOk())
            {
                linkedManifests.PushBack(Move(manifest));
            }
        }

        // The packages: each folder of Plugins/ holding a Plugin.xml, by name.
        Array<String> folders(allocator);
        const String pluginsDir = PathJoin(projectDir, kProjectPluginsDir, allocator);
        (void)ListDirectory(
            pluginsDir.AsView(),
            [](void* ctx, StringView name, bool isDirectory)
            {
                if (isDirectory)
                {
                    static_cast<Array<String>*>(ctx)->PushBack(String(name));
                }
            },
            &folders);
        for (usize i = 1; i < folders.Size(); ++i)
        {
            for (usize j = i; j > 0 && folders[j].AsView().Compare(folders[j - 1].AsView()) < 0; --j)
            {
                Swap(folders[j], folders[j - 1]);
            }
        }
        for (const String& folder : folders)
        {
            const String path = Format(u8"{}/{}", kProjectPluginsDir, folder);
            bool named = false;
            for (const foundation::runtime::EnabledPlugin& entry : settings.plugins)
            {
                named = named || entry.path == path;
            }
            const String packageDir = PathJoin(projectDir, path.AsView(), allocator);
            if (named || !FileExists(PathJoin(packageDir.AsView(), foundation::runtime::kPluginManifestFile, allocator).AsView()))
            {
                continue; // an entry's package, or a folder that is no package
            }
            AvailablePlugin plugin;
            plugin.path = path;
            foundation::runtime::PluginManifest manifest;
            if (!foundation::runtime::LoadPluginManifest(packageDir.AsView(), manifest, allocator).IsOk())
            {
                plugin.problem = Format(u8"'{}': its Plugin.xml does not read", path);
                found.PushBack(Move(plugin));
                continue;
            }
            describe(manifest, plugin);
            String whyNot;
            if (!foundation::runtime::CheckPluginManifest(manifest, kEngineVersionString, whyNot))
            {
                plugin.problem = Move(whyNot);
            }
            else if (const foundation::runtime::EnabledPlugin* entry = entryWithId(manifest.id.AsView()))
            {
                plugin.problem = entry->path.IsEmpty()
                                     ? Format(u8"plugin '{}' is already enabled, as the engine's", manifest.id)
                                     : Format(u8"plugin '{}' is already enabled from '{}'", manifest.id, entry->path);
            }
            else
            {
                for (const UniquePtr<foundation::runtime::PluginManifest>& other : linkedManifests)
                {
                    if (other->id == manifest.id)
                    {
                        plugin.problem = Format(u8"plugin '{}' is linked into this build", manifest.id);
                    }
                }
                for (const AvailablePlugin& earlier : found)
                {
                    if (plugin.problem.IsEmpty() && earlier.id == manifest.id)
                    {
                        plugin.problem = Format(u8"plugin '{}' is also in '{}'", manifest.id, earlier.path);
                    }
                }
            }
            found.PushBack(Move(plugin));
        }

        // The plugins this binary links that no entry enables.
        for (const UniquePtr<foundation::runtime::PluginManifest>& manifest : linkedManifests)
        {
            if (entryWithId(manifest->id.AsView()) != nullptr)
            {
                continue;
            }
            AvailablePlugin plugin;
            describe(*manifest, plugin);
            found.PushBack(Move(plugin));
        }
        return found;
    }

    /// The group a project's source database shows the enabled plugins' content in, one linked
    /// group per plugin (Plugins/<id>), and the folder of the sources mount their Sources/ are at.
    inline constexpr StringView kPluginContentGroup = u8"Plugins";

    /// An enabled plugin's content, linked into a project: its Content/ at Plugins/<id> in the
    /// source database's mount, and its Sources/ (when it has any) at the same path in the sources
    /// mount. Read-only for an official plugin in an editor distribution, whose copy is the
    /// install's; editable in a source checkout, where an edit writes into the package, and always
    /// for a project's own package.
    struct PluginContentLink
    {
        String id;
        String path;    // Plugins/<id>, in both mounts
        String content; // the package's Content/, on disk
        String sources; // the package's Sources/, on disk; empty when it has none
        String version; // the plugin's, from its manifest (empty when that does not read)
        bool official = false; // the engine's, not a project package: its content cooks per engine version too
        bool readOnly = false;
    };

    /// The content links of the plugins `settings` enables, for the project at `projectDir`: a
    /// project package's from its folder, an official plugin's from its package as this binary's
    /// plugins list names it (a source checkout's), else from the copy the editor distribution at
    /// `dataRoot` keeps. A plugin with no Content/ has none. Each carries its plugin's version, read
    /// from the package's manifest.
    [[nodiscard]] inline Array<PluginContentLink> FindPluginContentLinks(StringView projectDir, const ProjectSettings& settings,
                                                                        StringView dataRoot, IAllocator& allocator)
    {
        Array<PluginContentLink> links;
        const Array<foundation::runtime::LinkedPluginFolder> listed = foundation::runtime::ReadOwnPluginFolders();
        const Span<const foundation::runtime::LinkedPluginFolder> list(listed.Data(), listed.Size());
        const bool distribution = foundation::runtime::IsDistribution(dataRoot);
        for (const foundation::runtime::EnabledPlugin& entry : settings.plugins)
        {
            const bool official = entry.path.IsEmpty();
            const String package = official ? foundation::runtime::FindPluginPackageFolder(dataRoot, entry.id.AsView(), list)
                                            : PathJoin(projectDir, entry.path.AsView());
            String content = package.IsEmpty() ? String() : PathJoin(package.AsView(), kProjectContentDir);
            if (content.IsEmpty() || !DirectoryExists(content.AsView()))
                continue;
            PluginContentLink link;
            link.id = String(entry.id.AsView());
            link.path = Format(u8"{}/{}", kPluginContentGroup, entry.id);
            link.content = Move(content);
            if (String sources = PathJoin(package.AsView(), kProjectSourcesDir); DirectoryExists(sources.AsView()))
                link.sources = Move(sources);
            foundation::runtime::PluginManifest manifest;
            if (foundation::runtime::LoadPluginManifest(package.AsView(), manifest, allocator).IsOk())
                link.version = String(manifest.version.AsView());
            link.official = official;
            link.readOnly = official && distribution;
            links.PushBack(Move(link));
        }
        return links;
    }

    /// Of two records with one guid, the one that keeps it (ContentScanOptions::keepsIdentity, by
    /// their paths): the project's own over a plugin's (Plugins/<id>), and of two plugins' the one
    /// `settings` lists first; two of one rank, the later one takes it, as with no rule.
    [[nodiscard]] inline Function<bool(StringView, StringView)> KeepsContentIdentity(const ProjectSettings& settings)
    {
        Array<String> order;
        for (const foundation::runtime::EnabledPlugin& entry : settings.plugins)
            order.PushBack(String(entry.id.AsView()));
        return [order = Move(order)](StringView held, StringView claiming)
        {
            const auto rank = [&order](StringView path) -> usize // the project's own first, then the plugins in order
            {
                StringView rest;
                if (!foundation::vfs::AfterFolder(path, kPluginContentGroup, rest))
                    return 0;
                for (usize i = 0; i < order.Size(); ++i)
                    if (StringView inPlugin; foundation::vfs::AfterFolder(rest, order[i].AsView(), inPlugin))
                        return i + 1;
                return order.Size() + 1;
            };
            return rank(held) < rank(claiming);
        };
    }

    /// Loads the plugins `settings` enables into `host`, the process's plugin host for its role,
    /// after adding the plugins this binary links. What loaded is logged, and what did not, each
    /// with why; the report says the same. A plugin that does not load leaves its entry as it is.
    inline foundation::runtime::PluginLoadReport LoadProjectPlugins(foundation::runtime::PluginHost& host,
                                                                    Span<const foundation::runtime::LinkedPlugin> linked,
                                                                    const ProjectSettings& settings)
    {
        if (!host.AddLinked(linked).IsOk())
        {
            LOG_ERROR(u8"Plugins", u8"a plugin linked into this build has a manifest that does not read");
        }
        foundation::runtime::PluginLoadReport report = host.Load(
            Span<const foundation::runtime::EnabledPlugin>(settings.plugins.Data(), settings.plugins.Size()));
        for (const String& id : report.loaded)
        {
            LOG_INFO(u8"Plugins", u8"plugin '{}' loaded ({})", id, foundation::runtime::HostRoleName(host.Role()));
        }
        for (const foundation::runtime::PluginRefusal& refusal : report.refused)
        {
            LOG_WARNING(u8"Plugins", u8"{}; its entry and settings are kept", refusal.reason);
        }
        return report;
    }

    /// Read a manifest (Project.xml / player.xml) from `root`. NotFound when absent.
    [[nodiscard]] inline Status LoadProjectSettings(vfs::IFileSystem& root, ProjectSettings& out,
                                                    StringView fileName = kProjectManifestFile)
    {
        UniquePtr<IStream> stream = root.Open(fileName, FileMode::Read);
        if (!stream)
        {
            return Status{ErrorCode::NotFound};
        }
        SerializerFactory factory = foundation::xml::XmlSerializerFactory();
        UniquePtr<SerializerContext> ctx = factory(*stream, SerializeMode::Read);
        if (!ctx || ctx->serializer == nullptr)
        {
            return Status{ErrorCode::Internal};
        }
        BeginVersionedPayload(*ctx->serializer, ProjectSettings::StaticType());
        out.Serialize(*ctx->serializer);
        EndVersionedPayload(*ctx->serializer);
        return ctx->serializer->IsOk() ? Status{} : ctx->serializer->GetStatus();
    }

    /// The manifest a player runs from `root`: a dist's player.xml, else a dev tree's
    /// Project.xml. NotFound with neither.
    [[nodiscard]] inline Status LoadPlayerManifest(vfs::IFileSystem& root, ProjectSettings& out)
    {
        if (LoadProjectSettings(root, out, kDistManifestFile).IsOk())
        {
            return Status{};
        }
        return LoadProjectSettings(root, out);
    }

    /// The one copy of a manifest (a ProjectSettings is serializable, so it has no copy): through
    /// its own Serialize body, so every field written there is copied and no hand-written list
    /// of fields can drift from it.
    [[nodiscard]] inline Status CopyProjectSettings(const ProjectSettings& from, ProjectSettings& to)
    {
        MemoryStream buffer;
        {
            BinarySerializer writer(buffer, SerializeMode::Write);
            const_cast<ProjectSettings&>(from).Serialize(writer); // a write only reads the fields
            if (!writer.IsOk())
            {
                return writer.GetStatus();
            }
        }
        (void)buffer.Seek(0, SeekOrigin::Begin);
        BinarySerializer reader(buffer, SerializeMode::Read);
        to.Serialize(reader);
        return reader.IsOk() ? Status{} : reader.GetStatus();
    }

    /// Write a manifest to `root`.
    [[nodiscard]] inline Status SaveProjectSettings(vfs::IWritableFileSystem& writable,
                                                    ProjectSettings& settings,
                                                    StringView fileName = kProjectManifestFile)
    {
        settings.engineVersion = String(kEngineVersionString); // every save re-stamps
        MemoryStream buffer;
        SerializerFactory factory = foundation::xml::XmlSerializerFactory();
        UniquePtr<SerializerContext> ctx = factory(buffer, SerializeMode::Write);
        if (!ctx || ctx->serializer == nullptr)
        {
            return Status{ErrorCode::Internal};
        }
        BeginVersionedPayload(*ctx->serializer, ProjectSettings::StaticType());
        settings.Serialize(*ctx->serializer);
        EndVersionedPayload(*ctx->serializer);
        if (!ctx->serializer->IsOk())
        {
            return ctx->serializer->GetStatus();
        }
        ctx->Flush(buffer);
        return writable.Save(fileName, buffer.Bytes());
    }

}
