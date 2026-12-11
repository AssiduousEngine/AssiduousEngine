// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The runtime's factory set is the engine composition's: attaching a manager registers every
// factory the composition describes and this host's services allow. A factory no host registers
// fails its binds silently in every runtime, and the editor's dev-tree fallbacks can hide that
// until a dist export (as with FontFactory and its TTF fallback). The pins below keep that class
// of failure loud; the count is the composition's, so a factory a domain declares cannot be left
// behind. A plugin's factories follow its domain: one that loads after the manager exists (as every
// player's do) has them as it loads, and one that unloads takes them, and what they made, with it.

#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;
import foundation.runtime;
import foundation.runtime.client;
import foundation.resource;
import foundation.content;
import foundation.shell;
import foundation.graphics;
import foundation.vfs;
import foundation.xml.serialization;
import foundation.fonts.resource;
import foundation.texture.resource;
import foundation.heightfield;          // Heightfield product type (terrain factory pins)
import engine.defaultapp;
import engine.composition; // FullComposition: the set the runtime composes from
import engine.domain;      // DomainModule: the probe plugin's
import engine.gui; // the engine GUI every game has with the GUI built

using namespace foundation::core;
namespace runtime = foundation::runtime;

namespace
{
    // Headless host stub: no shell, no graphics, no windows, the shape a CLI or test process
    // presents. Null Graphics() also exercises the texture-factory device gating.
    class StubHost final : public runtime::IApplicationHost
    {
    public:
        runtime::SubsystemManager& Subsystems() noexcept override { return m_context; }
        foundation::shell::IShell* Shell() noexcept override { return nullptr; }
        foundation::graphics::GraphicsDevice* Graphics() noexcept override { return nullptr; }
        foundation::core::TaskPool& Tasks() noexcept override
        {
            static foundation::core::TaskPool tasks(foundation::core::DefaultAllocator(), 0u); // runs what it is given when pumped
            return tasks;
        }
        foundation::graphics::RenderWindow* MainRenderWindow() noexcept override
        {
            return nullptr;
        }
        foundation::graphics::RenderWindow*
        OpenWindow(const foundation::shell::WindowSettings&,
                   const foundation::graphics::RenderWindowDesc&) override
        {
            return nullptr;
        }
        void CloseWindow(foundation::graphics::RenderWindow*) override {}
        void RequestExit(int) override {}

    private:
        runtime::SubsystemManager m_context{DefaultAllocator()};
    };
}

TEST_CASE("defaultapp: attaching a manager registers the composition's headless factory set, with "
          "the font and heightfield pins")
{
    foundation::vfs::NativeFileSystem mount(u8"scratch_defaultapp_factories", foundation::core::DefaultAllocator());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(),
                                            u8".xasset");
    foundation::resource::ResourceManager resources(foundation::core::DefaultAllocator(), db, nullptr);
    StubHost host;

    engine::runtime::DefaultApplication app;
    app.AttachResourceManager(&resources, host);

    // The runtime's set is the composition's headless set: what a host with no device and no
    // shader system can create. A factory a domain declares is in both by construction.
    foundation::resource::ResourceFactorySet headless;
    foundation::resource::NoResourceServices none;
    engine::FullComposition().CreateFactories(headless, foundation::core::DefaultAllocator(), none);
    CHECK(resources.FactoryCount() == headless.Count());
    CHECK(resources.FactoryCount() == engine::FullComposition().FactoryDescriptionCount() - 2u);
    headless.ForEach([&](const foundation::resource::IResourceFactory& factory)
                     { CHECK(resources.HasFactory(factory.ProductType()->id)); });

    // The cooked default-UI font product must be constructible in every runtime host: a dist
    // player has no dev-tree TTF fallback.
    CHECK(resources.HasFactory(foundation::fonts::Font::StaticType().id));

    // The heightfield a collider or a terrain names is the engine's (physics registers it); the
    // terrain's own resources come with the terrain plugin.
    CHECK(resources.HasFactory(foundation::heightfield::Heightfield::StaticType().id));

    // Device gating: no GraphicsDevice on the host means no texture factory.
    CHECK(!resources.HasFactory(foundation::texture::Texture::StaticType().id));
}

