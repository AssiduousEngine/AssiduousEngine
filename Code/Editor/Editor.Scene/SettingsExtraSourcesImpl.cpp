// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Scene - :settings_extra_sources partition, its body. See SettingsExtraSources.cppm.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module editor.scene;

import foundation.core;
import foundation.resource;
import foundation.scene;
import foundation.script; // BehaviorKind
import foundation.script.resource;
import foundation.gui;
import foundation.gui.toolkit;
import engine.behavior;
import editor.core;
import :edit;
import :behaviors_source;
import :settings_extra_sources;

using namespace foundation::core;
namespace gui = foundation::gui;
namespace script = foundation::script;
using engine::behavior::SceneBehaviorSettings;

namespace editor
{
    namespace
    {
        constexpr StringView kClassRow = u8"class";

        u64 Mix(u64 hash, u64 value) { return (hash ^ value) * 1099511628211ull; }

        // The settings block of `type`, as the scene serializes it (nothing when the scene has none).
        void WriteBlock(SceneEditContext& edit, const TypeInfo& type, ISerializer& ar)
        {
            if (foundation::scene::SceneSystem* system = edit.FindSystemBySettingsType(&type))
                system->SerializeSettings(ar);
        }
    }

    // === LevelScriptSource ===

    LevelScriptSource::LevelScriptSource(SceneEditContext& edit, EditorContext* context) : m_edit(&edit), m_context(context) { m_signature = Signature(); }

    const SceneBehaviorSettings* LevelScriptSource::Settings() const
    {
        foundation::scene::SceneSystem* system = m_edit->FindSystemBySettingsType(&TypeOf<SceneBehaviorSettings>());
        return system != nullptr ? static_cast<const SceneBehaviorSettings*>(system->SettingsInstance()) : nullptr;
    }

    // The Level class bound, through the editor's resources while the reference has not resolved.
    const script::BehaviorClass* LevelScriptSource::Class() const
    {
        const SceneBehaviorSettings* settings = Settings();
        if (settings == nullptr)
            return nullptr;
        if (settings->behaviorClass.Get() != nullptr)
            return settings->behaviorClass.Get();
        if (settings->behaviorClass.id.IsNil() || m_context == nullptr || m_context->Resources() == nullptr)
            return nullptr;
        return m_context->Resources()->Bind<script::BehaviorClass>(settings->behaviorClass.id).Get();
    }

    u64 LevelScriptSource::Signature() const
    {
        const SceneBehaviorSettings* settings = Settings();
        u64 hash = Mix(1469598103934665603ull, settings != nullptr ? Hash<Guid>{}(settings->behaviorClass.id) : 0u);
        return Mix(hash, Class() != nullptr ? 1u : 0u);
    }

    void LevelScriptSource::Refresh()
    {
        // Called every frame while the scene is selected: the grid hears of it only when a value moved.
        const bool moved = m_shown.Take([this](ISerializer& ar) { WriteBlock(*m_edit, TypeOf<SceneBehaviorSettings>(), ar); });
        const u64 signature = Signature();
        if (signature != m_signature)
        {
            m_signature = signature;
            NotifyPropertiesChanged();
        }
        else if (moved)
            NotifyValuesChanged();
    }

    void LevelScriptSource::Mutate(const Function<void(SceneBehaviorSettings&)>& mutate)
    {
        (void)m_edit->MutateSceneSettings(&TypeOf<SceneBehaviorSettings>(), [&](foundation::scene::SceneSystem& system)
                                          {
                                              if (auto* settings = static_cast<SceneBehaviorSettings*>(system.SettingsInstance()))
                                                  mutate(*settings);
                                          });
        Refresh();
    }

