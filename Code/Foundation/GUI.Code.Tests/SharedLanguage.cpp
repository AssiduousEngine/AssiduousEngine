// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The shared code language definitions the editor reads (Editor/Code/<id>.xml): the engine's under
// the data root, a script language's in its plugin's package. GUI_CODE_LANGUAGES lists those
// folders, separated by '*', and a definition is read from the first that has it.

#include "Core/Prelude.h"

import foundation.core;
import foundation.xml;
import foundation.xml.serialization;
import foundation.gui;
import foundation.gui.code;

namespace core = foundation::core;
namespace xml = foundation::xml;

bool LoadSharedLanguage(const char* id, foundation::gui::CodeLanguage& out)
{
    const core::StringView folders(reinterpret_cast<const char8_t*>(GUI_CODE_LANGUAGES));
    const core::StringView name(reinterpret_cast<const char8_t*>(id));
    core::usize start = 0;
    for (core::usize i = 0; i <= folders.Size(); ++i)
    {
        if (i < folders.Size() && folders[i] != u8'*')
            continue;
        const core::String path = core::Format(u8"{}/{}.xml", folders.SubStr(start, i - start), name);
        start = i + 1;
        const core::Result<core::Array<core::byte>> bytes = core::ReadFile(path.AsView());
        if (!bytes.HasValue())
            continue;
        xml::XmlDocument doc(core::DefaultAllocator());
        if (doc.Parse(core::StringView(reinterpret_cast<const char8_t*>(bytes.Value().Data()), bytes.Value().Size())) != xml::XmlResult::Ok)
            return false;
        xml::XmlSerializer reader(doc);
        Serialize(reader, out);
        return reader.IsOk() && !out.Contexts.IsEmpty();
    }
    return false;
}
