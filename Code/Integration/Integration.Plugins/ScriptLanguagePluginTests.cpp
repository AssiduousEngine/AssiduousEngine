// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Integration.Plugins: a script language's plugin brings its cook, which checks and cooks its
// scripts and seeds a new one from its starter. A language a project enables registers its cook as
// it loads and takes it back as it unloads.

#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;
import foundation.runtime;
import pipeline.core;
import pipeline.importer;
import script.pipeline;
import engine.project;

using namespace foundation::core;

#if defined(HAS_PLUGIN_ANGELSCRIPT) // the plugin this suite links as an editor does
TEST_CASE("plugins: a language plugin registers its cook as it loads and takes it back as it unloads")
{
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    pipeline::ImporterRegistry importers{DefaultAllocator()};
    pipeline::AssetCreatorRegistry creators{DefaultAllocator()};
    pipeline::PipelinePluginServices services(DefaultAllocator(), pipeline::PipelineRegistries{&builders, &importers, &creators});
    {
        foundation::runtime::SubsystemManager subsystems(DefaultAllocator());
        foundation::runtime::PluginHost host(DefaultAllocator(), subsystems, foundation::runtime::HostRole::Editor,
                                             engine::project::kEngineVersionString);
        REQUIRE(services.Attach(host));
        REQUIRE(host.AddLinked(foundation::runtime::LinkedPluginList()).IsOk());
        foundation::runtime::EnabledPlugin entry;
        entry.id = String(u8"angelscript");
        REQUIRE(host.Load(Span<const foundation::runtime::EnabledPlugin>(&entry, 1)).loaded.Size() == 1u);
        CHECK(pipeline::ScriptLanguageCookRegistry::Get().FindByLanguage(u8"angelscript") != nullptr);
        host.Unload();
        CHECK(pipeline::ScriptLanguageCookRegistry::Get().FindByLanguage(u8"angelscript") == nullptr);
    }
    CHECK(creators.Count() == 0u); // code is no asset: a language adds no File > New entries
}
#endif
