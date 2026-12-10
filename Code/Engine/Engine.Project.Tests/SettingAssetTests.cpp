// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The assets settings name: the project's own, and those of the plugins a host loaded, each with
// the plugin's id. A plugin the host did not load names nothing here, as its settings are bytes no
// type reads.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;
import foundation.settings; // the settings attributes (assetType)
import foundation.runtime;
import engine.project;

using namespace foundation::core;
namespace runtime = foundation::runtime;

namespace settingassets
{
    // The fixture plugin's settings: one asset, a list of them, and a value that is no asset.
    class LampSettings final : public ISerializable
    {
        RTTI_OBJECT(LampSettings, ISerializable)
    public:
        Guid bulbId;
        Array<Guid> shadeIds;
        u32 brightness = 3;

        void Serialize(ISerializer& ar) override
        {
            foundation::core::Serialize(ar, "bulbId", bulbId);
            foundation::core::Serialize(ar, "shadeIds", shadeIds);
            foundation::core::Serialize(ar, "brightness", brightness);
        }
    };

    REFLECT_MEMBERS(LampSettings, "rtti::settingassets")
    {
        builder.DataVersion(1);
        builder.Property<&LampSettings::bulbId>("bulbId")
            .PropAttribute(foundation::settings::kSettingAssetTypeAttribute, String(u8"BulbAsset"));
        builder.Property<&LampSettings::shadeIds>("shadeIds")
            .PropAttribute(foundation::settings::kSettingAssetTypeAttribute, String(u8"ShadeAsset"));
        builder.Property<&LampSettings::brightness>("brightness");
    }
}

namespace
{
    constexpr char8_t kLamp[] = u8"lamp";
    settingassets::LampSettings* g_lampSettings = nullptr;

    void LoadLamp(runtime::PluginContext& context) { g_lampSettings = context.Settings<settingassets::LampSettings>(); }
    void UnloadLamp(runtime::PluginContext&) { g_lampSettings = nullptr; }
    const runtime::PluginPart* LampEngine()
    {
        static constexpr runtime::PluginPart part{kLamp, runtime::PluginPartKind::Engine, &LoadLamp, &UnloadLamp};
        return &part;
    }

    [[nodiscard]] Array<byte> LampManifest()
    {
        runtime::PluginManifest manifest;
        manifest.id = String(kLamp);
        manifest.name = String(u8"Lamp");
        manifest.version = String(u8"1.0.0");
        manifest.engineVersion = String(engine::project::kEngineVersionString);
        manifest.parts.PushBack(runtime::PluginManifestPart{String(u8"Engine")});
        manifest.platforms.PushBack(runtime::PluginPlatform{String(GetHostPlatformName())});
        MemoryStream buffer;
        REQUIRE(runtime::WritePluginManifest(manifest, buffer).IsOk());
        Array<byte> bytes;
        for (byte b : buffer.Bytes())
        {
            bytes.PushBack(b);
        }
        bytes.PushBack(byte{0});
        return bytes;
    }

    struct Named
    {
        String plugin;
        String setting;
        Guid id;
    };
}

TEST_CASE("project: the assets the project's settings name, unset ones skipped")
{
    engine::project::ProjectSettings settings;
    const Guid scene{0x21, 0x22};
    const Guid font{0x23, 0x24};
    settings.defaultSceneId = scene;
    settings.uiFontIds.PushBack(font);
    settings.uiFontIds.PushBack(Guid{}); // nil: skipped

    Array<Guid> named;
    engine::project::ForEachSettingAsset(settings, [&named](const PropertyInfo&, const Guid& id) { named.PushBack(id); });
    REQUIRE(named.Size() == 2);
    CHECK(named[0] == scene);
    CHECK(named[1] == font);
}

TEST_CASE("project: the assets a loaded plugin's settings name, each with its plugin's id")
{
    runtime::SubsystemManager subsystems(DefaultAllocator());
    runtime::PluginHost host(DefaultAllocator(), subsystems, runtime::HostRole::Mcp,
                             engine::project::kEngineVersionString);
    const Array<byte> manifest = LampManifest();
    const runtime::PluginPartEntryFn parts[] = {&LampEngine};
    const runtime::LinkedPlugin linked[] = {{reinterpret_cast<const char8_t*>(manifest.Data()), parts, 1}};
    REQUIRE(host.AddLinked(Span<const runtime::LinkedPlugin>(linked, 1)).IsOk());

    const auto walk = [&host]()
    {
        Array<Named> named;
        engine::project::ForEachPluginSettingAsset(
            host, [&named](StringView plugin, const PropertyInfo& property, const Guid& id)
            { named.PushBack(Named{String(plugin), String(StringView(reinterpret_cast<const utf8char*>(property.name))), id}); });
        return named;
    };

    // Not loaded: nothing.
    CHECK(walk().IsEmpty());

    // Loaded, with an asset and a list of two beside a nil entry; the value that is no asset is not named.
    Array<runtime::EnabledPlugin> enabled;
    runtime::EnabledPlugin lamp;
    lamp.id = String(kLamp);
    lamp.platforms.PushBack(String(GetHostPlatformName()));
    enabled.PushBack(Move(lamp));
    (void)host.Load(Span<const runtime::EnabledPlugin>(enabled.Data(), enabled.Size()));
    REQUIRE(g_lampSettings != nullptr);
    const Guid bulb{0x31, 0x32};
    const Guid shadeA{0x33, 0x34};
    const Guid shadeB{0x35, 0x36};
    g_lampSettings->bulbId = bulb;
    g_lampSettings->shadeIds.PushBack(shadeA);
    g_lampSettings->shadeIds.PushBack(Guid{});
    g_lampSettings->shadeIds.PushBack(shadeB);

    const Array<Named> named = walk();
    REQUIRE(named.Size() == 3);
    CHECK(named[0].plugin == String(kLamp));
    CHECK(named[0].setting == String(u8"bulbId"));
    CHECK(named[0].id == bulb);
    CHECK(named[1].setting == String(u8"shadeIds"));
    CHECK(named[1].id == shadeA);
    CHECK(named[2].setting == String(u8"shadeIds"));
    CHECK(named[2].id == shadeB);

    host.Unload();
    CHECK(walk().IsEmpty());
}
