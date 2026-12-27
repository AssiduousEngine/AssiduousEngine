// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Engine.Composition.Tests - the composition root.
//
// One list of domains, each declared once in its own library; every facet answered from it.
// What this suite guards: every domain is present (the module counts), the scene facet still
// resolves the managers headless consumers have lost in the past, the resource facet describes
// every factory and registers every cooked type, the factory set honours the declared services,
// and the facade surface installs exactly the domain facades.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
import foundation.core;
import foundation.scene;
import foundation.resource;
import foundation.rhi;            // TypeOf<rhi::Device>: the texture factory's declared service
import foundation.shaders.system; // TypeOf<ShaderSystem>: the shader factory's declared service
import foundation.script.facades;
import foundation.net.replication;
import engine.composition;
import engine.render;
import engine.animation;
import engine.behavior;
import engine.spline;
import foundation.scene.resource;
using namespace foundation::core;
namespace scene = foundation::scene;
namespace resource = foundation::resource;

namespace
{
    // The GUI domain, there when the GUI is built: one domain, one resource module of its own
    // beside its vector images and fonts, two factories.
    constexpr usize kGuiDomains = 1;
    constexpr usize kGuiResourceModules = 1;
    constexpr usize kGuiFactories = 2;
}

TEST_CASE("engine.composition: the one list covers every domain, and the scene facet every manager")
{
    const engine::EngineComposition& composition = engine::FullComposition();
    // Seven scene domains, input, the run's facade library and the heightfield's resource, and the
    // GUI's when the GUI is built. Particles, terrain, navigation, physics and audio come from
    // plugins since they left the engine.
    CHECK(composition.Modules().Size() == 10u + kGuiDomains);
    CHECK(composition.Scene().ModuleCount() == 7u + kGuiDomains);
    CHECK(&engine::FullSceneComposition() == &composition.Scene());

    scene::Scene scratch(DefaultAllocator());
    engine::AddAllSceneManagers(scratch);
    CHECK(scratch.HasSystem<engine::animation::PropertyAnimatorComponentManager>());
    CHECK(scratch.HasSystem<engine::render::PostProcessSystem>());
    CHECK(scratch.HasSystem<engine::behavior::BehaviorComponentManager>());
    CHECK(scratch.HasSystem<foundation::net::NetworkComponentManager>());
    CHECK(scratch.HasSystem<engine::spline::SplineComponentManager>());
    CHECK(scratch.HasSystem<scene::PrefabSpawnSystem>());
    CHECK_FALSE(scratch.GetSystem<scene::PrefabSpawnSystem>()->HasSource()); // until a host points it
    CHECK(scratch.FindManagerBySerializationId(u8"net.Network") != nullptr);
    CHECK(scratch.FindManagerBySerializationId(u8"no.such.component") == nullptr);

    // Every module has a distinct id; a domain with no scene content is still listed.
    bool sawInput = false;
    bool sawHeightfield = false;
    for (const engine::DomainModule* module : composition.Modules())
    {
        usize same = 0;
        for (const engine::DomainModule* other : composition.Modules())
        {
            same += other->id == module->id ? 1u : 0u;
        }
        CHECK(same == 1u);
        if (module->id == u8"input")
        {
            sawInput = true;
            CHECK_FALSE(module->HasScene());
            CHECK(module->registerScriptFacade != nullptr);
            CHECK(module->resources.Size() == 1u);
        }
        if (module->id == u8"heightfield")
        {
            // Terrain draws it, navigation bakes it and a physics collider names it: it loads with
            // none of their plugins enabled. Compared by id, as the composition tells modules apart.
            sawHeightfield = true;
            CHECK_FALSE(module->HasScene());
            REQUIRE(module->resources.Size() == 1u);
            CHECK(module->resources[0]->id == StringView(u8"heightfield"));
        }
    }
    CHECK(sawInput);
    CHECK(sawHeightfield);
}