TEST_CASE("defaultapp: with the GUI built every game has the engine GUI, and it resolves guids through the game's resource manager")
{
    foundation::vfs::NativeFileSystem mount(u8"scratch_defaultapp_gui", foundation::core::DefaultAllocator());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(),
                                            u8".xasset");
    foundation::resource::ResourceManager resources(foundation::core::DefaultAllocator(), db, nullptr);
    StubHost host;
    engine::runtime::DefaultApplication app;
    app.Configure(host);
    REQUIRE(app.GUI() != nullptr);
    CHECK(host.Subsystems().GetSubsystem<engine::gui::GuiSubsystem>() == app.GUI());
    app.AttachResourceManager(&resources, host);
    CHECK(app.GUI()->Resources().GetResourceManager() == &resources);
    app.AttachResourceManager(nullptr, host);
    CHECK(app.GUI()->Resources().GetResourceManager() == nullptr);
}

namespace
{
    // The probe plugin's resource: a product its factory builds from any record, counted as it goes.
    class ProbeRecord final : public foundation::core::ISerializable
    {
        RTTI_OBJECT(ProbeRecord, foundation::core::ISerializable)
    public:
        void Serialize(foundation::core::ISerializer&) override {}
    };
    class ProbeProduct final : public foundation::core::Object
    {
        RTTI_OBJECT(ProbeProduct, foundation::core::Object)
    public:
        static inline int destroyed = 0;
        ~ProbeProduct() override { ++destroyed; }
    };
    class ProbeFactory final : public foundation::resource::IResourceFactory
    {
    public:
        explicit ProbeFactory(IAllocator&) noexcept {}
        [[nodiscard]] const TypeInfo* ProductType() const override { return &ProbeProduct::StaticType(); }
        [[nodiscard]] const TypeInfo* CookedType() const override { return &ProbeRecord::StaticType(); }
        [[nodiscard]] RefPtr<Object> Create(foundation::resource::ResourceManager&,
                                            foundation::content::Instance&) override
        {
            return MakeRef<ProbeProduct>(DefaultAllocator());
        }
    };
    RTTI_DEFINE_OBJECT(ProbeRecord, "rtti::defaultapp::test")
    RTTI_DEFINE_OBJECT(ProbeProduct, "rtti::defaultapp::test")

    void RegisterProbeTypes()
    {
        GlobalTypeRegistry().Register(ProbeRecord::StaticType());
        RegisterSerializable<ProbeRecord>();
        GlobalTypeRegistry().Register(ProbeProduct::StaticType());
    }
    inline constexpr foundation::resource::ResourceFactoryDesc kProbeFactories[] = {
        foundation::resource::FactoryWithAllocator<ProbeProduct, ProbeRecord, ProbeFactory>(),
    };
    inline constexpr foundation::resource::ResourceModule kProbeResources{u8"factories_probe", &RegisterProbeTypes,
                                                                          kProbeFactories, 1};
    const foundation::resource::ResourceModule* const kProbeResourceList[] = {&kProbeResources};
    const engine::DomainModule kProbeDomain{
        .id = u8"factories_probe",
        .resources = Span<const foundation::resource::ResourceModule* const>{kProbeResourceList, 1}};

    void LoadFactoriesProbe(runtime::PluginContext& context)
    {
        engine::EnginePluginServices* services = context.Find<engine::EnginePluginServices>();
        REQUIRE(services != nullptr);
        CHECK(services->AddDomain(kProbeDomain));
    }
    constexpr char8_t kFactoriesProbeId[] = u8"factories_probe";
    const runtime::PluginPart* FactoriesProbeEngine()
    {
        static constexpr runtime::PluginPart part{kFactoriesProbeId, runtime::PluginPartKind::Engine,
                                                  &LoadFactoriesProbe, nullptr};
        return &part;
    }

