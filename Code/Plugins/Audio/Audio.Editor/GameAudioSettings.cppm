// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Audio - :game_audio_settings partition.
//
// The editor's game-audio preference (a user settings section, the Preferences dialog's "Game
// audio" category): with several Game tabs running, hear only the focused one (the default) or
// every instance at once. It is audio's, so the Game tab names no audio type: the value goes to
// the audio subsystem of the host the Game tabs play in when it registers and whenever it changes.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h" // RTTI_OBJECT

export module editor.audio:game_audio_settings;

import foundation.core;
import foundation.settings;
import foundation.runtime;
import foundation.runtime.client; // IApplicationHost
import engine.audio;
import editor.core;
import editor.app;

using namespace foundation::core;

export namespace editor
{
    class GameAudioEditorSettings final : public ISerializable
    {
        RTTI_OBJECT(GameAudioEditorSettings, ISerializable)
    public:
        bool hearAllInstances = false;

        void Serialize(ISerializer& ar) override
        {
            foundation::core::Serialize(ar, "hearAllInstances", hearAllInstances);
        }
    };

    RTTI_DEFINE_OBJECT(GameAudioEditorSettings, "rtti::editor")

    /// Registers the settings type before the app is constructed (the user settings file loads
    /// during boot).
    inline void RegisterGameAudioEditorSettingsTypes()
    {
        GlobalTypeRegistry().Register(GameAudioEditorSettings::StaticType());
        RegisterSerializable<GameAudioEditorSettings>();
    }

    /// The preference's value (the default when no store or section exists).
    [[nodiscard]] inline bool HearAllRunsPreference(const EditorContext& context)
    {
        foundation::settings::Settings* store = context.UserEditorSettings();
        const GameAudioEditorSettings* section = store != nullptr ? store->Find<GameAudioEditorSettings>() : nullptr;
        return section != nullptr && section->hearAllInstances;
    }

    /// Registers the Preferences contribution and gives its value to the audio subsystem of the
    /// host `services` names (the one the Game tabs play in), now and on each change.
    inline void RegisterGameAudioEditorSettings(EditorContext& context, const app::AssetPageServicesSource& services)
    {
        RegisterGameAudioEditorSettingsTypes(); // idempotent, in case of an unusual boot order
        EditorContext* ctx = &context;
        const app::AssetPageServicesSource* source = &services;
        const auto apply = [source](bool hearAll)
        {
            foundation::runtime::IApplicationHost* host = source->Make().host;
            if (auto* audio = host != nullptr ? host->Subsystems().GetSubsystem<engine::audio::AudioSubsystem>() : nullptr)
                audio->SetHearAllRuns(hearAll);
        };
        apply(HearAllRunsPreference(context));
        EditorContext::EditorSettingsContribution contribution;
        contribution.category = String(u8"Game audio");
        EditorContext::EditorSettingsBoolField all;
        all.label = String(u8"Hear every Game tab");
        all.description = String(u8"With several Game tabs running, mix every instance's sound. Off "
                                 u8"(the default): only the focused tab is heard, the others run "
                                 u8"muted.");
        all.get = [ctx]() { return HearAllRunsPreference(*ctx); };
        all.set = [ctx, apply](bool value)
        {
            if (foundation::settings::Settings* store = ctx->UserEditorSettings())
            {
                store->Section<GameAudioEditorSettings>().hearAllInstances = value;
                store->MarkChanged<GameAudioEditorSettings>();
            }
            apply(value);
        };
        contribution.bools.PushBack(static_cast<EditorContext::EditorSettingsBoolField&&>(all));
        context.RegisterEditorSettingsContribution(static_cast<EditorContext::EditorSettingsContribution&&>(contribution));
    }
}
