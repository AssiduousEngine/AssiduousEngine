// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::App - :behavior_class_choices. A row that picks a behavior: the behaviors of one kind the
// project's code provides, each by its language and key (a script by its path within Code/, a C# or
// native class by its name). The scene inspector's class rows and the project settings' run
// behavior pick through it.

module;
#include "Core/Prelude.h"

export module editor.app:behavior_class_choices;

import foundation.core;
import foundation.script; // BehaviorKind
import foundation.script.resource;
import foundation.gui.toolkit;
import editor.core;

using namespace foundation::core;

export namespace editor
{
    /// A class row's choices: the behaviors of one kind the project's code provides, each by its
    /// language and key, after None. A class not cooked yet is offered, since its kind is not known
    /// until it is; one that is cooked as another kind, or as no behavior, is not. A key the row
    /// holds that the code no longer provides stays a choice, marked missing, so the row shows it.
    struct BehaviorClassChoices
    {
        Array<foundation::script::BehaviorClassKey> keys; // choice i + 1; choice 0 is None

        void Gather(EditorContext* context, foundation::script::BehaviorKind kind, const foundation::script::BehaviorClassKey& held);
        /// The row, an enum of the choices, named `name`.
        [[nodiscard]] foundation::gui::PropertyInfo Row(StringView name, StringView displayName) const;
        /// The choice that names `key`, 0 for an empty key.
        [[nodiscard]] i64 ValueOf(const foundation::script::BehaviorClassKey& key) const;
        /// The key choice `value` names, empty for None or a value out of range.
        [[nodiscard]] foundation::script::BehaviorClassKey KeyAt(i64 value) const;

    private:
        Array<String> m_names; // what each key's choice says
    };
}
