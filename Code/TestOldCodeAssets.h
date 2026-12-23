// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A project made when code was assets kept an envelope per script, C# project and native class. The
// types that wrote them are gone, so a test writes one as they wrote it, as text, into the project's
// Content/ before the project opens (the content database finds it then; its type is unknown to this
// build, which only the migration reads past).
#pragma once

#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;

namespace oldcode
{
    using namespace foundation::core;

    /// Writes an old code asset's envelope under `projectDir`/Content, with the id `id`, in the group
    /// `group` ("Scripts"; empty: the root), named `name`, of type `typeName` (ScriptClassAsset,
    /// ScriptAssemblyAsset or NativeBehaviorAsset), naming its file `fileName` as a path in the
    /// sources ("Code/Scripts/Coin.luau"), its `language`, and `className`: a C# class's full name
    /// (from data version 3) or a native class's name.
    inline void WriteOldCodeAsset(StringView projectDir, const Guid& id, StringView group, StringView name, StringView typeName,
                                  StringView fileName, StringView language, StringView className = {}, u32 version = 3)
    {
        String payload = Format(u8"\t\t<string name=\"fileName\">{}</string>\n", fileName);
        if (!language.IsEmpty())
            payload.Append(Format(u8"\t\t<string name=\"language\">{}</string>\n", language).AsView());
        if (!className.IsEmpty())
            payload.Append(Format(u8"\t\t<string name=\"className\">{}</string>\n", className).AsView());
        const String text = Format(u8"<root>\n"
                                   u8"\t<string name=\"guid\">{}</string>\n"
                                   u8"\t<string name=\"typeNamespace\">rtti::pipeline::script</string>\n"
                                   u8"\t<string name=\"typeName\">{}</string>\n"
                                   u8"\t<array name=\"dataVersions\" count=\"1\">\n"
                                   u8"\t\t<u64 name=\"type\">1</u64>\n"
                                   u8"\t\t<u32 name=\"version\">{}</u32>\n"
                                   u8"\t</array>\n"
                                   u8"\t<object name=\"payload\">\n"
                                   u8"{}"
                                   u8"\t</object>\n"
                                   u8"</root>\n",
                                   id, typeName, version, payload.AsView());
        const String content = PathJoin(projectDir, u8"Content");
        const String folder = group.IsEmpty() ? content : PathJoin(content.AsView(), group);
        REQUIRE(CreateDirectories(folder.AsView()));
        const String file = PathJoin(folder.AsView(), Format(u8"{}.xasset", name).AsView());
        REQUIRE(WriteFile(file.AsView(), Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size())).IsOk());
    }
}
