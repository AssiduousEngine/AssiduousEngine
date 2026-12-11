// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Runtime - :plugin_manifest partition.
//
// A plugin package's manifest, `<package>/Plugin.xml`: the one place its identity, parts,
// dependencies and platforms are written. The build reads it to declare the parts
// (cmake/Plugins.cmake, util_add_plugin), and the plugin host reads it to decide what loads;
// both read the same file, so nothing about a plugin is written twice.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module foundation.runtime:plugin_manifest;

import foundation.core;
import foundation.xml.serialization;

using namespace foundation::core;

export namespace foundation::runtime
{
    inline constexpr StringView kPluginManifestFile = u8"Plugin.xml";

    // The parts a package may have, named after the hosts that load them. A part's
    // module is `<Name>.<Kind>`, `<Name>` being the package's folder.
    enum class PluginPartKind : u8
    {
        Engine,   // runtime half: every host
        Pipeline, // asset types, importers, builders, creators: the editor and the CLI tools
        Tooling,  // headless tooling (MCP tools, export hooks): the editor, Export and Mcp
        Editor,   // editor UI only
    };

    inline constexpr PluginPartKind kPluginPartKinds[] = {PluginPartKind::Engine, PluginPartKind::Pipeline,
                                                          PluginPartKind::Tooling, PluginPartKind::Editor};

    [[nodiscard]] constexpr StringView PluginPartKindName(PluginPartKind kind) noexcept
    {
        switch (kind)
        {
        case PluginPartKind::Engine: return u8"Engine";
        case PluginPartKind::Pipeline: return u8"Pipeline";
        case PluginPartKind::Tooling: return u8"Tooling";
        case PluginPartKind::Editor: return u8"Editor";
        }
        return u8"";
    }

    // The kind a manifest names (exact, case-sensitive: the name is also a folder suffix).
    [[nodiscard]] constexpr Optional<PluginPartKind> ParsePluginPartKind(StringView name) noexcept
    {
        for (PluginPartKind kind : kPluginPartKinds)
        {
            if (PluginPartKindName(kind) == name)
            {
                return kind;
            }
        }
        return {};
    }

    // A version as manifests write it: "major.minor" or "major.minor.patch", decimal.
    struct PluginVersion
    {
        u32 major = 0;
        u32 minor = 0;
        u32 patch = 0;
    };

    [[nodiscard]] inline Optional<PluginVersion> ParsePluginVersion(StringView text) noexcept
    {
        u32 fields[3] = {0, 0, 0};
        u32 count = 0;
        usize start = 0;
        for (usize i = 0; i <= text.Size(); ++i)
        {
            if (i < text.Size() && text[i] != u8'.')
            {
                if (!IsDigit(text[i]))
                {
                    return {};
                }
                continue;
            }
            if (i == start || count == 3)
            {
                return {}; // an empty field, or a fourth one
            }
            const Optional<i64> value = ParseInt(text.SubStr(start, i - start));
            if (!value || *value < 0 || *value > 0xFFFFFFFFll)
            {
                return {};
            }
            fields[count++] = static_cast<u32>(*value);
            start = i + 1;
        }
        if (count < 2)
        {
            return {};
        }
        return PluginVersion{fields[0], fields[1], fields[2]};
    }

    // Whether `version` is `minimum` or later (a dependency's version against what a plugin asks).
    [[nodiscard]] constexpr bool VersionAtLeast(PluginVersion version, PluginVersion minimum) noexcept
    {
        if (version.major != minimum.major)
        {
            return version.major > minimum.major;
        }
        if (version.minor != minimum.minor)
        {
            return version.minor > minimum.minor;
        }
        return version.patch >= minimum.patch;
    }