TEST_CASE("engine.composition: reflection registration is callable and idempotent")
{
    engine::RegisterAllSceneComponentReflection();
    engine::RegisterAllSceneComponentReflection();
    CHECK(true);
}

TEST_CASE("engine.composition: the resource facet - every domain's resource modules once, every "
          "factory described, every cooked type registered")
{
    const engine::EngineComposition& composition = engine::FullComposition();
    // The resource libraries, the scene documents, the render profiles and the sprite atlases
    // (particles', terrain's, navigation's and physics' are their plugins').
    CHECK(composition.ResourceModules().Size() == 17u + kGuiResourceModules);
    for (const resource::ResourceModule* module : composition.ResourceModules())
    {
        usize same = 0;
        for (const resource::ResourceModule* other : composition.ResourceModules())
        {
            same += other->id == module->id ? 1u : 0u;
        }
        CHECK(same == 1u);
    }
    // 23 = the standard headless set (12), the texture factory, the image and shader factories,
    // the two render profiles and the quality level, the vector image, the scene's prefabs, the
    // script project assembly and the sprite atlas, plus the GUI's documents and sheets when the GUI is built. The
    // particle effect's is the particles plugin's; the terrain's, splatmap's and vegetation mask's
    // the terrain plugin's; the navigation zone's the navigation plugin's; the collision shape's and
    // physical material's the physics plugin's; the clip's, cue's and bus layout's the audio
    // plugin's.
    CHECK(composition.FactoryDescriptionCount() == 23u + kGuiFactories);

    engine::RegisterAllResourceTypes();
    usize described = 0;
    composition.ForEachFactoryDescription(
        [&](const resource::ResourceModule&, const resource::ResourceFactoryDesc& desc)
        {
            ++described;
            REQUIRE(desc.product != nullptr);
            REQUIRE(desc.cooked != nullptr);
            REQUIRE(desc.create != nullptr);
            CHECK(desc.product() != nullptr);
            REQUIRE(desc.cooked() != nullptr);
            // The cooked form is what a factory reads by type name: registered after the facet ran.
            CHECK(GlobalSerializableRegistry().Contains(desc.cooked()->id));
        });
    CHECK(described == composition.FactoryDescriptionCount());
}

TEST_CASE("engine.composition: a headless host creates every factory but the two that declare a "
          "service, and the set names the services")
{
    const engine::EngineComposition& composition = engine::FullComposition();
    resource::ResourceFactorySet set;
    resource::NoResourceServices none;
    composition.CreateFactories(set, DefaultAllocator(), none);
    CHECK(set.Count() == 21u + kGuiFactories);
    REQUIRE(set.Skipped().Size() == 2u);
    bool wantsDevice = false;
    bool wantsShaders = false;
    for (const resource::ResourceFactoryDesc* skipped : set.Skipped())
    {
        REQUIRE(skipped->service != nullptr);
        wantsDevice = wantsDevice || skipped->service() == &TypeOf<foundation::rhi::Device>();
        wantsShaders = wantsShaders || skipped->service() == &TypeOf<foundation::shaders::ShaderSystem>();
    }
    CHECK(wantsDevice);
    CHECK(wantsShaders);
    // Every created factory agrees with its description.
    set.ForEach(
        [&](const resource::IResourceFactory& factory)
        {
            bool described = false;
            composition.ForEachFactoryDescription(
                [&](const resource::ResourceModule&, const resource::ResourceFactoryDesc& desc)
                {
                    if (desc.product() == factory.ProductType())
                    {
                        described = true;
                        CHECK(desc.cooked() == factory.CookedType());
                    }
                });
            CHECK(described);
        });
    // Idempotent: a second headless pass adds nothing.
    composition.CreateFactories(set, DefaultAllocator(), none);
    CHECK(set.Count() == 21u + kGuiFactories);
}

TEST_CASE("engine.composition: RegisterAllScriptFacades installs exactly the domain facades, "
          "and is idempotent")
{
    engine::RegisterAllScriptFacades();
    const usize first = foundation::script::ExtraFacadeNames().Size();
    CHECK(first == engine::kSubsystemFacadeNameCount);
    engine::RegisterAllScriptFacades();
    CHECK(foundation::script::ExtraFacadeNames().Size() == first);
}

