// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The official plugin packages' data files: each package's Data/ is laid over the engine's data
// root, and a path two of them hold, or one of them and the data root, is refused when it is laid.
// This keeps the tree free of such clashes, so no host ever meets one.

#include <doctest/doctest.h>

#include <string>

#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;
import foundation.runtime;
import engine.defaultapp;

using namespace foundation::core;

namespace
{
    [[nodiscard]] std::string Text(StringView text) { return std::string(reinterpret_cast<const char*>(text.Data()), text.Size()); }

    // The checkout's official packages, `Code/Plugins/<Name>`, beside the data root it found.
    [[nodiscard]] Array<String> OfficialPackages(StringView dataRoot)
    {
        const String plugins = PathJoin(PathParent(dataRoot), u8"Code/Plugins");
        Array<String> names;
        (void)ListDirectory(
            plugins.AsView(),
            [](void* context, StringView name, bool isDirectory)
            {
                if (isDirectory)
                    static_cast<Array<String>*>(context)->PushBack(String(name));
            },
            &names);
        Array<String> packages;
        for (const String& name : names)
            packages.PushBack(PathJoin(plugins.AsView(), name.AsView()));
        return packages;
    }
}

TEST_CASE("plugin data: the official packages' Data/ holds no path the data root or another package holds")
{
    const String dataRoot = foundation::vfs::FindDataRoot();
    REQUIRE_FALSE(dataRoot.IsEmpty());
    foundation::vfs::LayeredFileSystem data(MakeUnique<foundation::vfs::NativeFileSystem>(DefaultAllocator(), dataRoot.AsView(), DefaultAllocator()),
                                            u8"the data root", DefaultAllocator());
    const Array<String> packages = OfficialPackages(dataRoot.AsView());
    REQUIRE_FALSE(packages.IsEmpty());
    for (const String& package : packages)
    {
        const String folder = PathJoin(package.AsView(), u8"Data");
        if (!DirectoryExists(folder.AsView()))
            continue;
        String refusal;
        const Status laid =
            data.AddLayer(PathFilename(package.AsView()), MakeUnique<foundation::vfs::NativeFileSystem>(DefaultAllocator(), folder.AsView(), DefaultAllocator()),
                          &refusal);
        INFO(Text(refusal.AsView()));
        CHECK(laid.IsOk());
    }
}

TEST_CASE("plugin data: a host lays the Data/ of each plugin the build lists beside it")
{
    const String dataRoot = foundation::vfs::FindDataRoot();
    REQUIRE_FALSE(dataRoot.IsEmpty());
    foundation::vfs::LayeredFileSystem data(MakeUnique<foundation::vfs::NativeFileSystem>(DefaultAllocator(), dataRoot.AsView(), DefaultAllocator()),
                                            u8"the data root", DefaultAllocator());
    engine::runtime::LayOwnPluginData(data, dataRoot.AsView());
    // The dialogue plugin's page markup is in its package, read at the path it had under the data root.
    CHECK_FALSE(FileExists(PathJoin(dataRoot.AsView(), u8"Editor/Dialogue/CastPage.xml").AsView()));
    CHECK(data.Exists(u8"Editor/Dialogue/CastPage.xml"));
    for (const foundation::runtime::LinkedPluginFolder& plugin : foundation::runtime::ReadOwnPluginFolders())
    {
        INFO(Text(plugin.id.AsView()));
        CHECK(data.HasLayer(plugin.id.AsView()) == DirectoryExists(PathJoin(plugin.packageDir.AsView(), u8"Data").AsView()));
    }
}