    // Whether an engine at `engine` satisfies a plugin built for `required`: the same major, and
    // at least the required minor and patch. Before 1.0 a minor release may break plugins, so
    // there the minor must match too.
    [[nodiscard]] constexpr bool EngineSatisfies(PluginVersion engine, PluginVersion required) noexcept
    {
        if (engine.major != required.major)
        {
            return false;
        }
        if (engine.major == 0)
        {
            return engine.minor == required.minor && engine.patch >= required.patch;
        }
        if (engine.minor != required.minor)
        {
            return engine.minor > required.minor;
        }
        return engine.patch >= required.patch;
    }

    // A plugin id: lower case ASCII letters, digits and underscores, starting with a letter. It
    // keys the project's entry and names the generated entry symbols (`PluginPart_<id>_<Kind>`),
    // so it must be a C identifier, and it is stable: renaming it orphans every project's entry.
    [[nodiscard]] constexpr bool IsValidPluginId(StringView id) noexcept
    {
        if (id.IsEmpty() || !(id[0] >= u8'a' && id[0] <= u8'z'))
        {
            return false;
        }
        for (char8_t c : id)
        {
            const bool ok = (c >= u8'a' && c <= u8'z') || IsDigit(c) || c == u8'_';
            if (!ok)
            {
                return false;
            }
        }
        return true;
    }

    // A slot's name: plugin-id-like segments joined by dots ("online.backend", "physics.backend").
    [[nodiscard]] constexpr bool IsValidSlotName(StringView slot) noexcept
    {
        usize start = 0;
        for (usize i = 0; i <= slot.Size(); ++i)
        {
            if (i == slot.Size() || slot[i] == u8'.')
            {
                if (!IsValidPluginId(slot.SubStr(start, i - start)))
                {
                    return false;
                }
                start = i + 1;
            }
        }
        return true;
    }

    // What a plugin needs loaded before it: one plugin by id, at least `version`, or whichever
    // enabled plugin provides `slot` ("physics.backend"), any version. One of `id` and `slot`.
    struct PluginDependency
    {
        String id;      // the plugin depended on
        String version; // its minimum version
        String slot{};  // or the slot depended on, filled by any one provider

        [[nodiscard]] bool IsSlot() const noexcept { return !slot.IsEmpty(); }
        // What the dependency names in a message: the plugin's id, or "a provider of 'slot'".
        [[nodiscard]] String Named() const
        {
            return IsSlot() ? Format(u8"a provider of '{}'", slot) : Format(u8"'{}'", id);
        }

        void Serialize(ISerializer& ar)
        {
            foundation::core::Serialize(ar, "id", id);
            foundation::core::Serialize(ar, "version", version);
            if (ar.Mode() == SerializeMode::Write || ar.Version() >= 2) // a version 1 manifest has none
            {
                foundation::core::Serialize(ar, "slot", slot);
            }
        }
    };

    struct PluginManifestPart
    {
        String kind; // a PluginPartKind's name

        void Serialize(ISerializer& ar) { foundation::core::Serialize(ar, "kind", kind); }
    };

    // A platform the plugin supports and the files it deploys there (relative to the package).
    // Android, iOS and console entries later add their non-C++ pieces as more fields here.
    struct PluginPlatform
    {
        String platform; // the export platform's tag: "Linux64", "Win64", "Web"
        Array<String> deploy{};

        void Serialize(ISerializer& ar)
        {
            foundation::core::Serialize(ar, "platform", platform);
            foundation::core::Serialize(ar, "deploy", deploy);
        }
    };

    // ADL hooks so Serialize(ar, Array<T>&) frames each record as its own object node.
    inline void Serialize(ISerializer& ar, PluginDependency& value)
    {
        ar.BeginObject();
        value.Serialize(ar);
        ar.EndObject();
    }
    inline void Serialize(ISerializer& ar, PluginManifestPart& value)
    {
        ar.BeginObject();
        value.Serialize(ar);
        ar.EndObject();
    }
    inline void Serialize(ISerializer& ar, PluginPlatform& value)
    {
        ar.BeginObject();
        value.Serialize(ar);
        ar.EndObject();
    }

