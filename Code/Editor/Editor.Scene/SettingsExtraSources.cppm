// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Scene - :settings_extra_sources partition.
//
// Rows of a scene settings block that reflection does not show, each a source under its block's
// section while the scene is selected, registered by the block's type as inspector extras:
//   - the scene script block's level properties: its Level class's properties by their kinds, as
//     a behaviour's are (BehaviorPropertyRows), each an override on the block while it differs.
// Every edit is the edit context's MutateSceneSettings, so one undo step.

module;
#include "Core/Prelude.h"

export module editor.scene:settings_extra_sources;

import foundation.core;
import foundation.scene;
import foundation.script.resource;
import foundation.gui;
import foundation.gui.toolkit;
import engine.behavior;
import editor.core;
import :edit;
import :shown_state;
import editor.app; // BehaviorClassChoices

using namespace foundation::core;

export namespace editor
{
    class LevelScriptSource final : public foundation::gui::IPropertySource
    {
    public:
        LevelScriptSource(SceneEditContext& edit, EditorContext* context);

        /// Tells the grid when the level's class or values changed outside it (an undo, a cook): its
        /// rows when the class did, its values when only a value did.
        void Refresh();

        // === IPropertySource ===
        [[nodiscard]] usize ObjectCount() const override { return 1; }
        void GetProperties(StringView parent, Array<foundation::gui::PropertyInfo>& out) const override;
        [[nodiscard]] foundation::gui::Variant GetValue(StringView path, usize object) const override;
        void BeginEdit(StringView) override {}
        void PreviewEdit(StringView, const foundation::gui::PropertyWrite&) override {}
        void CommitEdit(StringView path, const foundation::gui::PropertyWrite& write) override;
        void CancelEdit(StringView) override {}
        bool EditList(StringView, const foundation::gui::ListEdit&) override { return false; }
        [[nodiscard]] foundation::gui::Variant GetDefault(StringView path, usize object) const override;
        bool Revert(StringView path) override;
        [[nodiscard]] String GetRevertText(StringView) const override { return String(u8"Revert to the script's default"); }
        [[nodiscard]] String CopyValue(StringView) const override { return String{}; }
        bool PasteValue(StringView, StringView, String& reason) override
        {
            reason = String(u8"A level property does not paste");
            return false;
        }

    private:
        [[nodiscard]] const engine::behavior::SceneBehaviorSettings* Settings() const;
        [[nodiscard]] const foundation::script::BehaviorClass* Class() const;
        [[nodiscard]] u64 Signature() const;
        void Mutate(const Function<void(engine::behavior::SceneBehaviorSettings&)>& mutate);

        SceneEditContext* m_edit;
        EditorContext* m_context;
        mutable BehaviorClassChoices m_choices; // the class row's, as GetProperties last listed them
        u64 m_signature = 0;
        ShownState m_shown{EditorRootAllocator()}; // the scene script block's values at the last look
    };
}