    void LevelScriptSource::GetProperties(StringView parent, Array<gui::PropertyInfo>& out) const
    {
        const SceneBehaviorSettings* settings = Settings();
        if (settings == nullptr)
            return;
        const script::BehaviorClass* type = Class();
        if (parent.IsEmpty())
        {
            m_choices.Gather(m_context, script::BehaviorKind::Scene, settings->classKey);
            gui::PropertyInfo row = m_choices.Row(kClassRow, u8"Behavior");
            row.Description = String(u8"A SceneBehavior class (onStart, onUpdate, onFixedUpdate, onStop), one per scene");
            out.PushBack(Move(row));
            if (type != nullptr)
                BehaviorPropertyRows::Describe(*type, out);
            return;
        }
        if (type == nullptr)
            return;
        String row;
        i32 part = -1;
        BehaviorPropertyRows::ParseRow(parent, row, part);
        const script::BehaviorProperty* property = BehaviorPropertyRows::Find(*type, row.AsView());
        if (property != nullptr && part < 0)
            BehaviorPropertyRows::Parts(*property, out);
    }

    gui::Variant LevelScriptSource::GetValue(StringView path, usize object) const
    {
        (void)object;
        const script::BehaviorClass* type = Class();
        const SceneBehaviorSettings* settings = Settings();
        if (settings != nullptr && path == kClassRow)
            return gui::Variant(m_choices.ValueOf(settings->classKey));
        if (type == nullptr || settings == nullptr)
            return gui::Variant{};
        String row;
        i32 part = -1;
        BehaviorPropertyRows::ParseRow(path, row, part);
        const script::BehaviorProperty* property = BehaviorPropertyRows::Find(*type, row.AsView());
        if (property == nullptr)
            return gui::Variant{};
        const engine::behavior::BehaviorPropertyOverride* over = settings->FindOverride(property->hash);
        return BehaviorPropertyRows::ToGrid(over != nullptr ? over->value : property->defaultValue, property->type, part);
    }

    gui::Variant LevelScriptSource::GetDefault(StringView path, usize object) const
    {
        (void)object;
        if (path == kClassRow)
            return gui::Variant(i64{0});
        const script::BehaviorClass* type = Class();
        if (type == nullptr)
            return gui::Variant{};
        String row;
        i32 part = -1;
        BehaviorPropertyRows::ParseRow(path, row, part);
        const script::BehaviorProperty* property = BehaviorPropertyRows::Find(*type, row.AsView());
        return property != nullptr ? BehaviorPropertyRows::ToGrid(property->defaultValue, property->type, part) : gui::Variant{};
    }

    void LevelScriptSource::CommitEdit(StringView path, const gui::PropertyWrite& write)
    {
        if (path == kClassRow)
        {
            const script::BehaviorClassKey key = m_choices.KeyAt(write.Value.AsInt());
            Mutate([&key](SceneBehaviorSettings& settings)
                   {
                       if (settings.classKey == key)
                           return;
                       settings.SetClass(key);
                       settings.overrides.Clear(); // another behavior's properties
                   });
            return;
        }
        const script::BehaviorClass* type = Class();
        if (type == nullptr)
            return;
        String row;
        i32 part = -1;
        BehaviorPropertyRows::ParseRow(path, row, part);
        const script::BehaviorProperty* property = BehaviorPropertyRows::Find(*type, row.AsView());
        if (property == nullptr)
            return;
        const script::BehaviorProperty desc = *property;
        const gui::Variant value = write.Value;
        Mutate([desc, part, value](SceneBehaviorSettings& settings)
               {
                   const engine::behavior::BehaviorPropertyOverride* over = settings.FindOverride(desc.hash);
                   settings.SetOverride(desc.hash, BehaviorPropertyRows::FromGrid(over != nullptr ? over->value : desc.defaultValue, desc.type, part, value));
               });
    }

    bool LevelScriptSource::Revert(StringView path)
    {
        if (path == kClassRow)
        {
            Mutate([](SceneBehaviorSettings& settings)
                   {
                       settings.SetClass(script::BehaviorClassKey{});
                       settings.overrides.Clear();
                   });
            return true;
        }
        const script::BehaviorClass* type = Class();
        if (type == nullptr)
            return false;
        String row;
        i32 part = -1;
        BehaviorPropertyRows::ParseRow(path, row, part);
        const script::BehaviorProperty* property = BehaviorPropertyRows::Find(*type, row.AsView());
        if (property == nullptr)
            return false;
        const u64 hash = property->hash;
        Mutate([hash](SceneBehaviorSettings& settings) { settings.RemoveOverride(hash); });
        return true;
    }
}
