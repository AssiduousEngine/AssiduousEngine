// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine.Project tests: where an enabled plugin's content is linked from, and whether it may be
// edited. An official plugin's is its package in a source checkout and the copy under the data root
// in an editor distribution, read-only there; a project package's is its folder, always editable.

#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;
import foundation.runtime;
import engine.project;

using namespace foundation::core;

TEST_CASE("plugin content: an official plugin's in a distribution is read-only, a project package's editable")
{
    const StringView root = u8"scratch_project_plugin_content";
    (void)RemoveDirectoryRecursive(root);
    const String data = PathJoin(root, u8"Data");
    const String project = PathJoin(root, u8"Game");
    REQUIRE(CreateDirectories(PathJoin(data.AsView(), u8"Plugins/torch/Content").AsView()));
    REQUIRE(CreateDirectories(PathJoin(data.AsView(), u8"Plugins/torch/Sources").AsView()));
    REQUIRE(CreateDirectories(PathJoin(data.AsView(), u8"Plugins/plain").AsView())); // no content
    REQUIRE(CreateDirectories(PathJoin(project.AsView(), u8"Plugins/Lamp/Content").AsView()));
    {
        foundation::runtime::PluginManifest manifest;
        manifest.id = String(u8"lamp");
        manifest.version = String(u8"2.1.0");
        MemoryStream xml;
        REQUIRE(foundation::runtime::WritePluginManifest(manifest, xml).IsOk());
        REQUIRE(WriteFile(PathJoin(project.AsView(), u8"Plugins/Lamp/Plugin.xml").AsView(), xml.Bytes()).IsOk());
    }

    engine::project::ProjectSettings settings;
    const StringView ids[] = {u8"torch", u8"plain", u8"lamp"};
    for (const StringView id : ids)
    {
        foundation::runtime::EnabledPlugin entry;
        entry.id = String(id);
        if (id == StringView(u8"lamp"))
            entry.path = String(u8"Plugins/Lamp");
        settings.plugins.PushBack(Move(entry));
    }

    // Without the distribution's marker, the copy is editable (as a checkout's package is).
    Array<engine::project::PluginContentLink> links = engine::project::FindPluginContentLinks(project.AsView(), settings, data.AsView(), DefaultAllocator());
    REQUIRE(links.Size() == 2u);
    CHECK(links[0].id == String(u8"torch"));
    CHECK(links[0].path == String(u8"Plugins/torch"));
    CHECK(links[0].content == PathJoin(data.AsView(), u8"Plugins/torch/Content"));
    CHECK(links[0].sources == PathJoin(data.AsView(), u8"Plugins/torch/Sources"));
    CHECK_FALSE(links[0].readOnly);
    CHECK(links[1].id == String(u8"lamp"));
    CHECK(links[1].content == PathJoin(project.AsView(), u8"Plugins/Lamp/Content"));
    CHECK(links[1].sources.IsEmpty());
    CHECK_FALSE(links[1].readOnly);
    CHECK(links[0].official);
    CHECK_FALSE(links[1].official);
    CHECK(links[1].version == String(u8"2.1.0")); // from the package's manifest; its cook key takes it

    // In a distribution the official plugin's content is read-only; the project's own package stays editable.
    REQUIRE(WriteFile(PathJoin(data.AsView(), foundation::runtime::kDistributionMarker).AsView(), Span<const byte>()).IsOk());
    links = engine::project::FindPluginContentLinks(project.AsView(), settings, data.AsView(), DefaultAllocator());
    REQUIRE(links.Size() == 2u);
    CHECK(links[0].readOnly);
    CHECK_FALSE(links[1].readOnly);

    (void)RemoveDirectoryRecursive(root);
}
