// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::App - :behavior_class_choices, its body. See BehaviorClassChoices.cppm.

module;
#include "Core/Prelude.h"

module editor.app;

import foundation.core;
import foundation.resource;
import foundation.script;
import foundation.script.resource;
import foundation.gui.toolkit;
import pipeline.core; // CodeRecord
import editor.core;
import :behavior_class_choices;

using namespace foundation::core;
namespace gui = foundation::gui;
namespace script = foundation::script;

namespace editor
{
    void BehaviorClassChoices::Gather(EditorContext* context, script::BehaviorKind kind, const script::BehaviorClassKey& held)
    {
        keys.Clear();
        m_names.Clear();
        EditorProject* project = context != nullptr ? context->Project() : nullptr;
        foundation::resource::ResourceManager* resources = context != nullptr ? context->Resources() : nullptr;
        if (project != nullptr)
        {
            for (const pipeline::CodeRecord& record : project->ListCode())
            {
                if (record.key.IsEmpty())
                    continue; // an assembly: nothing names it
                script::BehaviorClassKey key{record.language, record.key};
                if (resources != nullptr)
                {
                    const script::BehaviorClass* cooked = resources->Bind<script::BehaviorClass>(key.Id()).Get();
                    if (cooked != nullptr && (cooked->className.IsEmpty() || cooked->kind != kind))
                        continue;
                }
                keys.PushBack(Move(key));
            }
        }
        bool heldListed = held.IsEmpty();
        for (const script::BehaviorClassKey& key : keys)
            heldListed = heldListed || key == held;
        if (!heldListed)
            keys.PushBack(held);
        // A key two languages share says which language each is.
        for (const script::BehaviorClassKey& key : keys)
        {
            bool shared = false;
            for (const script::BehaviorClassKey& other : keys)
                shared = shared || (other.key == key.key && other.language != key.language);
            String name = shared ? Format(u8"{} ({})", key.key, key.language) : String(key.key);
            if (!heldListed && key == held)
                name.Append(u8" (missing)");
            m_names.PushBack(Move(name));
        }
    }

    gui::PropertyInfo BehaviorClassChoices::Row(StringView name, StringView displayName) const
    {
        gui::PropertyInfo row;
        row.Name = String(name);
        row.DisplayName = String(displayName);
        row.Kind = gui::PropertyKind::Enum;
        row.Choices.PushBack(gui::PropertyChoice{String(u8"None"), 0});
        for (usize i = 0; i < m_names.Size(); ++i)
            row.Choices.PushBack(gui::PropertyChoice{m_names[i], static_cast<i64>(i + 1)});
        return row;
    }

    i64 BehaviorClassChoices::ValueOf(const script::BehaviorClassKey& key) const
    {
        for (usize i = 0; i < keys.Size(); ++i)
            if (keys[i] == key)
                return static_cast<i64>(i + 1);
        return 0;
    }

    script::BehaviorClassKey BehaviorClassChoices::KeyAt(i64 value) const
    {
        return value >= 1 && static_cast<usize>(value) <= keys.Size() ? keys[static_cast<usize>(value - 1)] : script::BehaviorClassKey{};
    }

}