namespace
{
    struct PluginFacade
    {
    };
}

TEST_CASE("engine.composition: a facade name and a script root a plugin added are taken back as it unloads")
{
    const TypeInfo* type = &TypeOf<PluginFacade>();
    const usize names = foundation::script::ExtraFacadeNames().Size();
    const usize roots = foundation::script::ExtraScriptRootTypes().Size();
    foundation::script::RegisterExtraFacadeName(u8"PluginFacade");
    foundation::script::RegisterExtraScriptRootType(type);
    CHECK(foundation::script::ExtraFacadeNames().Size() == names + 1u);
    CHECK(foundation::script::ExtraScriptRootTypes().Size() == roots + 1u);
    foundation::script::RemoveExtraFacadeName(u8"PluginFacade");
    foundation::script::RemoveExtraScriptRootType(type);
    CHECK(foundation::script::ExtraFacadeNames().Size() == names);
    CHECK(foundation::script::ExtraScriptRootTypes().Size() == roots);
    for (const StringView name : foundation::script::ExtraFacadeNames())
    {
        CHECK(name != StringView(u8"PluginFacade"));
    }
    foundation::script::RemoveExtraFacadeName(u8"PluginFacade"); // nothing to take: nothing happens
    CHECK(foundation::script::ExtraFacadeNames().Size() == names);
}

namespace
{
    int g_pluginTypesRegistered = 0;
    int g_pluginFacadesRegistered = 0;
    void RegisterPluginTypes() { ++g_pluginTypesRegistered; }
    void RegisterPluginFacade() { ++g_pluginFacadesRegistered; }
    void InstallPluginScene(scene::Scene&) {}

    const resource::ResourceModule kPluginResources{u8"plugin_probe", &RegisterPluginTypes, nullptr, 0};
    const resource::ResourceModule* const kPluginResourceList[] = {&kPluginResources};
    const engine::DomainModule kPluginDomain{
        .id = u8"plugin_probe",
        .registerScriptFacade = &RegisterPluginFacade,
        .resources = Span<const resource::ResourceModule* const>{kPluginResourceList, 1}};
    const engine::DomainModule kPluginSceneDomain{.id = u8"plugin_scene", .installScene = &InstallPluginScene};
}

TEST_CASE("engine.composition: a plugin's domain joins the full composition in place, registers at once, and leaves on removal")
{
    const engine::EngineComposition& composition = engine::FullComposition();
    const usize modules = composition.Modules().Size();
    const usize resources = composition.ResourceModules().Size();
    g_pluginTypesRegistered = 0;
    g_pluginFacadesRegistered = 0;

    const u64 token = engine::AddPluginDomain(kPluginDomain);
    REQUIRE(token != 0u);
    CHECK(&engine::FullComposition() == &composition); // the same object, rebuilt in place
    CHECK(composition.Modules().Size() == modules + 1u);
    CHECK(composition.ResourceModules().Size() == resources + 1u);
    CHECK(composition.Modules()[modules] == &kPluginDomain); // after the engine's own
    CHECK(g_pluginTypesRegistered == 1);
    CHECK(g_pluginFacadesRegistered == 1);
    engine::RegisterAllScriptFacades(); // later startup registration reaches it too
    CHECK(g_pluginFacadesRegistered == 2);

    engine::RemovePluginDomain(token);
    CHECK(composition.Modules().Size() == modules);
    CHECK(composition.ResourceModules().Size() == resources);
}

TEST_CASE("engine.composition: a plugin domain with a scene installer is refused")
{
    // A plugin's scene managers reach live scenes through SceneModuleContributions instead.
    const usize modules = engine::FullComposition().Modules().Size();
    CHECK(engine::AddPluginDomain(kPluginSceneDomain) == 0u);
    CHECK(engine::FullComposition().Modules().Size() == modules);
}