    [[nodiscard]] Array<byte> FactoriesProbeManifest()
    {
        runtime::PluginManifest manifest;
        manifest.id = String(kFactoriesProbeId);
        manifest.version = String(u8"0.1.0");
        manifest.engineVersion = String(u8"0.1");
        manifest.parts.PushBack(runtime::PluginManifestPart{String(u8"Engine")});
        manifest.platforms.PushBack(runtime::PluginPlatform{String(GetHostPlatformName())});
        MemoryStream xml;
        REQUIRE(runtime::WritePluginManifest(manifest, xml).IsOk());
        Array<byte> text;
        for (byte b : xml.Bytes())
        {
            text.PushBack(b);
        }
        text.PushBack(byte{0});
        return text;
    }

    // Loads the probe plugin into a fresh plugin host of `app`'s.
    void LoadFactoriesProbe(engine::runtime::DefaultApplication& app, const Array<byte>& manifest, StringView packagePath = {})
    {
        runtime::PluginHost* plugins = app.CreatePluginHost(runtime::HostRole::Player);
        REQUIRE(plugins != nullptr);
        static const runtime::PluginPartEntryFn parts[] = {&FactoriesProbeEngine};
        const runtime::LinkedPlugin linked[] = {{reinterpret_cast<const char8_t*>(manifest.Data()), parts, 1}};
        REQUIRE(plugins->AddLinked(Span<const runtime::LinkedPlugin>(linked, 1)).IsOk());
        runtime::EnabledPlugin probe;
        probe.id = String(kFactoriesProbeId);
        probe.path = String(packagePath);
        REQUIRE(plugins->Load(Span<const runtime::EnabledPlugin>(&probe, 1)).loaded.Size() == 1u);
    }
}

// The player makes its manager and factories at startup and loads the project's plugins after, so a
// plugin's factories that came only with the startup set were never there: its resources failed to
// bind in every exported game (a navigation zone's navmesh, a particle effect).
TEST_CASE("defaultapp: a plugin loaded after the manager exists brings its factories; unloading takes them and what they made")
{
    foundation::vfs::NativeFileSystem mount(u8"scratch_defaultapp_plugin_factories", foundation::core::DefaultAllocator());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(),
                                            u8".xasset");
    foundation::resource::ResourceManager resources(foundation::core::DefaultAllocator(), db, nullptr);
    StubHost host;
    engine::runtime::DefaultApplication app;
    app.Configure(host);
    app.AttachResourceManager(&resources, host);
    const usize engineFactories = resources.FactoryCount();
    CHECK_FALSE(resources.HasFactory(ProbeProduct::StaticType().id));

    const Array<byte> manifest = FactoriesProbeManifest();
    LoadFactoriesProbe(app, manifest);
    REQUIRE(resources.HasFactory(ProbeProduct::StaticType().id));
    CHECK(resources.FactoryCount() == engineFactories + 1u);

    foundation::content::Instance* record = db.RootGroup()->CreateInstance(u8"probe", ProbeRecord::StaticType());
    REQUIRE(record != nullptr);
    ProbeRecord written;
    REQUIRE(record->WriteObject(written).IsOk());
    foundation::resource::Proxy<ProbeProduct> product = resources.Bind<ProbeProduct>(record->Id());
    REQUIRE(product);

    // Unloading the plugin takes its factory out before its code could go, and the product with it.
    const int destroyedBefore = ProbeProduct::destroyed;
    app.DestroyPluginHost();
    CHECK_FALSE(resources.HasFactory(ProbeProduct::StaticType().id));
    CHECK(resources.FactoryCount() == engineFactories);
    CHECK_FALSE(product);
    CHECK(ProbeProduct::destroyed == destroyedBefore + 1);

    // Loaded again (the editor's Reload Project Plugins): the factory is back and the product rebuilds.
    LoadFactoriesProbe(app, manifest);
    CHECK(resources.HasFactory(ProbeProduct::StaticType().id));
    CHECK(resources.Bind<ProbeProduct>(record->Id()));
    app.DestroyPluginHost();
    app.AttachResourceManager(nullptr, host);
    (void)db.DeleteInstance(record->Id());
}

