// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The dialogue's assets and their cook:
//   * DialogueAsset: a dialogue file, its text in the project's sources (a `.dialogue` file, imported
//     or made by File > New). DialogueBuilder parses it, checks it against the project and writes a
//     DialogueSource; a file with an error does not cook, every problem logged at its line.
//   * DialogueCastAsset: the cast, its speakers edited in the inspector. DialogueCastBuilder writes
//     a DialogueCastSource.
//   * DialogueAssetListAsset: the dialogue assets, a name and an asset for each, edited in the
//     inspector. It is read when conversations cook and has no cooked form of its own.
// The settings (the cast, the dialogue assets, the commands, the provided flags) are the plugin's,
// read once at load; a change to them recooks every dialogue file (EnvironmentHash).

module;

#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

export module dialogue.pipeline:assets;

import foundation.core;
import foundation.content;
import foundation.vfs;
import pipeline.core;
import pipeline.importer;
import input.pipeline; // InputMapAsset (the actions a line may name)
import dialogue.foundation;
import :parse;
import :check;

using namespace foundation::core;

export namespace dialogue
{
    namespace content = foundation::content;

    /// A dialogue file: its text, and the cast and dialogue assets its conversations name, which
    /// several files may share.
    class DialogueAsset final : public pipeline::Asset
    {
        RTTI_OBJECT(DialogueAsset, pipeline::Asset)
    public:
        Guid cast;   // a DialogueCastAsset
        Guid assets; // a DialogueAssetListAsset

        void Serialize(ISerializer& ar) override;
    };

    class DialogueCastAsset final : public pipeline::Asset
    {
        RTTI_OBJECT(DialogueCastAsset, pipeline::Asset)
    public:
        Array<DialogueSpeaker> speakers;

        void Serialize(ISerializer& ar) override;
    };

    class DialogueAssetListAsset final : public pipeline::Asset
    {
        RTTI_OBJECT(DialogueAssetListAsset, pipeline::Asset)
    public:
        Array<DialogueAssetEntry> entries;

        void Serialize(ISerializer& ar) override;
    };

    /// Reads the source file `fileName` (as an asset names it) into `out`; false when it cannot.
    using DialogueSourceReader = Function<bool(StringView fileName, String& out)>;

    /// A dialogue file's project: what its checks read, gathered from a source database and the
    /// sources it links. The cook, the editor's page and the MCP tools build it the same way.
    struct DialogueProject
    {
        Array<DialogueCommandForm> commands;
        Array<DialogueProblem> settingsProblems; // a command whose form is not one (line 0)
        Array<DialogueSpeaker> cast;
        bool hasCast = false;
        Array<DialogueAssetEntry> dialogueAssets;
        bool hasDialogueAssets = false;
        Array<DialogueFileConversations> otherFiles; // every other dialogue file's conversations
        Array<String> flagsSet;                      // the flags every other file sets or clears
        Guid self;
        Array<Guid> files; // every other dialogue file's asset
        Array<String> actions; // every input map's
        bool hasInputMap = false;
        Array<Guid> inputMaps;

        /// Gathers it for the dialogue file `file` (its cast and dialogue assets; `self`, its id, nil
        /// for none) from `db`, reading the other files' sources through `readSource`.
        void Gather(const DialogueSettings& settings, const DialogueAsset& file, content::IContentDatabase& db,
                    const DialogueSourceReader& readSource, const Guid& self);
    };

    /// The project's levels as the cook reads them: each scene in `db` a conversation names, loaded
    /// once into a scratch scene (its prefabs placed, as a load places them) for its entities' names;
    /// null for one that is not there or does not load.
    [[nodiscard]] UniquePtr<IDialogueLevels> MakeDialogueLevels(content::IContentDatabase& db, IAllocator& allocator);

    /// Parses `text` and checks it against `project`, its assets reached through `db` and the
    /// levels its conversations name loaded into scratch scenes from `allocator`.
    [[nodiscard]] DialogueParse CookDialogue(StringView text, const DialogueSettings& settings,
                                             const DialogueProject& project, content::IContentDatabase* db,
                                             IAllocator& allocator);

    /// Checks `text` as the dialogue file `self` (its asset in `db`), as the cook does: its project
    /// gathered, every other file read through `read`. What a page checks as it is edited and the
    /// MCP tools check; a file with no asset in `db` checks against no cast or dialogue assets.
    [[nodiscard]] DialogueParse CheckDialogueText(StringView text, const DialogueSettings& settings, const Guid& self,
                                                  content::IContentDatabase& db, const DialogueSourceReader& read,
                                                  IAllocator& allocator);

    class DialogueBuilder final : public pipeline::DefaultAssetBuilder
    {
    public:
        explicit DialogueBuilder(const DialogueSettings& settings) : m_settings(&settings) {}

        [[nodiscard]] const TypeInfo* AssetType() const override { return &DialogueAsset::StaticType(); }
        [[nodiscard]] const TypeInfo* ProductType() const override { return &DialogueSource::StaticType(); }
        [[nodiscard]] u64 EnvironmentHash() const override;
        void ScanDependencies(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx,
                              pipeline::AssetDependencies& out) override;
        [[nodiscard]] Status Build(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx) override;

    private:
        const DialogueSettings* m_settings;
    };

    class DialogueCastBuilder final : public pipeline::DefaultAssetBuilder
    {
    public:
        [[nodiscard]] bool ScanReadsOnlyTheAsset() const override { return true; }
        [[nodiscard]] const TypeInfo* AssetType() const override { return &DialogueCastAsset::StaticType(); }
        [[nodiscard]] const TypeInfo* ProductType() const override { return &DialogueCastSource::StaticType(); }
        void ScanDependencies(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx,
                              pipeline::AssetDependencies& out) override;
        [[nodiscard]] Status Build(const pipeline::Asset& asset, pipeline::AssetBuildContext& ctx) override;
    };

    /// Imports a `.dialogue` file: copied into the sources, a DialogueAsset linking it.
    class DialogueFileImporter final : public pipeline::IFileImporter
    {
    public:
        [[nodiscard]] StringView Label() const override { return u8"Dialogue"; }
        [[nodiscard]] bool Accepts(StringView extension) const override;
        [[nodiscard]] pipeline::ImportPlan DescribeImport(StringView sourcePath, const pipeline::ImportOptions*,
                                                          Object*) override;
        [[nodiscard]] StringView AssetTypeName(StringView) const override { return u8"DialogueAsset"; }
        [[nodiscard]] pipeline::ImportPlan StoredSelection(content::Group& group, StringView sourcePath) override;
        [[nodiscard]] RefPtr<pipeline::ImportOptions> CreateOptions(IAllocator&) const override { return {}; }
        [[nodiscard]] Result<content::Instance*> Import(StringView sourcePath, const pipeline::ImportContext& context,
                                                       content::Group& group, const pipeline::ImportOptions* options,
                                                       Object*, Array<pipeline::DeferredImportWrite>*) override;
    };

    /// The creators' labels, as File > New and asset_create name them.
    inline constexpr StringView kDialogueCreator = u8"Dialogue";
    inline constexpr StringView kDialogueCastCreator = u8"Dialogue Cast";
    inline constexpr StringView kDialogueAssetsCreator = u8"Dialogue Assets";

    /// File > New's three creators; a new dialogue file takes the settings' default cast and dialogue
    /// assets.
    void AddDialogueCreators(pipeline::PipelinePluginServices& services, const DialogueSettings& settings);

    /// Registers the assets' types and the reflected values their inspector edits.
    void RegisterDialoguePipelineTypes(TypeRegistry& types, SerializableRegistry& serializables);
}