    class PluginManifest final : public ISerializable
    {
        RTTI_OBJECT(PluginManifest, ISerializable)
    public:
        String id;            // stable, lower case (IsValidPluginId)
        String name;          // for display
        String version;       // the plugin's own version
        String engineVersion; // the engine version it was written for (EngineSatisfies)
        Array<PluginDependency> dependsOn;
        Array<String> provides; // named slots, at most one enabled provider each ("online.backend")
        Array<PluginManifestPart> parts;
        Array<PluginPlatform> platforms; // a platform not listed is unsupported

        [[nodiscard]] bool HasPart(PluginPartKind kind) const noexcept
        {
            for (const PluginManifestPart& part : parts)
            {
                if (part.kind.AsView() == PluginPartKindName(kind))
                {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] const PluginPlatform* FindPlatform(StringView platform) const noexcept
        {
            for (const PluginPlatform& entry : platforms)
            {
                if (entry.platform.AsView() == platform)
                {
                    return &entry;
                }
            }
            return nullptr;
        }

        void Serialize(ISerializer& ar) override
        {
            foundation::core::Serialize(ar, "id", id);
            foundation::core::Serialize(ar, "name", name);
            foundation::core::Serialize(ar, "version", version);
            foundation::core::Serialize(ar, "engineVersion", engineVersion);
            foundation::core::Serialize(ar, "dependsOn", dependsOn);
            foundation::core::Serialize(ar, "provides", provides);
            foundation::core::Serialize(ar, "parts", parts);
            foundation::core::Serialize(ar, "platforms", platforms);
        }
    };

    // Checks what the reader cannot: the id's form, the versions, the part kinds, and that an
    // engine at `engineVersion` satisfies the plugin. False with the reason in `whyNot`; a host
    // refuses the plugin with that message and never crashes on it.
    [[nodiscard]] inline bool CheckPluginManifest(const PluginManifest& manifest, StringView engineVersion,
                                                  String& whyNot)
    {
        if (!IsValidPluginId(manifest.id.AsView()))
        {
            whyNot = Format(u8"plugin id '{}' is not lower case letters, digits and underscores starting with a letter",
                            manifest.id);
            return false;
        }
        if (!ParsePluginVersion(manifest.version.AsView()))
        {
            whyNot = Format(u8"plugin '{}': version '{}' is not major.minor[.patch]", manifest.id, manifest.version);
            return false;
        }
        const Optional<PluginVersion> required = ParsePluginVersion(manifest.engineVersion.AsView());
        if (!required)
        {
            whyNot = Format(u8"plugin '{}': engineVersion '{}' is not major.minor[.patch]", manifest.id,
                            manifest.engineVersion);
            return false;
        }
        const Optional<PluginVersion> engine = ParsePluginVersion(engineVersion);
        if (!engine || !EngineSatisfies(*engine, *required))
        {
            whyNot = Format(u8"plugin '{}' needs engine {}; this engine is {}", manifest.id, manifest.engineVersion,
                            engineVersion);
            return false;
        }
        for (usize i = 0; i < manifest.parts.Size(); ++i)
        {
            const StringView kind = manifest.parts[i].kind.AsView();
            if (!ParsePluginPartKind(kind))
            {
                whyNot = Format(u8"plugin '{}': unknown part kind '{}' (Engine, Pipeline, Tooling or Editor)",
                                manifest.id, kind);
                return false;
            }
            for (usize j = 0; j < i; ++j)
            {
                if (manifest.parts[j].kind.AsView() == kind)
                {
                    whyNot = Format(u8"plugin '{}': part '{}' is listed twice", manifest.id, kind);
                    return false;
                }
            }
        }
        for (const PluginDependency& dependency : manifest.dependsOn)
        {
            if (dependency.IsSlot())
            {
                if (!dependency.id.IsEmpty() || !dependency.version.IsEmpty())
                {
                    whyNot = Format(u8"plugin '{}': the dependency on slot '{}' also names a plugin or a version; it is any "
                                    u8"provider of the slot",
                                    manifest.id, dependency.slot);
                    return false;
                }
                if (!IsValidSlotName(dependency.slot.AsView()))
                {
                    whyNot = Format(u8"plugin '{}': slot '{}' is not dot-separated lower case names", manifest.id,
                                    dependency.slot);
                    return false;
                }
                for (const String& provided : manifest.provides)
                {
                    if (provided == dependency.slot)
                    {
                        whyNot = Format(u8"plugin '{}' depends on slot '{}', which it provides itself", manifest.id,
                                        dependency.slot);
                        return false;
                    }
                }
                continue;
            }
            if (!IsValidPluginId(dependency.id.AsView()) || dependency.id == manifest.id)
            {
                whyNot = Format(u8"plugin '{}': dependency '{}' is not another plugin's id", manifest.id,
                                dependency.id);
                return false;
            }
            if (!ParsePluginVersion(dependency.version.AsView()))
            {
                whyNot = Format(u8"plugin '{}': dependency '{}' version '{}' is not major.minor[.patch]", manifest.id,
                                dependency.id, dependency.version);
                return false;
            }
        }
        return true;
    }

    // Reads a manifest from `stream` (the XML of a Plugin.xml).
    [[nodiscard]] inline Status ReadPluginManifest(IStream& stream, PluginManifest& out)
    {
        SerializerFactory factory = foundation::xml::XmlSerializerFactory();
        UniquePtr<SerializerContext> ctx = factory(stream, SerializeMode::Read);
        if (!ctx || ctx->serializer == nullptr)
        {
            return Status{ErrorCode::Internal};
        }
        BeginVersionedPayload(*ctx->serializer, PluginManifest::StaticType());
        out.Serialize(*ctx->serializer);
        EndVersionedPayload(*ctx->serializer);
        return ctx->serializer->IsOk() ? Status{} : ctx->serializer->GetStatus();
    }

    // Reads `<packageDir>/Plugin.xml`. NotFound when the package has none.
    [[nodiscard]] inline Status LoadPluginManifest(StringView packageDir, PluginManifest& out, IAllocator& allocator)
    {
        const String path = PathJoin(packageDir, kPluginManifestFile, allocator);
        FileStream file(path.AsView(), FileMode::Read);
        if (!file.IsValid())
        {
            return Status{ErrorCode::NotFound};
        }
        return ReadPluginManifest(file, out);
    }

    // A plugin a binary links, as the build lists it beside the binary ("<binary>.plugins", one
    // `id|package folder` line each; util_link_plugins): its id and its package folder, absolute (a
    // relative one, a template bundle's copy, resolves against the binary's directory).
    struct LinkedPluginFolder
    {
        String id;
        String packageDir;
    };

    // The plugins listed beside the binary `binaryBase` in `binaryDir`; none when it lists none.
    [[nodiscard]] inline Array<LinkedPluginFolder> ReadLinkedPluginFolders(StringView binaryDir, StringView binaryBase)
    {
        Array<LinkedPluginFolder> plugins;
        Result<Array<byte>> bytes = ReadFile(PathJoin(binaryDir, Format(u8"{}.plugins", binaryBase).AsView()).AsView());
        if (!bytes.HasValue())
        {
            return plugins;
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
            const usize bar = line.Find(u8'|');
            if (bar == StringView::kNotFound)
            {
                continue;
            }
            const StringView dir = line.SubStr(bar + 1, line.Size() - bar - 1);
            const bool absolute = !dir.IsEmpty() && (dir[0] == u8'/' || (dir.Size() > 1 && dir[1] == u8':'));
            plugins.PushBack(LinkedPluginFolder{String(line.SubStr(0, bar)), absolute ? String(dir) : PathJoin(binaryDir, dir)});
        }
        return plugins;
    }

    // The plugins the running binary links, from the list beside it (its file name without a
    // Windows ".exe"); none when there is no list, as in a distribution or the web.
    [[nodiscard]] inline Array<LinkedPluginFolder> ReadOwnPluginFolders()
    {
        const String executable = GetExecutablePath();
        StringView name = PathFilename(executable.AsView());
        constexpr StringView kExe = u8".exe";
        if (name.Size() > kExe.Size() && name.SubStr(name.Size() - kExe.Size(), kExe.Size()) == kExe)
        {
            name = name.SubStr(0, name.Size() - kExe.Size());
        }
        return ReadLinkedPluginFolders(GetExecutableDirectory().AsView(), name);
    }

    // Where an editor distribution keeps the official plugins' files, under its data root: each
    // plugin's under `Plugins/<id>/` (its data files in `Plugins/<id>/Data`), since no package
    // folder is there.
    inline constexpr StringView kDistributionPluginsFolder = u8"Plugins";

    // A plugin's data folder: the files it reads at the paths they would have under the data root.
    struct PluginDataFolder
    {
        String id;
        String folder;
    };

    // The marker an editor distribution writes beside its data root's .dataroot: in one, the
    // official plugins' files are copies under Plugins/<id>/ and their content is read-only.
    inline constexpr StringView kDistributionMarker = u8".distribution";

    // Whether the data root `dataRoot` is an editor distribution's (it holds the marker).
    [[nodiscard]] inline bool IsDistribution(StringView dataRoot)
    {
        return !dataRoot.IsEmpty() && FileExists(PathJoin(dataRoot, kDistributionMarker).AsView());
    }

    // The folder holding plugin `id`'s files (Data/, Content/, Sources/): its package as `listed`
    // names it (a source checkout's), else the copy an editor distribution keeps under `dataRoot`
    // (`Plugins/<id>`); empty when neither is there.
    [[nodiscard]] inline String FindPluginPackageFolder(StringView dataRoot, StringView id, Span<const LinkedPluginFolder> listed)
    {
        for (const LinkedPluginFolder& plugin : listed)
        {
            if (plugin.id.AsView() == id && DirectoryExists(plugin.packageDir.AsView()))
            {
                return String(plugin.packageDir.AsView());
            }
        }
        if (!dataRoot.IsEmpty())
        {
            String copied = PathJoin(PathJoin(dataRoot, kDistributionPluginsFolder).AsView(), id);
            if (DirectoryExists(copied.AsView()))
            {
                return copied;
            }
        }
        return String();
    }

    // Where plugin `id`'s data files are: the Data/ of the folder FindPluginPackageFolder finds;
    // empty when it has none.
    [[nodiscard]] inline String FindPluginDataFolder(StringView dataRoot, StringView id, Span<const LinkedPluginFolder> listed)
    {
        const String package = FindPluginPackageFolder(dataRoot, id, listed);
        String folder = package.IsEmpty() ? String() : PathJoin(package.AsView(), u8"Data");
        return DirectoryExists(folder.AsView()) ? folder : String();
    }

    // Every plugin data folder the running binary has: each listed package's Data/ (a source
    // checkout's), and each copy an editor distribution keeps under `dataRoot`.
    [[nodiscard]] inline Array<PluginDataFolder> FindOwnPluginDataFolders(StringView dataRoot)
    {
        Array<PluginDataFolder> found;
        const Array<LinkedPluginFolder> listed = ReadOwnPluginFolders();
        for (const LinkedPluginFolder& plugin : listed)
        {
            String folder = PathJoin(plugin.packageDir.AsView(), u8"Data");
            if (DirectoryExists(folder.AsView()))
            {
                found.PushBack(PluginDataFolder{String(plugin.id.AsView()), Move(folder)});
            }
        }
        if (dataRoot.IsEmpty())
        {
            return found;
        }
        const String copies = PathJoin(dataRoot, kDistributionPluginsFolder);
        Array<String> ids;
        (void)ListDirectory(
            copies.AsView(),
            [](void* context, StringView name, bool isDirectory)
            {
                if (isDirectory)
                {
                    static_cast<Array<String>*>(context)->PushBack(String(name));
                }
            },
            &ids);
        for (const String& id : ids)
        {
            bool known = false;
            for (const PluginDataFolder& plugin : found)
            {
                known = known || plugin.id == id;
            }
            String folder = PathJoin(PathJoin(copies.AsView(), id.AsView()).AsView(), u8"Data");
            if (!known && DirectoryExists(folder.AsView()))
            {
                found.PushBack(PluginDataFolder{String(id.AsView()), Move(folder)});
            }
        }
        return found;
    }

    // The official plugins' data folders in the source checkout at `checkout`
    // (Code/Plugins/<Name>/Data), each under its manifest's id. For what reads a checkout's files by
    // path rather than through a host's data mount: the suites, a sample.
    [[nodiscard]] inline Array<PluginDataFolder> FindSourcePluginDataFolders(StringView checkout, IAllocator& allocator)
    {
        const String plugins = PathJoin(checkout, u8"Code/Plugins");
        Array<String> names;
        (void)ListDirectory(
            plugins.AsView(),
            [](void* context, StringView name, bool isDirectory)
            {
                if (isDirectory)
                {
                    static_cast<Array<String>*>(context)->PushBack(String(name));
                }
            },
            &names);
        Array<PluginDataFolder> found;
        for (const String& name : names)
        {
            const String package = PathJoin(plugins.AsView(), name.AsView());
            String folder = PathJoin(package.AsView(), u8"Data");
            PluginManifest manifest;
            if (DirectoryExists(folder.AsView()) && LoadPluginManifest(package.AsView(), manifest, allocator).IsOk())
            {
                found.PushBack(PluginDataFolder{String(manifest.id.AsView()), Move(folder)});
            }
        }
        return found;
    }

    // The file a data-relative path names in the source checkout at `checkout`, as a host's data
    // mount would read it: `<checkout>/Data/<relative>`, else the official plugin package that holds
    // it (Code/Plugins/<Name>/Data/<relative>); empty when neither does. For the suites, which read
    // a checkout's files by path.
    [[nodiscard]] inline String FindSourceDataFile(StringView checkout, StringView relative, IAllocator& allocator)
    {
        String engine = PathJoin(PathJoin(checkout, u8"Data").AsView(), relative);
        if (FileExists(engine.AsView()))
        {
            return engine;
        }
        for (const PluginDataFolder& plugin : FindSourcePluginDataFolders(checkout, allocator))
        {
            String file = PathJoin(plugin.folder.AsView(), relative);
            if (FileExists(file.AsView()))
            {
                return file;
            }
        }
        return String();
    }

    // Writes `manifest` as XML into `out` (the scaffold and the tests write manifests this way).
    [[nodiscard]] inline Status WritePluginManifest(PluginManifest& manifest, MemoryStream& out)
    {
        SerializerFactory factory = foundation::xml::XmlSerializerFactory();
        UniquePtr<SerializerContext> ctx = factory(out, SerializeMode::Write);
        if (!ctx || ctx->serializer == nullptr)
        {
            return Status{ErrorCode::Internal};
        }
        BeginVersionedPayload(*ctx->serializer, PluginManifest::StaticType());
        manifest.Serialize(*ctx->serializer);
        EndVersionedPayload(*ctx->serializer);
        if (!ctx->serializer->IsOk())
        {
            return ctx->serializer->GetStatus();
        }
        ctx->Flush(out);
        return Status{};
    }

    // Data version 2: a dependency may name a slot. A version 1 manifest (ids alone) still reads.
    const TypeInfo& PluginManifest::StaticType() noexcept
    {
        static const TypeInfo info = []()
        {
            TypeInfo type = MakeTypeInfo<PluginManifest>("PluginManifest", "rtti::foundation::runtime",
                                                         &PluginManifest::Super::StaticType(), 2);
            KeepLegacyReader(type, 1);
            return type;
        }();
        return info;
    }
}