// A plugin loaded before there is a manager (the editor loads a project's plugins, then attaches its
// resources) is in the composition by then, and its factories come with the rest.
TEST_CASE("defaultapp: a plugin loaded before the manager is attached has its factories once it is")
{
    foundation::vfs::NativeFileSystem mount(u8"scratch_defaultapp_plugin_factories_early", foundation::core::DefaultAllocator());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(),
                                            u8".xasset");
    foundation::resource::ResourceManager resources(foundation::core::DefaultAllocator(), db, nullptr);
    StubHost host;
    engine::runtime::DefaultApplication app;
    app.Configure(host);
    const Array<byte> manifest = FactoriesProbeManifest();
    LoadFactoriesProbe(app, manifest);
    app.AttachResourceManager(&resources, host);
    CHECK(resources.HasFactory(ProbeProduct::StaticType().id));
    app.DestroyPluginHost();
    CHECK_FALSE(resources.HasFactory(ProbeProduct::StaticType().id));
    app.AttachResourceManager(nullptr, host);
}

// A project's own package carries data files in its Data/, read at the paths they would have under
// the data root: laid over the app's data mount once the plugin loads, and gone with its host.
TEST_CASE("defaultapp: a project package's Data/ is in the data mount while its plugin is loaded")
{
    const StringView project = u8"scratch_defaultapp_plugin_data";
    (void)RemoveDirectoryRecursive(project);
    foundation::vfs::NativeFileSystem disk(project, foundation::core::DefaultAllocator());
    const byte one[] = {byte{1}};
    REQUIRE(disk.Save(u8"Plugins/Probe/Data/Editor/Probe/Page.xml", Span<const byte>(one, 1)).IsOk());

    StubHost host;
    engine::runtime::DefaultApplication app;
    app.Configure(host);
    foundation::vfs::IFileSystem& data = app.DataFileSystem();
    CHECK_FALSE(data.Exists(u8"Editor/Probe/Page.xml"));

    const Array<byte> manifest = FactoriesProbeManifest();
    LoadFactoriesProbe(app, manifest, u8"Plugins/Probe");
    runtime::EnabledPlugin entry;
    entry.id = String(kFactoriesProbeId);
    entry.path = String(u8"Plugins/Probe");
    app.LayProjectPluginData(project, Span<const runtime::EnabledPlugin>(&entry, 1));
    CHECK(data.Exists(u8"Editor/Probe/Page.xml"));
    CHECK(data.Exists(u8".dataroot")); // the data root is still there beneath it

    app.DestroyPluginHost();
    CHECK_FALSE(data.Exists(u8"Editor/Probe/Page.xml"));

    // A package that holds a path the data root holds is not laid at all.
    REQUIRE(disk.Save(u8"Plugins/Probe/Data/.dataroot", Span<const byte>(one, 1)).IsOk());
    LoadFactoriesProbe(app, manifest, u8"Plugins/Probe");
    app.LayProjectPluginData(project, Span<const runtime::EnabledPlugin>(&entry, 1));
    CHECK_FALSE(data.Exists(u8"Editor/Probe/Page.xml"));
    app.DestroyPluginHost();

    (void)RemoveDirectoryRecursive(project);
}

// An editor distribution has no package folders: it keeps the official plugins' data files under
// its data root, Plugins/<id>/Data, and its host lays them over the root as a checkout's are laid
// from the packages.
TEST_CASE("defaultapp: a distribution's plugin data under Data/Plugins/<id>/Data is read at the engine's paths")
{
    const StringView root = u8"scratch_defaultapp_dist_data";
    (void)RemoveDirectoryRecursive(root);
    foundation::vfs::NativeFileSystem disk(root, foundation::core::DefaultAllocator());
    const byte one[] = {byte{1}};
    REQUIRE(disk.Save(u8".dataroot", Span<const byte>(one, 1)).IsOk());
    REQUIRE(disk.Save(u8"Plugins/torch/Data/Editor/Torch/Page.xml", Span<const byte>(one, 1)).IsOk());

    StubHost host;
    engine::runtime::DefaultApplication app;
    app.SetDataRoot(root);
    app.Configure(host);
    CHECK(app.DataFileSystem().Exists(u8"Editor/Torch/Page.xml"));
    CHECK(app.DataFileSystem().Exists(u8"Plugins/torch/Data/Editor/Torch/Page.xml")); // the copy itself stays where it is

    (void)RemoveDirectoryRecursive(root);
}
