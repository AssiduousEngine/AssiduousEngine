// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// End-to-end export pipeline: author a project programmatically (a scene, a cooked mesh asset,
// a resource ref between them and a game script), export it with ExportProject, then consume the
// dist the way Player does: one binary ContentDatabase over the pak for products and
// scenes, the script as a raw pak entry, and the manifest through the lean project helpers. Every
// format involved is a versioned payload.
#include <atomic> // gcc modules: pull in std::atomic bodies before this import mix
#include <doctest/doctest.h>
#include <initializer_list>

#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;
import foundation.vfs;
import foundation.vfs.pak;
import foundation.content;
import foundation.resource;
import engine.project;
import foundation.runtime; // the project's packages
import foundation.geometry;
import geometry.pipeline;
import foundation.geometry.resource;
import engine.render;
import foundation.scene;
import foundation.scene.resource;
import pipeline.core;
import editor.core;
import foundation.settings;
import foundation.shaders; // CookedShaderPack (the web export test reads the staged pack)
import foundation.shaders.resource; // ShaderSource: a custom shader's product in the dist
import shaders.pipeline;            // ShaderAsset and its compiling cook
// The script core is the engine's, with or without a language; only the tests that cook a script
// need a backend, and they and its imports are guarded, so the file always compiles.
import foundation.script;          // the backend registries and BehaviorClassFactory namespace
import script.pipeline;            // ScriptClassBuilder, the assembly cooks
import foundation.script.resource; // RegisterScriptResource, BehaviorClass, BehaviorClassFactory
#ifdef HAS_PLUGIN_ANGELSCRIPT
import angelscript.foundation; // the AngelScript backend (the cook compile-checks against it)
import angelscript.pipeline;   // RegisterAngelScriptScriptCook
#endif
#ifdef HAS_PLUGIN_LUAU
import luau.foundation; // the Luau backend
import luau.pipeline;   // RegisterLuauScriptCook
#endif

using namespace foundation::core;
namespace project = engine::project;
namespace scene = foundation::scene;
namespace geometry = foundation::geometry;

namespace
{
    // The engine data root the export's shader cook reads (<root>/Shaders), found the way every
    // executable finds it: the Data/.dataroot walk up from the test binary.
    StringView TestDataRoot()
    {
        static const String root = foundation::vfs::FindDataRoot();
        REQUIRE_FALSE(root.IsEmpty());
        return root.AsView();
    }
    void NukeTree(StringView root)
    {
        (void)RemoveDirectoryRecursive(root);
    }
}

#if defined(HAS_PLUGIN_ANGELSCRIPT) || defined(HAS_PLUGIN_LUAU)
namespace
{
    // A cookable startup-script source for a backend: its language, source-file name, and body.
    struct ScriptSample
    {
        StringView language;
        StringView file;
        StringView source;
    };

    // Registers every enabled script backend and its cook (all idempotent).
    void RegisterScriptExportDeps()
    {
        namespace script = foundation::script;
#ifdef HAS_PLUGIN_ANGELSCRIPT
        angelscript::RegisterAngelScriptBackend();
        angelscript::RegisterAngelScriptScriptCook();
#endif
#ifdef HAS_PLUGIN_LUAU
        luau::RegisterLuauScriptBackend();
        luau::RegisterLuauScriptCook();
#endif
        script::RegisterScriptResource();
    }

    // A Game-tier startup script in the first enabled language, for tests whose subject is not the
    // script itself but which need some cookable content.
    [[nodiscard]] ScriptSample FirstScriptSample()
    {
#ifdef HAS_PLUGIN_ANGELSCRIPT
        return {u8"angelscript", u8"game.as",
                u8"class Game : RunBehavior {\n  Game() {}\n  void onStart() {}\n  void onUpdate(double dt) {}\n"
                u8"  void onStop() {}\n}\n"};
#else
        return {u8"luau", u8"game.luau",
                u8"Game = RunBehavior.class()\nfunction Game.new() return setmetatable({}, Game) "
                u8"end\nfunction Game:onStart() end\nfunction Game:onUpdate(dt) end\n"
                u8"function Game:onStop() end\n"};
#endif
    }

    // Authors a project with a run behavior script under Code/ in sample.language, named by its key,
    // exports it, and consumes the dist the way Player does (the manifest's key -> its id ->
    // Bind<BehaviorClass> from the pak). The export, cook, pak and bind path is backend-generic, so
    // both languages take it identically.
    void DriveStartupScriptExport(StringView projectDir, StringView distDir, ScriptSample sample)
    {
        namespace script = foundation::script;
        RegisterScriptExportDeps();
        NukeTree(projectDir);
        NukeTree(distDir);

        {
            REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir, u8"S").IsOk());
            UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir);
            REQUIRE(static_cast<bool>(project));

            // The game script under Code/: code, named by its path within it.
            const String file = project->SourceFile(PathJoin(pipeline::kCodeGroup, sample.file).AsView());
            REQUIRE(CreateDirectories(PathParent(file.AsView())));
            REQUIRE(WriteFile(file.AsView(),
                              Span<const byte>(reinterpret_cast<const byte*>(sample.source.Data()),
                                               sample.source.Size()))
                        .IsOk());
            project->Settings().runBehaviorLanguage = String(sample.language);
            project->Settings().runBehaviorClass = String(sample.file);
            REQUIRE(project->SaveSettings().IsOk());
        }

        // Export with the script builder (it cooks the project's code, the run behavior among it).
        pipeline::BuilderRegistry registry{DefaultAllocator()};
        registry.Register(UniquePtr<pipeline::IAssetBuilder>(
            DefaultAllocator().New<pipeline::ScriptClassBuilder>(), DefaultAllocator()));
        editor::ExportStats stats;
        {
            UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir);
            REQUIRE(editor::ExportProject(*project, distDir, registry, /*rebuild=*/false, &stats)
                        .IsOk());
            CHECK(stats.cooked >= 1u); // the script cooked
        }

        // Consume the dist as the player does: the manifest's key -> its id -> Bind<BehaviorClass>.
        foundation::vfs::NativeFileSystem distRoot(distDir, foundation::core::DefaultAllocator());
        engine::project::ProjectSettings manifest;
        REQUIRE(project::LoadProjectSettings(distRoot, manifest, project::kDistManifestFile).IsOk());
        CHECK(manifest.runBehaviorLanguage == sample.language);
        CHECK(manifest.runBehaviorClass == sample.file);

        foundation::vfs::PakFileSystem pak(PathJoin(distDir, project::kDistContentPak).AsView());
        REQUIRE(pak.IsValid());
        foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), pak, BinarySerializerFactory(),
                                              project::kCookedAssetExtension);
        foundation::resource::ResourceManager resources(foundation::core::DefaultAllocator(), db);
        script::BehaviorClassFactory scriptFactory(DefaultAllocator());
        resources.AddFactory(&scriptFactory);

        foundation::resource::Proxy<script::BehaviorClass> proxy =
            resources.Bind<script::BehaviorClass>(script::BehaviorClassId(manifest.runBehaviorLanguage.AsView(),
                                                                          manifest.runBehaviorClass.AsView()));
        REQUIRE(static_cast<bool>(proxy));
        CHECK(proxy->className == u8"Game"); // the cook harvested the class
        CHECK(proxy->source.Size() > 0u);    // the source is in the pak

        NukeTree(projectDir);
        NukeTree(distDir);
    }
}
#endif // HAS_PLUGIN_ANGELSCRIPT || HAS_PLUGIN_LUAU

#ifdef HAS_PLUGIN_ANGELSCRIPT
TEST_CASE("export: an AngelScript run behavior under Code cooks into the dist pak and binds like the "
          "player")
{
    DriveStartupScriptExport(
        u8"scratch_export_script_as_project", u8"scratch_export_script_as_dist",
        {u8"angelscript", u8"game.as",
         u8"class Game : RunBehavior {\n  Game() {}\n  void onStart() {}\n  void onUpdate(double dt) {}\n"
         u8"  void onStop() {}\n}\n"});
}
#endif // HAS_PLUGIN_ANGELSCRIPT

#ifdef HAS_PLUGIN_LUAU
TEST_CASE("export: a Luau run behavior under Code cooks into the dist pak and binds like the player")
{
    DriveStartupScriptExport(
        u8"scratch_export_script_luau_project", u8"scratch_export_script_luau_dist",
        {u8"luau", u8"game.luau",
         u8"Game = RunBehavior.class()\nfunction Game.new() return setmetatable({}, Game) end\n"
         u8"function Game:onStart() end\nfunction Game:onUpdate(dt) end\nfunction Game:onStop() end\n"});
}
#endif // HAS_PLUGIN_LUAU

TEST_CASE("export: project -> dist pak -> player-style load-back (versioned formats)")
{
    GlobalTypeRegistry().Register(scene::SceneDocument::StaticType());
    RegisterSerializable<scene::SceneDocument>();
    pipeline::RegisterMeshAssets();
    GlobalTypeRegistry().Register(geometry::StaticMeshSource::StaticType());
    RegisterSerializable<geometry::StaticMeshSource>();

    const StringView projectDir = u8"scratch_export_e2e_project";
    const StringView distDir = u8"scratch_export_e2e_dist";
    NukeTree(projectDir);
    NukeTree(distDir);

    Guid meshId;
    Guid sceneId;
    // --- author the project ---
    {
        REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir, u8"E2E", {}, {}).IsOk());
        UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir);
        REQUIRE(static_cast<bool>(project));

        // A cooked-pipeline asset: a cube mesh (what the primitive creators produce).
        foundation::content::Group* meshes = project->SourceDb().RootGroup()->CreateGroup(u8"Meshes");
        foundation::content::Instance* meshAsset =
            meshes->CreateInstance(u8"Cube", pipeline::StaticMeshAsset::StaticType());
        REQUIRE(meshAsset != nullptr);
        pipeline::StaticMeshAsset asset;
        pipeline::MeshImporter::Import(*geometry::Primitives::Cube(DefaultAllocator(), 2.0f), asset);
        REQUIRE(pipeline::WriteMeshAsset(*meshAsset, asset).IsOk());
        meshId = meshAsset->Id();

        // A scene whose entity references the mesh by guid.
        foundation::content::Group* scenes = project->SourceDb().RootGroup()->CreateGroup(u8"Scenes");
        foundation::content::Instance* sceneInstance =
            scenes->CreateInstance(u8"Main", scene::SceneDocument::StaticType());
        REQUIRE(sceneInstance != nullptr);
        scene::SceneDocument doc;
        doc.name = String(u8"Main");
        REQUIRE(sceneInstance->WriteObject(doc).IsOk());
        sceneId = sceneInstance->Id();
        {
            scene::Scene scene(DefaultAllocator(), u8"Main");
            scene.AddSystem<engine::render::MeshComponentManager>();
            const scene::EntityHandle e = scene.CreateEntity(u8"Box");
            engine::render::MeshComponent& mc =
                scene.GetSystem<engine::render::MeshComponentManager>()->Add(e);
            mc.mesh.SetId(meshId);
            REQUIRE(scene::SaveScene(scene, *sceneInstance).IsOk());
        }

        // The run behavior by its key (the player binds its class under the id the key makes). This
        // test only checks that the manifest carries the key; the full export and bind of a run
        // behavior is DriveStartupScriptExport above.
        project->Settings().defaultSceneId = sceneId;
        project->Settings().defaultScene = String(u8"Scenes/Main");
        project->Settings().runBehaviorLanguage = String(u8"luau");
        project->Settings().runBehaviorClass = String(u8"Game.luau");
        project->Settings().guiLoadingDocumentId = sceneId; // any guid: the dist must carry it
        project->Settings().qualityLevelIds.PushBack(sceneId); // any guid: the manifest copies the list
        project->Settings().uiFontIds.PushBack(sceneId); // any guid: the dist must carry the list
        project->Settings().mcpFolders.PushBack(String(u8"../Game")); // the authoring machine's: dropped
        REQUIRE(project->SaveSettings().IsOk());

        // --- export ---
        pipeline::BuilderRegistry registry{DefaultAllocator()};
        registry.Register(UniquePtr<pipeline::IAssetBuilder>(
            DefaultAllocator().New<pipeline::StaticMeshAssetBuilder>(), DefaultAllocator()));
        // Pre-transcode the scene stream as the editor and CLI do: the staged pak carries
        // the binary wire format even though the source (SaveScene) is XML.
        HashMap<Guid, Array<byte>> sceneStreams;
        {
            UniquePtr<IStream> src = sceneInstance->ReadData(u8"scene");
            REQUIRE(src.Get() != nullptr);
            scene::Scene scratch(DefaultAllocator(), u8"scratch");
            scratch.AddSystem<engine::render::MeshComponentManager>();
            Result<Array<byte>> bytes =
                scene::TranscodeSceneStreamToBinary(*src, scratch, /*includeSettings=*/true);
            REQUIRE(bytes.HasValue());
            REQUIRE(bytes.Value().Size() > 0);
            CHECK(bytes.Value()[0] != static_cast<byte>(u8'<')); // binary, not the XML source
            sceneStreams.InsertOrAssign(sceneId, Move(bytes.Value()));
        }
        // A scene file left in the staging folder by an export that failed: it was packed too.
        REQUIRE(CreateDirectories(PathJoin(distDir, u8".stage-scenes").AsView()));
        const byte stale[1] = {byte{1}};
        REQUIRE(WriteFile(PathJoin(distDir, u8".stage-scenes/Stale.asset").AsView(), Span<const byte>{stale, 1}).IsOk());
        editor::ExportStats stats;
        REQUIRE(editor::ExportProject(*project, distDir, registry, false, &stats, {}, &sceneStreams)
                    .IsOk());
        CHECK(stats.cooked == 1u); // the cube
        CHECK(stats.scenesStaged == 1u);
        CHECK(stats.filesPacked >= 2u); // product, scene envelope, scene stream
    }

    // --- consume the dist as Player's dist mode does ---
    foundation::vfs::NativeFileSystem distRoot(distDir, foundation::core::DefaultAllocator());
    engine::project::ProjectSettings manifest;
    REQUIRE(project::LoadProjectSettings(distRoot, manifest, project::kDistManifestFile).IsOk());
    CHECK(manifest.defaultScene == u8"Scenes/Main");
    CHECK(manifest.defaultSceneId == sceneId); // dist manifest carries the guid too
    CHECK(manifest.runBehaviorClass == u8"Game.luau"); // the run behavior is carried by its key
    CHECK(manifest.runBehaviorLanguage == u8"luau");
    // The player reads the loading screen and the MSAA from the dist manifest too.
    CHECK(manifest.guiLoadingDocumentId == sceneId);
    REQUIRE(manifest.qualityLevelIds.Size() == 1u); // the quality levels
    CHECK(manifest.qualityLevelIds[0] == sceneId);
    REQUIRE(manifest.uiFontIds.Size() == 1u); // the other UI fonts
    CHECK(manifest.uiFontIds[0] == sceneId);
    CHECK(manifest.mcpFolders.IsEmpty()); // the MCP folders stay with the project

    foundation::vfs::PakFileSystem pak(PathJoin(distDir, project::kDistContentPak).AsView());
    REQUIRE(pak.IsValid());
    CHECK_FALSE(pak.Exists(u8"Stale.asset")); // staging starts empty: only this export's scenes ship
    CHECK_FALSE(DirectoryExists(PathJoin(distDir, u8".stage-scenes").AsView()));
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), pak, BinarySerializerFactory(),
                                          project::kCookedAssetExtension);

    // The scene loads from the pak under its original guid and path, and its mesh ref resolves
    // against the pak-hosted product through the CPU mesh factory.
    // Resolve by guid (the player's primary path), then confirm the path mirror agrees.
    foundation::content::Instance* sceneInstance = db.GetInstance(manifest.defaultSceneId);
    REQUIRE(sceneInstance != nullptr);
    CHECK(sceneInstance->Id() == sceneId);
    CHECK(db.GetInstance(manifest.defaultScene.AsView()) == sceneInstance);

    // The packed stream is the binary wire format (the transcode map was honored).
    {
        UniquePtr<IStream> packed = sceneInstance->ReadData(u8"scene");
        REQUIRE(packed.Get() != nullptr);
        byte first = static_cast<byte>(0);
        REQUIRE(packed->Read(&first, 1) == 1u);
        CHECK(first != static_cast<byte>(u8'<'));
    }
    scene::Scene scene{DefaultAllocator()};
    auto* meshes = scene.AddSystem<engine::render::MeshComponentManager>();
    REQUIRE(scene::LoadScene(*sceneInstance, scene).IsOk());
    foundation::resource::ResourceManager resources(foundation::core::DefaultAllocator(), db);
    geometry::StaticMeshFactory meshFactory(DefaultAllocator());
    resources.AddFactory(&meshFactory);
    scene::ResolveSceneResources(scene, resources);

    const engine::render::MeshComponent* mc = nullptr;
    meshes->ForEach([&](const engine::render::MeshComponent& c, scene::EntityHandle) { mc = &c; });
    REQUIRE(mc != nullptr);
    CHECK(mc->mesh.id == meshId);
    geometry::StaticMesh* mesh = mc->mesh.Get();
    REQUIRE(mesh != nullptr);
    CHECK(mesh->bounds.max.x == doctest::Approx(1.0f)); // the 2.0 cube

    NukeTree(projectDir);
    NukeTree(distDir);
}

// A preset may carry its own render size or window for its platform; the dist's player.xml
// ships the effective values, and a preset file saved without the overrides reads none.
TEST_CASE("export: a preset's display overrides what the dist manifest carries")
{
    const String dir = PathJoin(GetTempDirectory().AsView(),
                                u8"scratch_preset_display_test");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());
    const auto writeDist = [&root]()
    {
        engine::project::ProjectSettings project; // the project's own display: the defaults
        project.renderWidth = 1920;
        project.renderHeight = 1080;
        REQUIRE(engine::project::SaveProjectSettings(*root.AsWritable(), project, engine::project::kDistManifestFile)
                    .IsOk());
    };
    const auto readDist = [&root](engine::project::ProjectSettings& dist)
    {
        REQUIRE(engine::project::LoadProjectSettings(root, dist, engine::project::kDistManifestFile).IsOk());
    };

    // Overriding neither: the project's values ship.
    writeDist();
    editor::ExportPreset plain;
    REQUIRE(editor::ApplyPresetOverrides(dir.AsView(), plain).IsOk());
    {
        engine::project::ProjectSettings dist;
        readDist(dist);
        CHECK(dist.renderWidth == 1920u);
        CHECK(dist.presentMode == engine::project::PresentMode::Vsync); // the project's
    }

    // The window alone: the render size stays the project's.
    editor::ExportPreset handheld;
    handheld.overridesWindow = true;
    handheld.windowWidth = 1280;
    handheld.windowHeight = 800;
    handheld.windowMode = engine::project::WindowMode::Fullscreen;
    handheld.windowResizable = false;
    handheld.presentMode = engine::project::PresentMode::Immediate;
    REQUIRE(editor::ApplyPresetOverrides(dir.AsView(), handheld).IsOk());
    {
        engine::project::ProjectSettings dist;
        readDist(dist);
        CHECK(dist.renderWidth == 1920u);
        CHECK(dist.windowHeight == 800u);
        CHECK(dist.windowMode == engine::project::WindowMode::Fullscreen);
        CHECK_FALSE(dist.windowResizable);
        CHECK(dist.presentMode == engine::project::PresentMode::Immediate);
    }

    // The render size too.
    handheld.overridesRender = true;
    handheld.renderWidth = 640;
    handheld.renderHeight = 400;
    handheld.renderFit = FitMode::IntegerScale;
    writeDist();
    REQUIRE(editor::ApplyPresetOverrides(dir.AsView(), handheld).IsOk());
    {
        engine::project::ProjectSettings dist;
        readDist(dist);
        CHECK(dist.renderWidth == 640u);
        CHECK(dist.renderFit == FitMode::IntegerScale);
        CHECK(dist.orientation == ScreenOrientation::Any); // not overridden: the project's
    }

    // And the orientation: a phone-facing preset holds the game landscape.
    handheld.overridesOrientation = true;
    handheld.orientation = ScreenOrientation::Landscape;
    writeDist();
    REQUIRE(editor::ApplyPresetOverrides(dir.AsView(), handheld).IsOk());
    {
        engine::project::ProjectSettings dist;
        readDist(dist);
        CHECK(dist.orientation == ScreenOrientation::Landscape);
    }

    // The overrides round-trip through export_presets.xml.
    editor::ExportPresetSet set;
    set.presets.PushBack(handheld);
    REQUIRE(editor::SaveExportPresets(*root.AsWritable(), set).IsOk());
    editor::ExportPresetSet loaded;
    REQUIRE(editor::LoadExportPresets(root, loaded).IsOk());
    REQUIRE(loaded.presets.Size() == 1u);
    CHECK(loaded.presets[0].overridesRender);
    CHECK(loaded.presets[0].renderHeight == 400u);
    CHECK(loaded.presets[0].windowMode == engine::project::WindowMode::Fullscreen);
    CHECK(loaded.presets[0].overridesOrientation);
    CHECK(loaded.presets[0].orientation == ScreenOrientation::Landscape);
    NukeTree(dir.AsView());
}

// A preset's quality level becomes the dist's default, the level its player starts at; it must be
// one of the project's levels, or the export refuses it.
TEST_CASE("export: a preset's quality level is the dist's default, when the project lists it")
{
    const String dir = PathJoin(GetTempDirectory().AsView(), u8"scratch_preset_quality_test");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());
    const Guid low{0x81, 0x82};
    const Guid high{0x83, 0x84};
    engine::project::ProjectSettings project;
    project.qualityLevelIds.PushBack(low);
    project.qualityLevelIds.PushBack(high);
    project.defaultQualityId = high;
    const auto writeDist = [&root, &project]()
    {
        REQUIRE(engine::project::SaveProjectSettings(*root.AsWritable(), project, engine::project::kDistManifestFile)
                    .IsOk());
    };
    const auto readDefault = [&root]()
    {
        engine::project::ProjectSettings dist;
        REQUIRE(engine::project::LoadProjectSettings(root, dist, engine::project::kDistManifestFile).IsOk());
        return dist.defaultQualityId;
    };
    const auto readLevelCount = [&root]()
    {
        engine::project::ProjectSettings dist;
        REQUIRE(engine::project::LoadProjectSettings(root, dist, engine::project::kDistManifestFile).IsOk());
        return dist.qualityLevelIds.Size();
    };

    // No level of its own: the project's default ships.
    writeDist();
    editor::ExportPreset desktop;
    desktop.name = String(u8"Desktop");
    CHECK(editor::PresetQualityRefusal(project, desktop).IsEmpty());
    REQUIRE(editor::ApplyPresetOverrides(dir.AsView(), desktop).IsOk());
    CHECK(readDefault() == high);

    // A phone's own level: the dist starts there, with the project's list unchanged.
    editor::ExportPreset phone;
    phone.name = String(u8"Phone");
    phone.qualityLevelId = low;
    CHECK(editor::PresetQualityRefusal(project, phone).IsEmpty());
    REQUIRE(editor::ApplyPresetOverrides(dir.AsView(), phone).IsOk());
    CHECK(readDefault() == low);
    CHECK(readLevelCount() == 2u);

    // A level the project does not list is refused, and the dist is left as it was.
    writeDist();
    editor::ExportPreset stray;
    stray.name = String(u8"Stray");
    stray.qualityLevelId = Guid{0x85, 0x86};
    CHECK(editor::PresetQualityRefusal(project, stray).AsView().Contains(u8"Stray"));
    CHECK(editor::ApplyPresetOverrides(dir.AsView(), stray).Code() == ErrorCode::InvalidArgument);
    CHECK(readDefault() == high);

    // The level round-trips through export_presets.xml.
    editor::ExportPresetSet set;
    set.presets.PushBack(phone);
    REQUIRE(editor::SaveExportPresets(*root.AsWritable(), set).IsOk());
    editor::ExportPresetSet loaded;
    REQUIRE(editor::LoadExportPresets(root, loaded).IsOk());
    REQUIRE(loaded.presets.Size() == 1u);
    CHECK(loaded.presets[0].qualityLevelId == low);
    NukeTree(dir.AsView());
}

// Every field a preset editor sets is described by ExportPreset's reflection rather than a
// hand-written list: each is labelled, and the sizes carry their ranges.
TEST_CASE("export: a preset describes its fields through reflection")
{
    editor::RegisterExportPresetReflection();
    const TypeInfo& type = TypeOf<editor::ExportPreset>();
    usize labelled = 0;
    for (const PropertyInfo& property : Properties(type))
    {
        CAPTURE(property.name);
        CHECK(engine::project::SettingAttribute(property, foundation::settings::kSettingLabelAttribute) != nullptr);
        ++labelled;
    }
    CHECK(labelled == 32u);
    const PropertyInfo* files = FindProperty(type, "additionalFiles");
    REQUIRE(files != nullptr);
    CHECK(IsContainer(*files->type));
    const PropertyInfo* mode = FindProperty(type, "windowMode");
    REQUIRE(mode != nullptr);
    CHECK(EnumeratorCount(*mode->type) == 3u);
    const PropertyInfo* fit = FindProperty(type, "renderFit");
    REQUIRE(fit != nullptr);
    CHECK(EnumeratorCount(*fit->type) == 4u);
    CHECK(FindAttribute(*FindProperty(type, "windowWidth"), u8"range") != nullptr);
    // The Android app's fields are an Android64 preset's alone; the others are every platform's.
    for (const char* field : {"androidApplicationId", "androidVersionCode", "androidVersionName", "androidLabel",
                              "androidIcon", "androidPackage", "androidKeystore", "androidKeyAlias"})
    {
        CAPTURE(field);
        const PropertyInfo* property = FindProperty(type, field);
        REQUIRE(property != nullptr);
        const String* only = engine::project::SettingAttribute(*property, editor::kPresetPlatformAttribute);
        REQUIRE(only != nullptr);
        CHECK(*only == u8"Android64");
    }
    CHECK(engine::project::SettingAttribute(*FindProperty(type, "name"), editor::kPresetPlatformAttribute) == nullptr);
    CHECK(EnumeratorCount(*FindProperty(type, "androidPackage")->type) == 3u);

    // Reading a field through it reads the preset.
    editor::ExportPreset preset;
    preset.platform = String(u8"Linux64");
    const PropertyInfo* platform = FindProperty(type, "platform");
    REQUIRE(platform != nullptr);
    CHECK(*static_cast<const String*>(platform->address(Instance(&preset, &type))) == StringView(u8"Linux64"));
}

TEST_CASE("export: an Android application id is two or more parts of letters, digits and '_'")
{
    CHECK(editor::CheckAndroidApplicationId(u8"com.studio.game").IsEmpty());
    CHECK(editor::CheckAndroidApplicationId(u8"org.my_studio.Game2").IsEmpty());
    CHECK_FALSE(editor::CheckAndroidApplicationId(u8"").IsEmpty());
    CHECK_FALSE(editor::CheckAndroidApplicationId(u8"game").IsEmpty());          // one part
    CHECK_FALSE(editor::CheckAndroidApplicationId(u8"com..game").IsEmpty());     // an empty part
    CHECK_FALSE(editor::CheckAndroidApplicationId(u8"com.studio.").IsEmpty());   // a trailing dot
    CHECK_FALSE(editor::CheckAndroidApplicationId(u8"com.2studio").IsEmpty());   // a part's first is a digit
    CHECK_FALSE(editor::CheckAndroidApplicationId(u8"com.my-studio").IsEmpty()); // '-'
}

TEST_CASE("export: preset set round-trips through export_presets.xml")
{
    const String dir = PathJoin(GetTempDirectory().AsView(),
                                u8"scratch_presets_test");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    // An absent file gives NotFound, so callers know to fall back to defaults.
    {
        editor::ExportPresetSet loaded;
        CHECK_FALSE(editor::LoadExportPresets(root, loaded).IsOk());
    }

    // The built-in default names the host platform and leaves templateId blank (resolve by platform).
    editor::ExportPresetSet defaults;
    editor::DefaultExportPresets(defaults);
    REQUIRE(defaults.presets.Size() == 1u);
    CHECK(defaults.presets[0].platform == GetHostPlatformName());
    CHECK(defaults.presets[0].templateId.IsEmpty());

    // Author a two-preset set (one blank-template, one explicit-template with extra files) and save it.
    editor::ExportPresetSet out;
    editor::ExportPreset a;
    a.name = String(u8"Linux Desktop");
    a.platform = String(u8"Linux64");
    a.outputSubdir = String(u8"Linux64");
    editor::ExportPreset b;
    b.name = String(u8"Windows Desktop");
    b.platform = String(u8"Win64");
    b.config = String(u8"RelWithDebInfo");
    b.stageSymbols = true;
    b.pruneToReachable = true;
    b.includeShaderSource = true;
    b.templateId = String(TEMPLATE_ID_PREFIX u8"-win64-0.1.0");
    b.playerName = String(u8"MyGame.exe");
    b.outputSubdir = String(u8"Win64");
    b.additionalFiles.PushBack(String(u8"icon.ico"));
    b.additionalFiles.PushBack(String(u8"config.xml"));
    editor::ExportPreset c;
    c.name = String(u8"Android");
    c.platform = String(u8"Android64");
    c.androidApplicationId = String(u8"com.studio.game");
    c.androidVersionCode = 12;
    c.androidVersionName = String(u8"1.2");
    c.androidLabel = String(u8"The Game");
    c.androidIcon = String(u8"Branding/icon.png");
    c.androidPackage = editor::AndroidPackage::Both;
    c.androidKeystore = String(u8"/keys/release.jks");
    c.androidKeyAlias = String(u8"upload");
    out.presets.PushBack(Move(a));
    out.presets.PushBack(Move(b));
    out.presets.PushBack(Move(c));
    REQUIRE(editor::SaveExportPresets(*root.AsWritable(), out).IsOk());

    // Load back and check every field survived, including the additionalFiles array and lookup.
    editor::ExportPresetSet loaded;
    REQUIRE(editor::LoadExportPresets(root, loaded).IsOk());
    REQUIRE(loaded.presets.Size() == 3u);
    CHECK(loaded.presets[0].name == u8"Linux Desktop");
    CHECK(loaded.presets[0].androidVersionCode == 1u); // the Android fields' defaults
    CHECK(loaded.presets[0].androidVersionName == u8"1.0");
    CHECK(loaded.presets[0].androidPackage == editor::AndroidPackage::Apk);
    CHECK(loaded.presets[0].templateId.IsEmpty());
    CHECK(loaded.presets[0].playerName.IsEmpty());

    CHECK_FALSE(loaded.presets[0].pruneToReachable); // default (unset) stays false
    CHECK_FALSE(loaded.presets[0].includeShaderSource); // no shader source by default

    const editor::ExportPreset* win = loaded.Find(u8"Windows Desktop");
    REQUIRE(win != nullptr);
    CHECK(win->platform == u8"Win64");
    CHECK(win->config == u8"RelWithDebInfo"); // config axis round-trips
    CHECK(win->stageSymbols);                 // symbols opt-in round-trips
    CHECK(win->pruneToReachable);             // pruning opt-in round-trips
    CHECK(win->includeShaderSource);          // keeping shader source round-trips
    CHECK(win->templateId == TEMPLATE_ID_PREFIX u8"-win64-0.1.0");
    CHECK(win->playerName == u8"MyGame.exe");
    REQUIRE(win->additionalFiles.Size() == 2u);
    CHECK(win->additionalFiles[0] == u8"icon.ico");
    CHECK(win->additionalFiles[1] == u8"config.xml");
    CHECK(loaded.Find(u8"nope") == nullptr);
    const editor::ExportPreset* android = loaded.Find(u8"Android");
    REQUIRE(android != nullptr);
    CHECK(android->androidApplicationId == u8"com.studio.game");
    CHECK(android->androidVersionCode == 12u);
    CHECK(android->androidVersionName == u8"1.2");
    CHECK(android->androidLabel == u8"The Game");
    CHECK(android->androidIcon == u8"Branding/icon.png");
    CHECK(android->androidPackage == editor::AndroidPackage::Both);
    CHECK(android->androidKeystore == u8"/keys/release.jks");
    CHECK(android->androidKeyAlias == u8"upload");

    NukeTree(dir.AsView());
}

namespace
{
    String TempDir(StringView leaf)
    {
        return PathJoin(GetTempDirectory().AsView(), leaf);
    }
    void SaveText(foundation::vfs::NativeFileSystem& fs, StringView name, StringView text)
    {
        (void)fs.AsWritable()->Save(
            name, Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size()));
    }

    // A scene and prefab reference scanner for the pruning tests (like the CLI's MakeSceneScanner,
    // with only the manager these tests use). It loads the instance, resolves its Refs through a
    // factory-less ResourceManager so every bound id lands in CollectUnresolved, and reads back the
    // parked prefab instances (the scene -> prefab -> asset chain).
    editor::SceneReferenceScanner MakePruningScanner()
    {
        return [](foundation::content::Instance& instance, foundation::content::ContentDatabase& db,
                  editor::SceneReferences& out)
        {
            scene::Scene scene{DefaultAllocator()};
            scene.AddSystem<engine::render::MeshComponentManager>();
            if (!scene::LoadScene(instance, scene).IsOk())
            {
                return;
            }
            foundation::resource::ResourceManager collector(foundation::core::DefaultAllocator(), db);
            scene::ResolveSceneResources(scene, collector);
            collector.CollectUnresolved(out.resources);
            scene.ForEachPendingPrefabInstance([&out](scene::Scene::PendingPrefabInstance& pending)
                                               { out.prefabs.PushBack(pending.prefabId); });
        };
    }

    // Author a cube StaticMeshAsset under `group` and return its guid.
    Guid AuthorMesh(foundation::content::Group& group, StringView name)
    {
        foundation::content::Instance* inst =
            group.CreateInstance(name, pipeline::StaticMeshAsset::StaticType());
        REQUIRE(inst != nullptr);
        pipeline::StaticMeshAsset asset;
        pipeline::MeshImporter::Import(*geometry::Primitives::Cube(DefaultAllocator(), 2.0f), asset);
        REQUIRE(pipeline::WriteMeshAsset(*inst, asset).IsOk());
        return inst->Id();
    }

    // A minimal host export template in `toolDir` (a fake player and no sidecars). Returns a
    // preset targeting it (a blank templateId resolves by host platform).
    void SetupHostTemplate(StringView toolDir, editor::TemplateRegistry& registry)
    {
        REQUIRE(CreateDirectory(toolDir));
        foundation::vfs::NativeFileSystem toolFs(toolDir, foundation::core::DefaultAllocator());
        SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
        registry.Refresh(StringView{}, nullptr, toolDir, &toolFs);
    }
}

TEST_CASE("export: template.xml round-trips + host synthesis reads its runtime-libs")
{
    const String dir = TempDir(u8"scratch_template_test");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    // template.xml round-trip, including the (platform, config) axis: config, compiler and symbols[].
    editor::ExportTemplate t;
    t.id = String(TEMPLATE_ID_PREFIX u8"-win64-release-0.1.0");
    t.name = String(u8"Windows Desktop Release 0.1.0");
    t.platform = String(u8"Win64");
    t.config = String(u8"Release");
    t.compiler = String(u8"MSVC");
    t.engineVersion = String(u8"0.1.0");
    t.playerBinary = String(u8"Player.exe");
    t.sidecars.PushBack(String(u8"SDL3.dll"));
    t.sidecars.PushBack(String(u8"dxcompiler.dll"));
    t.symbols.PushBack(String(u8"Player.pdb"));
    REQUIRE(editor::SaveTemplateManifest(*root.AsWritable(), t).IsOk());

    editor::ExportTemplate loaded;
    REQUIRE(editor::LoadTemplateManifest(root, loaded).IsOk());
    CHECK(loaded.id == TEMPLATE_ID_PREFIX u8"-win64-release-0.1.0");
    CHECK(loaded.platform == u8"Win64");
    CHECK(loaded.config == u8"Release");
    CHECK(loaded.compiler == u8"MSVC");
    CHECK(loaded.playerBinary == u8"Player.exe");
    REQUIRE(loaded.sidecars.Size() == 2u);
    CHECK(loaded.sidecars[0] == u8"SDL3.dll");
    CHECK(loaded.sidecars[1] == u8"dxcompiler.dll");
    REQUIRE(loaded.symbols.Size() == 1u);
    CHECK(loaded.symbols[0] == u8"Player.pdb");

    // Host synthesis: id, platform, config and player from the host; sidecars from
    // "<player>.runtime-libs".
    SaveText(root, u8"Player.runtime-libs", u8"SDL3.dll\r\n\n  dxil.dll  \n");
    editor::ExportTemplate host;
    editor::SynthesizeHostTemplate(dir.AsView(), &root, host);
    CHECK(host.isHost);
    CHECK(host.platform == GetHostPlatformName());
    CHECK(host.config == GetBuildConfigName()); // the config that built this test binary
    // Host id carries the config: "host-<platform>-<config>".
    String expectedId(u8"host-");
    expectedId += GetHostPlatformName();
    expectedId += u8"-";
    expectedId += GetBuildConfigName();
    CHECK(host.id == expectedId.AsView());
    CHECK(host.playerBinary == GetExecutableName(u8"Player"));
    CHECK(host.directory == dir);
    REQUIRE(host.sidecars.Size() == 2u); // blank line skipped, CR and spaces trimmed
    CHECK(host.sidecars[0] == u8"SDL3.dll");
    CHECK(host.sidecars[1] == u8"dxil.dll");

    NukeTree(dir.AsView());
}

TEST_CASE("export: a v1 template.xml (another data version) is REFUSED, not defaulted")
{
    const String dir = TempDir(u8"scratch_template_v1_refused");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    // A hand-written v1 manifest: the old schema (dataVersion 1, no config, compiler or symbols).
    // The reader accepts only the current data version, so a stale template fails to load and
    // has to be re-created by its build.
    const StringView v1 = u8"<root>"
                          u8"<array name=\"dataVersions\" count=\"1\">"
                          u8"<u64 name=\"type\">0</u64><u32 name=\"version\">1</u32>"
                          u8"</array>"
                          u8"<string name=\"id\">sample-legacy</string>"
                          u8"<string name=\"name\">Legacy</string>"
                          u8"<string name=\"platform\">Win64</string>"
                          u8"<string name=\"engineVersion\">0.1.0</string>"
                          u8"<string name=\"playerBinary\">Player.exe</string>"
                          u8"<array name=\"sidecars\" count=\"1\"><string>SDL3.dll</string></array>"
                          u8"<string name=\"notes\"></string>"
                          u8"</root>";
    SaveText(root, u8"template.xml", v1);

    editor::ExportTemplate loaded;
    CHECK_FALSE(editor::LoadTemplateManifest(root, loaded).IsOk());

    NukeTree(dir.AsView());
}

TEST_CASE("export: template registry resolves by id, by platform, and host-falls-back")
{
    const String rootDir = TempDir(u8"scratch_templates_root");
    const String hostDir = TempDir(u8"scratch_host_tooldir");
    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(hostDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), u8"foreign-template").AsView()));

    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem hostFs(hostDir.AsView(), foundation::core::DefaultAllocator());

    // One imported template for a non-host platform, so the host-fallback check below is valid on
    // every host: if the import shared the host platform it would out-rank the synthesized host
    // (that branch has its own test). Pick whichever of Win64/Linux64 is not the current host.
    const StringView hostPlatform = GetHostPlatformName();
    const String foreignPlatform =
        (hostPlatform == StringView(u8"Win64")) ? String(u8"Linux64") : String(u8"Win64");

    editor::ExportTemplate foreign;
    foreign.id = String(TEMPLATE_ID_PREFIX u8"-foreign-0.1.0");
    foreign.platform = foreignPlatform;
    foreign.playerBinary = String(u8"Player");
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), foreign,
                                         u8"foreign-template/template.xml")
                .IsOk());

    editor::TemplateRegistry reg;
    reg.Refresh(rootDir.AsView(), &rootFs, hostDir.AsView(), &hostFs);
    CHECK(reg.Count() == 2u); // imported foreign and synthesized host

    // Explicit id.
    const editor::ExportTemplate* byId = reg.FindById(TEMPLATE_ID_PREFIX u8"-foreign-0.1.0");
    REQUIRE(byId != nullptr);
    CHECK(byId->directory == PathJoin(rootDir.AsView(), u8"foreign-template"));

    // By (platform, config): the imported (Release) template answers its own platform; the host
    // platform falls back to the synthesized host template (whatever config built this binary).
    CHECK(reg.FindBy(foreignPlatform.AsView(), u8"Release") == byId);
    CHECK(reg.FindBy(foreignPlatform.AsView(), u8"") == byId); // empty config means Release
    const editor::ExportTemplate* hostT = reg.FindBy(hostPlatform, GetBuildConfigName());
    REQUIRE(hostT != nullptr);
    CHECK(hostT->isHost);

    // Resolve a preset: a blank id by (platform, config), an explicit id, and no match (null).
    editor::ExportPreset p;
    p.platform = foreignPlatform; // blank config -> Release, which the imported foreign template is
    CHECK(reg.Resolve(p) == byId); // blank templateId -> by (platform, config)
    p.templateId = String(TEMPLATE_ID_PREFIX u8"-foreign-0.1.0");
    CHECK(reg.Resolve(p) == byId); // explicit id
    editor::ExportPreset none;
    none.platform = String(u8"Nonexistent64");
    CHECK(reg.Resolve(none) == nullptr);

    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
}

TEST_CASE("export: an imported template out-ranks the synthesized host for the host platform")
{
    const String rootDir = TempDir(u8"scratch_templates_hostwin");
    const String hostDir = TempDir(u8"scratch_host_tooldir2");
    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(hostDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), u8"host-template").AsView()));

    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem hostFs(hostDir.AsView(), foundation::core::DefaultAllocator());

    // An imported template for the same platform and config as this host build, so the exact-match
    // pass returns both, and the imported (non-host) bundle must win the tiebreak.
    editor::ExportTemplate imported;
    imported.id = String(TEMPLATE_ID_PREFIX u8"-host-import");
    imported.platform = String(GetHostPlatformName());
    imported.config = String(GetBuildConfigName());
    imported.playerBinary = String(u8"Player");
    REQUIRE(
        editor::SaveTemplateManifest(*rootFs.AsWritable(), imported, u8"host-template/template.xml")
            .IsOk());

    editor::TemplateRegistry reg;
    reg.Refresh(rootDir.AsView(), &rootFs, hostDir.AsView(), &hostFs);
    CHECK(reg.Count() == 2u); // imported and synthesized host (same platform)

    // FindBy prefers the real imported bundle over the synthesized host template (platform-only
    // fallback: the imported template has no config, which means Release, and outranks the host).
    const editor::ExportTemplate* byPlatform =
        reg.FindBy(GetHostPlatformName(), GetBuildConfigName());
    REQUIRE(byPlatform != nullptr);
    CHECK_FALSE(byPlatform->isHost);
    CHECK(byPlatform->id == TEMPLATE_ID_PREFIX u8"-host-import");

    // The synthesized host template is still present, reachable by its "host-<platform>-<config>" id.
    String hostId(u8"host-");
    hostId += GetHostPlatformName();
    hostId += u8"-";
    hostId += GetBuildConfigName();
    const editor::ExportTemplate* host = reg.FindById(hostId.AsView());
    REQUIRE(host != nullptr);
    CHECK(host->isHost);

    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
}

TEST_CASE("export: ExportOne stages the resolved template's player + sidecars alongside content")
{
    const String projectDir = TempDir(u8"scratch_exportone_proj");
    const String toolDir = TempDir(u8"scratch_exportone_tool");
    const String outRoot = TempDir(u8"scratch_exportone_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    // A minimal (asset-less) project is enough for the content pipeline; the driver test is about
    // the player and sidecar staging on top of it.
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"ExportOneTest", {}, {}).IsOk()); // no language: the fake template has none
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(project->SaveSettings().IsOk());

    // Fake host tool dir: a "player", its runtime-libs listing one sidecar, and the sidecar file.
    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    SaveText(toolFs, u8"Player.runtime-libs", u8"libfoo.so\n");
    SaveText(toolFs, u8"libfoo.so", u8"foo\n");

    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs); // host template only

    editor::ExportPreset preset;
    preset.name = String(u8"Host Build");
    preset.platform = String(GetHostPlatformName()); // -> the host template
    preset.outputSubdir = String(u8"host");

    pipeline::BuilderRegistry builders{DefaultAllocator()}; // no assets, so no builders needed
    editor::ExportResult result;
    REQUIRE(
        editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result)
            .IsOk());

    // The dist carries the player, the sidecar, and the content (Content.pak and player.xml).
    foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(distFs.Exists(GetExecutableName(u8"Player").AsView()));
    CHECK(distFs.Exists(u8"libfoo.so"));
    CHECK(distFs.Exists(u8"Content.pak"));
    CHECK(distFs.Exists(u8"player.xml"));
    // The engine data tree the player's data-root discovery finds beside it: the marker and the
    // cooked pack at the layout every executable reads (Data/Engine/Shaders/shaders.dpak).
    CHECK(distFs.Exists(u8"Data/.dataroot"));
    CHECK(distFs.Exists(u8"Data/Engine/Shaders/shaders.dpak"));
    CHECK(foundation::vfs::IsDataRoot(PathJoin(result.outputDir.AsView(), u8"Data").AsView()));
    CHECK(result.filesStaged == 4u); // player, pack, marker and one sidecar (no additionalFiles)
    // The host template is stamped with this build's engine version, so no soft-mismatch warning.
    CHECK(result.engineVersionWarning.IsEmpty());

    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: ExportOne with contentOnly stages the content and the shader pack, needing no template")
{
    const String projectDir = TempDir(u8"scratch_exportone_content_proj");
    const String outRoot = TempDir(u8"scratch_exportone_content_out");
    NukeTree(projectDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"ContentOnlyTest", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(project->SaveSettings().IsOk());

    editor::TemplateRegistry registry; // no templates at all: a content export needs none
    editor::ExportPreset preset;
    preset.name = String(u8"Android");
    preset.platform = String(u8"Android64");
    preset.outputSubdir = String(u8"android");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result,
                              {}, true, nullptr, nullptr, nullptr, {}, /*contentOnly*/ true)
                .IsOk());

    // What the game reads, and no player: the platform's one pak, the settings and the shader pack.
    foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), DefaultAllocator());
    CHECK(distFs.Exists(u8"Content.pak"));
    CHECK(distFs.Exists(u8"player.xml"));
    CHECK(distFs.Exists(u8"Data/Engine/Shaders/shaders.dpak"));
    CHECK_FALSE(distFs.Exists(GetExecutableName(u8"Player").AsView()));
    CHECK(result.playerReason.IsEmpty());
    // Its content is cooked for the platform's target, beside the host's Cooked/.
    CHECK(DirectoryExists(PathJoin(projectDir.AsView(), u8"Cooked-android").AsView()));

    // Without contentOnly the same preset needs a template, and there is none.
    CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false).IsOk());

    NukeTree(projectDir.AsView());
    NukeTree(outRoot.AsView());
}

namespace
{
    // An environment variable set for a scope and put back after it.
    struct ScopedVariable
    {
        String name;
        Optional<String> was;
        ScopedVariable(StringView variable, StringView value)
            : name(variable), was(GetEnvironmentVariable(variable))
        {
            (void)SetEnvironmentVariable(variable, value);
        }
        ~ScopedVariable() { (void)SetEnvironmentVariable(name.AsView(), was.HasValue() ? was->AsView() : StringView{}); }
    };

    // An Android template on disk: the player library, the notices and a Gradle project whose
    // wrapper (`gradlew`, the given script) stands in for Gradle.
    void FakeAndroidTemplate(editor::ExportTemplate& tmpl, StringView dir, StringView config, StringView gradlew)
    {
        NukeTree(dir);
        REQUIRE(CreateDirectories(PathJoin(dir, u8"android/app").AsView()));
        foundation::vfs::NativeFileSystem fs(dir, DefaultAllocator());
        SaveText(fs, u8"libPlayer.so", u8"ELF");
        SaveText(fs, u8"THIRD-PARTY-NOTICES.txt", u8"notices");
        SaveText(fs, u8"android/settings.gradle", u8"// settings");
        SaveText(fs, u8"android/app/build.gradle", u8"// app");
        SaveText(fs, u8"android/gradlew", gradlew);
        tmpl.id = String(u8"android-test");
        tmpl.platform = String(u8"Android64");
        tmpl.config = String(config);
        tmpl.playerBinary = String(u8"libPlayer.so");
        tmpl.directory = String(dir);
        for (StringView sidecar : {StringView(u8"THIRD-PARTY-NOTICES.txt"), StringView(u8"android/settings.gradle"),
                                   StringView(u8"android/app/build.gradle"), StringView(u8"android/gradlew")})
        {
            tmpl.sidecars.PushBack(String(sidecar));
        }
        REQUIRE(editor::SaveTemplateManifest(*fs.AsWritable(), tmpl).IsOk());
    }

    // A registry of the templates under `root` (each in a folder of its own), and no host one that
    // matters (`root` again as the host's folder, which holds no player).
    void ReadTemplates(editor::TemplateRegistry& registry, StringView root)
    {
        foundation::vfs::NativeFileSystem rootFs(root, DefaultAllocator());
        registry.Refresh(root, &rootFs, root, &rootFs);
    }
}

TEST_CASE("export: an Android preset is checked before anything cooks")
{
    const String projectDir = TempDir(u8"scratch_android_check_proj");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"AndroidCheck", {}, {}).IsOk()); // no language: the fake template has none
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    foundation::vfs::NativeFileSystem fs(projectDir.AsView(), DefaultAllocator());
    const String sdk = TempDir(u8"scratch_android_check_sdk");
    REQUIRE(CreateDirectories(sdk.AsView()));
    ScopedVariable home(u8"ANDROID_HOME", sdk.AsView());
    ScopedVariable password(u8"ANDROID_KEYSTORE_PASSWORD", u8"");

    editor::ExportPreset preset;
    preset.name = String(u8"Android");
    preset.platform = String(u8"Android64");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"application id"));
    preset.androidApplicationId = String(u8"com.studio.game");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).IsEmpty());

    preset.androidIcon = String(u8"icon.jpg");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"not a PNG"));
    preset.androidIcon = String(u8"icon.png");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"not in the project"));
    SaveText(fs, u8"icon.png", u8"png");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).IsEmpty());

    // A keystore: there, with its key's alias, and its password in the environment.
    preset.androidKeystore = String(u8"release.jks");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"is not there"));
    SaveText(fs, u8"release.jks", u8"keys");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"alias"));
    preset.androidKeyAlias = String(u8"upload");
    CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"ANDROID_KEYSTORE_PASSWORD"));
    {
        ScopedVariable given(u8"ANDROID_KEYSTORE_PASSWORD", u8"secret");
        CHECK(editor::CheckAndroidExport(*project, preset, nullptr).IsEmpty());
    }
    preset.androidKeystore.Clear();

    // The SDK Gradle needs.
    {
        ScopedVariable none(u8"ANDROID_HOME", PathJoin(sdk.AsView(), u8"missing").AsView());
        CHECK(editor::CheckAndroidExport(*project, preset, nullptr).AsView().Contains(u8"ANDROID_HOME"));
    }

    // A template carrying no app project.
    editor::ExportTemplate bare;
    bare.id = String(u8"bare");
    bare.sidecars.PushBack(String(u8"THIRD-PARTY-NOTICES.txt"));
    CHECK(editor::CheckAndroidExport(*project, preset, &bare).AsView().Contains(u8"no Android app project"));

    // ExportOne refuses such a preset before it cooks: no Cooked-android appears.
    const String templates = TempDir(u8"scratch_android_check_templates");
    NukeTree(templates.AsView());
    editor::ExportTemplate tmpl;
    FakeAndroidTemplate(tmpl, PathJoin(templates.AsView(), u8"android-test").AsView(), u8"Release", u8"#!/bin/sh\n");
    editor::TemplateRegistry registry;
    ReadTemplates(registry, templates.AsView());
    preset.templateId = String(u8"android-test");
    preset.androidApplicationId = String(u8"game");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult result;
    CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, TempDir(u8"scratch_android_check_out").AsView(),
                                  TestDataRoot(), false, &result)
                    .IsOk());
    CHECK(result.refusal.AsView().Contains(u8"application id"));
    CHECK_FALSE(DirectoryExists(PathJoin(projectDir.AsView(), u8"Cooked-android").AsView()));

    // A native export whose template does not carry the project's plugins (this one carries none): the
    // player is built for the app, which needs the NDK, refused before anything cooks when there is none.
    {
        ScopedVariable noNdk(u8"ANDROID_NDK_HOME", u8"");
        preset.androidApplicationId = String(u8"com.studio.game");
        preset.kind = editor::ExportKind::Native;
        (void)project->Settings().EnablePlugin(u8"dialogue");
        result = editor::ExportResult{};
        CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, TempDir(u8"scratch_android_check_out").AsView(),
                                      TestDataRoot(), false, &result)
                        .IsOk());
        CHECK(result.refusal.AsView().Contains(u8"Android NDK"));
        CHECK(result.refusal.AsView().Contains(u8"does not carry plugin 'dialogue'"));
        CHECK_FALSE(DirectoryExists(PathJoin(projectDir.AsView(), u8"Cooked-android").AsView()));
    }

    NukeTree(projectDir.AsView());
    NukeTree(sdk.AsView());
    NukeTree(templates.AsView());
}

TEST_CASE("export: an Android app is staged for Gradle and given the preset's values")
{
    const String projectDir = TempDir(u8"scratch_android_stage_proj");
    const String templateDir = TempDir(u8"scratch_android_stage_template");
    const String contentDir = TempDir(u8"scratch_android_stage_content");
    const String dataRoot = TempDir(u8"scratch_android_stage_data");
    NukeTree(projectDir.AsView());
    NukeTree(contentDir.AsView());
    NukeTree(dataRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Stage Test", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    foundation::vfs::NativeFileSystem projectFs(projectDir.AsView(), DefaultAllocator());
    SaveText(projectFs, u8"Branding/icon.png", u8"png");

    editor::ExportTemplate tmpl;
    FakeAndroidTemplate(tmpl, templateDir.AsView(), u8"RelWithDebInfo", u8"#!/bin/sh\n");
    REQUIRE(CreateDirectories(PathJoin(contentDir.AsView(), u8"Data/Engine/Shaders").AsView()));
    foundation::vfs::NativeFileSystem contentFs(contentDir.AsView(), DefaultAllocator());
    SaveText(contentFs, u8"Content.pak", u8"pak");
    SaveText(contentFs, u8"player.xml", u8"<root/>");
    SaveText(contentFs, u8"export-report.txt", u8"report");
    SaveText(contentFs, u8"Data/Engine/Shaders/shaders.dpak", u8"dpak");
    REQUIRE(CreateDirectories(PathJoin(dataRoot.AsView(), u8"Engine/Fonts").AsView()));
    REQUIRE(CreateDirectories(PathJoin(dataRoot.AsView(), u8"Engine/Shaders").AsView()));
    foundation::vfs::NativeFileSystem dataFs(dataRoot.AsView(), DefaultAllocator());
    SaveText(dataFs, u8"Engine/Fonts/face.ttf", u8"ttf");
    SaveText(dataFs, u8"Engine/Shaders/source.hlsl", u8"hlsl");

    editor::ExportPreset preset;
    preset.name = String(u8"Phone");
    preset.platform = String(u8"Android64");
    preset.androidApplicationId = String(u8"com.studio.stage");
    preset.androidVersionCode = 7;
    preset.androidVersionName = String(u8"2.1");
    preset.androidIcon = String(u8"Branding/icon.png");
    preset.overridesOrientation = true;
    preset.orientation = ScreenOrientation::Landscape;
    const String work = editor::AndroidWorkDir(*project, preset);
    CHECK(work.AsView().EndsWith(u8".cache/android/Phone"));
    REQUIRE(editor::StageAndroidApp(*project, preset, tmpl, contentDir.AsView(), dataRoot.AsView(), work.AsView()).IsOk());

    foundation::vfs::NativeFileSystem workFs(work.AsView(), DefaultAllocator());
    CHECK(workFs.Exists(u8"project/settings.gradle"));
    CHECK(workFs.Exists(u8"project/app/build.gradle"));
    CHECK(workFs.Exists(u8"project/gradlew"));
    CHECK(workFs.Exists(u8"staged/jniLibs/arm64-v8a/libmain.so"));
    CHECK(workFs.Exists(u8"staged/assets/Game/Content.pak"));
    CHECK(workFs.Exists(u8"staged/assets/Game/player.xml"));
    CHECK_FALSE(workFs.Exists(u8"staged/assets/Game/export-report.txt"));
    CHECK_FALSE(workFs.Exists(u8"staged/assets/Game/Data"));
    CHECK(workFs.Exists(u8"staged/assets/Data/Engine/Shaders/shaders.dpak"));
    CHECK(workFs.Exists(u8"staged/assets/Data/Engine/Fonts/face.ttf"));
    CHECK_FALSE(workFs.Exists(u8"staged/assets/Data/Engine/Shaders/source.hlsl")); // the pack stands in for them
    CHECK(workFs.Exists(u8"staged/assets/THIRD-PARTY-NOTICES.txt"));
    CHECK(workFs.Exists(u8"staged/res/mipmap-xxxhdpi/ic_launcher.png"));

    // Gradle's arguments: the preset's values, and a release APK from a release template.
    const auto has = [](const Array<String>& args, StringView arg)
    {
        for (const String& a : args)
        {
            if (a.AsView() == arg)
            {
                return true;
            }
        }
        return false;
    };
    Array<String> args = editor::AndroidGradleArguments(*project, preset, tmpl, work.AsView());
    CHECK(has(args, u8"-PengineApplicationId=com.studio.stage"));
    CHECK(has(args, u8"-PengineVersionCode=7"));
    CHECK(has(args, u8"-PengineVersionName=2.1"));
    CHECK(has(args, u8"-PengineLabel=Stage Test")); // the project's name when the preset gives none
    CHECK(has(args, u8"-PengineOrientation=userLandscape"));
    CHECK(has(args, u8"assembleRelease"));
    CHECK_FALSE(has(args, u8"bundleRelease"));
    CHECK_FALSE(has(args, u8"-PengineKeyAlias="));
    preset.androidPackage = editor::AndroidPackage::Both;
    preset.androidLabel = String(u8"Stage");
    preset.androidKeystore = String(u8"keys/release.jks");
    preset.androidKeyAlias = String(u8"upload");
    preset.overridesOrientation = false;
    args = editor::AndroidGradleArguments(*project, preset, tmpl, work.AsView());
    CHECK(has(args, u8"assembleRelease"));
    CHECK(has(args, u8"bundleRelease"));
    CHECK(has(args, u8"-PengineLabel=Stage"));
    CHECK(has(args, u8"-PengineOrientation=fullUser")); // the project's: any
    CHECK(has(args, Format(u8"-PengineKeystore={}", PathJoin(projectDir.AsView(), u8"keys/release.jks")).AsView()));
    CHECK(has(args, u8"-PengineKeyAlias=upload"));
    preset.androidPackage = editor::AndroidPackage::Bundle;
    editor::ExportTemplate debugTemplate;
    FakeAndroidTemplate(debugTemplate, templateDir.AsView(), u8"Debug", u8"#!/bin/sh\n");
    args = editor::AndroidGradleArguments(*project, preset, debugTemplate, work.AsView());
    CHECK(has(args, u8"bundleDebug"));
    CHECK_FALSE(has(args, u8"assembleDebug"));

    // A second staging replaces what the first staged.
    preset.androidIcon.Clear();
    REQUIRE(editor::StageAndroidApp(*project, preset, tmpl, contentDir.AsView(), dataRoot.AsView(), work.AsView()).IsOk());
    CHECK_FALSE(workFs.Exists(u8"staged/res/mipmap-xxxhdpi/ic_launcher.png"));

    // A player the export built: it is the app's libmain.so, and the libraries built beside it (the C#
    // runtime it links) go with it under their own names; nothing else of its folder does.
    const String builtDir = TempDir(u8"scratch_android_stage_built");
    NukeTree(builtDir.AsView());
    foundation::vfs::NativeFileSystem builtFs(builtDir.AsView(), DefaultAllocator());
    SaveText(builtFs, u8"libGamePlayer.so", u8"built player");
    SaveText(builtFs, u8"libEngine.Runtime.so", u8"csharp runtime");
    SaveText(builtFs, u8"GamePlayer.plugins", u8"list");
    REQUIRE(editor::StageAndroidApp(*project, preset, tmpl, contentDir.AsView(), dataRoot.AsView(), work.AsView(),
                                    PathJoin(builtDir.AsView(), u8"libGamePlayer.so").AsView())
                .IsOk());
    const Result<Array<byte>> staged = ReadFile(PathJoin(work.AsView(), u8"staged/jniLibs/arm64-v8a/libmain.so").AsView());
    REQUIRE(staged.HasValue());
    CHECK(StringView(reinterpret_cast<const utf8char*>(staged.Value().Data()), staged.Value().Size()) == StringView(u8"built player"));
    CHECK(workFs.Exists(u8"staged/jniLibs/arm64-v8a/libEngine.Runtime.so"));
    CHECK_FALSE(workFs.Exists(u8"staged/jniLibs/arm64-v8a/libGamePlayer.so"));
    CHECK_FALSE(workFs.Exists(u8"staged/jniLibs/arm64-v8a/GamePlayer.plugins"));
    NukeTree(builtDir.AsView());

    NukeTree(projectDir.AsView());
    NukeTree(templateDir.AsView());
    NukeTree(contentDir.AsView());
    NukeTree(dataRoot.AsView());
}

// The NDK a player is built with: ANDROID_NDK_HOME when it holds one, else the newest version under the
// SDK's ndk/ folder by its numbers (27.10 after 27.9), else none.
TEST_CASE("export: an Android player is built with the NDK the environment names, else the SDK's newest")
{
    const String sdk = TempDir(u8"scratch_android_ndk_sdk");
    NukeTree(sdk.AsView());
    foundation::vfs::NativeFileSystem sdkFs(sdk.AsView(), DefaultAllocator());
    CHECK(editor::FindAndroidNdk({}, sdk.AsView()).IsEmpty());
    CHECK(editor::FindAndroidNdk({}, {}).IsEmpty());
    for (const StringView version : {StringView(u8"27.9.1"), StringView(u8"27.10.0"), StringView(u8"26.3.11579264")})
    {
        SaveText(sdkFs, Format(u8"ndk/{}/build/cmake/android.toolchain.cmake", version).AsView(), u8"# toolchain");
    }
    REQUIRE(CreateDirectories(PathJoin(sdk.AsView(), u8"ndk/99.0.0").AsView())); // no toolchain: not an NDK
    CHECK(editor::FindAndroidNdk({}, sdk.AsView()) == PathJoin(sdk.AsView(), u8"ndk/27.10.0"));
    const String named = PathJoin(sdk.AsView(), u8"ndk/26.3.11579264");
    CHECK(editor::FindAndroidNdk(named.AsView(), sdk.AsView()) == named);
    // A name that holds no NDK is passed over for the SDK's.
    CHECK(editor::FindAndroidNdk(PathJoin(sdk.AsView(), u8"ndk/99.0.0").AsView(), sdk.AsView()) == PathJoin(sdk.AsView(), u8"ndk/27.10.0"));
    NukeTree(sdk.AsView());
}

TEST_CASE("export: an Android app's paths reach Gradle absolute, from a project opened by a relative path")
{
    // Gradle reads a relative path against its own project folder, so the staged folder and the
    // keystore would be looked for under it.
    const String dir(u8"scratch_android_relative_proj");
    NukeTree(dir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), dir.AsView(), u8"Relative", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), dir.AsView());
    REQUIRE(static_cast<bool>(project));
    editor::ExportPreset preset;
    preset.name = String(u8"Phone");
    preset.platform = String(u8"Android64");
    preset.androidKeystore = String(u8"release.jks");
    preset.androidKeyAlias = String(u8"upload");
    const String work = editor::AndroidWorkDir(*project, preset);
    CHECK(PathIsAbsolute(work.AsView()));
    editor::ExportTemplate tmpl;
    tmpl.config = String(u8"Release");
    const String cwd = GetCurrentDirectory();
    for (const String& arg : editor::AndroidGradleArguments(*project, preset, tmpl, work.AsView()))
    {
        if (arg.AsView().StartsWith(u8"-PengineStaged=") || arg.AsView().StartsWith(u8"-PengineKeystore="))
        {
            CAPTURE(arg);
            CHECK(arg.AsView().Contains(cwd.AsView()));
        }
    }
    NukeTree(dir.AsView());
}

#if PLATFORM_LINUX
TEST_CASE("export: an Android preset exports its app through the template's Gradle wrapper")
{
    // The whole export with a stand-in for Gradle: a wrapper that makes the APK where Gradle puts
    // it and writes down the arguments it had.
    const String projectDir = TempDir(u8"scratch_android_export_proj");
    const String templateDir = TempDir(u8"scratch_android_export_template");
    const String outRoot = TempDir(u8"scratch_android_export_out");
    const String sdk = TempDir(u8"scratch_android_export_sdk");
    NukeTree(projectDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(CreateDirectories(sdk.AsView()));
    ScopedVariable home(u8"ANDROID_HOME", sdk.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Sky Test", {}, {}).IsOk()); // no language: the fake template has none
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(project->SaveSettings().IsOk());

    NukeTree(templateDir.AsView());
    const String bundle = PathJoin(templateDir.AsView(), u8"android-test");
    editor::ExportTemplate tmpl;
    FakeAndroidTemplate(
        tmpl, bundle.AsView(), u8"RelWithDebInfo",
        u8"#!/bin/sh\n"
        u8"for a in \"$@\"; do case \"$a\" in -PengineStaged=*) staged=\"${a#-PengineStaged=}\";; esac; done\n"
        u8"mkdir -p \"$staged/gradle/app/outputs/apk/release\"\n"
        u8"echo apk > \"$staged/gradle/app/outputs/apk/release/app-release.apk\"\n"
        u8"printf '%s\\n' \"$@\" > \"$staged/gradle-arguments.txt\"\n");
    const String gradlew = PathJoin(bundle.AsView(), u8"android/gradlew");
    const StringView chmodArgs[] = {u8"+x", gradlew.AsView()};
    REQUIRE(RunProcess(u8"/bin/chmod", Span<const StringView>(chmodArgs, 2)).Ok());
    editor::TemplateRegistry registry;
    ReadTemplates(registry, templateDir.AsView());
    REQUIRE(registry.FindById(u8"android-test") != nullptr);

    editor::ExportPreset preset;
    preset.name = String(u8"Phone");
    preset.platform = String(u8"Android64");
    preset.outputSubdir = String(u8"android");
    preset.templateId = String(u8"android-test");
    preset.androidApplicationId = String(u8"com.studio.sky");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result)
                .IsOk());

    // The dist is the app; the game went inside it.
    foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), DefaultAllocator());
    CHECK(distFs.Exists(u8"Sky-Test.apk"));
    CHECK_FALSE(distFs.Exists(u8"Content.pak"));
    CHECK_FALSE(distFs.Exists(u8"libPlayer.so"));
    const String work = editor::AndroidWorkDir(*project, preset);
    foundation::vfs::NativeFileSystem workFs(work.AsView(), DefaultAllocator());
    CHECK(workFs.Exists(u8"staged/assets/Game/Content.pak"));
    CHECK(workFs.Exists(u8"staged/assets/Game/player.xml"));
    CHECK(workFs.Exists(u8"staged/assets/Data/Engine/Shaders/shaders.dpak"));
    const Result<Array<byte>> said = ReadFile(PathJoin(work.AsView(), u8"staged/gradle-arguments.txt").AsView());
    REQUIRE(said.HasValue());
    const StringView arguments(reinterpret_cast<const utf8char*>(said.Value().Data()), said.Value().Size());
    CHECK(arguments.Contains(u8"-PengineApplicationId=com.studio.sky"));
    CHECK(arguments.Contains(u8"assembleRelease"));
    CHECK(arguments.Contains(u8"--no-daemon"));

    NukeTree(projectDir.AsView());
    NukeTree(templateDir.AsView());
    NukeTree(outRoot.AsView());
    NukeTree(sdk.AsView());
}
#endif

// A project's custom shader ships as bytecode: the export cooks both its stages, every declared
// variant under its entry point, into the dist's shader pack beside the engine's, so a
// compiler-free player draws it; the dist's product carries no HLSL unless the preset keeps it.
// A surface shader is three programs: the dist's pack holds the depth and pick programs' variants
// beside the forward one's, and the dist's product keeps none of their HLSL.
TEST_CASE("export: a surface shader ships its depth and pick programs in the dist pack")
{
    GlobalTypeRegistry().Register(foundation::shaders::ShaderSource::StaticType());
    RegisterSerializable<foundation::shaders::ShaderSource>();
    pipeline::RegisterShaderAsset();
    foundation::shaders::Compiler* probe = nullptr;
    if (!foundation::shaders::createCompiler(foundation::shaders::CompilerDesc{}, probe).IsOk() ||
        probe == nullptr)
    {
        MESSAGE("DXC unavailable; skipping");
        return;
    }
    probe->Destroy();

    const String projectDir = TempDir(u8"scratch_export_surface_proj");
    const String toolDir = TempDir(u8"scratch_export_surface_tool");
    const String outRoot = TempDir(u8"scratch_export_surface_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Waves", {}, {})
                .IsOk());
    UniquePtr<editor::EditorProject> project =
        editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    {
        foundation::vfs::NativeFileSystem sources(project->SourcesRoot().AsView(),
                                                  DefaultAllocator());
        SaveText(sources, u8"waves.hlsl",
                 u8"// surface: lit\n"
                 u8"properties\n{\n    float Height = 0.2;\n}\n"
                 u8"void Surface(SurfaceInput input, inout SurfaceOutput surface) {\n"
                 u8"    surface.albedo = float3(0.1, 0.4, 0.8);\n}\n"
                 u8"void Vertex(inout VertexInput v) {\n"
                 u8"    v.position.y += sin(v.position.x + Time()) * Height;\n}\n");
        pipeline::ShaderAsset asset;
        pipeline::ShaderImporter::Import(u8"waves", u8"waves.hlsl", asset);
        foundation::content::Instance* inst = project->SourceDb().RootGroup()->CreateInstance(
            u8"waves", pipeline::ShaderAsset::StaticType());
        REQUIRE(inst != nullptr);
        REQUIRE(inst->WriteObject(asset).IsOk());
    }
    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs);
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::ShaderAssetBuilder>(TestDataRoot()), DefaultAllocator()));

    editor::ExportPreset preset;
    preset.name = String(u8"dist");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"dist");
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(),
                              TestDataRoot(), false, &result)
                .IsOk());
    CHECK(result.content.cookFailed == 0u);

    foundation::shaders::CookedShaderPack pack;
    FileStream in(PathJoin(result.outputDir.AsView(), u8"Data/Engine/Shaders/shaders.dpak").AsView(),
                  FileMode::Read);
    REQUIRE(in.IsValid());
    REQUIRE(pack.Read(in).IsOk());
    const auto host = foundation::shaders::CookedShaderFormat::SpirV;
    using foundation::shaders::ShaderFlags;
    using foundation::shaders::ShaderStage;
    CHECK(pack.Find(u8"waves", ShaderStage::Fragment, ShaderFlags::GBuffer, host) != nullptr);
    CHECK(pack.Find(u8"waves.depth", ShaderStage::Vertex, ShaderFlags::Instanced, host) != nullptr);
    CHECK(pack.Find(u8"waves.depth", ShaderStage::Fragment, ShaderFlags::AlphaTest, host) != nullptr);
    CHECK(pack.Find(u8"waves.pick", ShaderStage::Vertex, ShaderFlags::Skinned, host) != nullptr);

    foundation::vfs::PakFileSystem pak(
        PathJoin(result.outputDir.AsView(), project::kDistContentPak).AsView());
    REQUIRE(pak.IsValid());
    foundation::content::ContentDatabase db(DefaultAllocator(), pak, BinarySerializerFactory(),
                                            project::kCookedAssetExtension);
    foundation::content::Instance* product = db.GetInstance(u8"waves");
    REQUIRE(product != nullptr);
    RefPtr<ISerializable> object = product->ReadObject();
    const auto* source = Cast<foundation::shaders::ShaderSource>(object.Get());
    REQUIRE(source != nullptr);
    CHECK(source->depthProgramsAlways); // it moves its vertices
    for (const foundation::shaders::ShaderProgram& program : source->Programs())
    {
        CHECK(program.vertexSource.IsEmpty());
        CHECK(program.fragmentSource.IsEmpty());
    }
    CHECK(source->Programs().Size() == 3u);

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: a custom shader ships as bytecode in the dist pack, its source left out")
{
    GlobalTypeRegistry().Register(foundation::shaders::ShaderSource::StaticType());
    RegisterSerializable<foundation::shaders::ShaderSource>();
    pipeline::RegisterShaderAsset();
    foundation::shaders::Compiler* probe = nullptr;
    if (!foundation::shaders::createCompiler(foundation::shaders::CompilerDesc{}, probe).IsOk() ||
        probe == nullptr)
    {
        MESSAGE("DXC unavailable; skipping");
        return;
    }
    probe->Destroy();

    const String projectDir = TempDir(u8"scratch_export_shader_proj");
    const String toolDir = TempDir(u8"scratch_export_shader_tool");
    const String outRoot = TempDir(u8"scratch_export_shader_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Glow", {}, {})
                .IsOk());
    UniquePtr<editor::EditorProject> project =
        editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    {
        foundation::vfs::NativeFileSystem sources(project->SourcesRoot().AsView(),
                                                  DefaultAllocator());
        SaveText(sources, u8"glow.hlsl",
                 u8"// variants(fragment): GBUFFER\n"
                 u8"properties\n{\n    Color Tint = (1, 0.5, 0);\n}\n"
                 u8"float4 VSMain(uint id : SV_VertexID) : SV_Position {\n"
                 u8"    return float4(0, 0, 0, 1);\n}\n"
                 u8"float4 PSMain() : SV_Target0 { return Tint; }\n");
        pipeline::ShaderAsset asset;
        pipeline::ShaderImporter::Import(u8"glow", u8"glow.hlsl", asset);
        foundation::content::Instance* inst = project->SourceDb().RootGroup()->CreateInstance(
            u8"glow", pipeline::ShaderAsset::StaticType());
        REQUIRE(inst != nullptr);
        REQUIRE(inst->WriteObject(asset).IsOk());
    }

    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs);
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::ShaderAssetBuilder>(TestDataRoot()), DefaultAllocator()));

    const auto exportWith = [&](bool includeSource, StringView subdir) -> String
    {
        editor::ExportPreset preset;
        preset.name = String(subdir);
        preset.platform = String(GetHostPlatformName());
        preset.outputSubdir = String(subdir);
        preset.includeShaderSource = includeSource;
        editor::ExportResult result;
        REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(),
                                  TestDataRoot(), false, &result)
                    .IsOk());
        CHECK(result.content.cookFailed == 0u);
        REQUIRE(result.content.shaders.Size() == 1u);
        return result.outputDir;
    };

    // --- the default: bytecode only ---
    const String stripped = exportWith(false, u8"stripped");
    {
        foundation::shaders::CookedShaderPack pack;
        FileStream in(PathJoin(stripped.AsView(), u8"Data/Engine/Shaders/shaders.dpak").AsView(),
                      FileMode::Read);
        REQUIRE(in.IsValid());
        REQUIRE(pack.Read(in).IsOk());
        const u64 glow = foundation::shaders::ShaderNameHash(u8"glow");
        CHECK(pack.EntryPoint(glow, foundation::shaders::ShaderStage::Vertex) ==
              StringView(u8"VSMain"));
        CHECK(pack.EntryPoint(glow, foundation::shaders::ShaderStage::Fragment) ==
              StringView(u8"PSMain"));
        const auto host = foundation::shaders::CookedShaderFormat::SpirV;
        CHECK(pack.Find(glow, foundation::shaders::ShaderStage::Fragment,
                        foundation::shaders::ShaderFlags::GBuffer, host) != nullptr);
        CHECK(pack.Find(glow, foundation::shaders::ShaderStage::Fragment,
                        foundation::shaders::ShaderFlags::None, host) != nullptr);
        CHECK(pack.Find(u8"forward", foundation::shaders::ShaderStage::Fragment,
                        foundation::shaders::ShaderFlags::None, host) != nullptr); // the engine's

        foundation::vfs::PakFileSystem pak(
            PathJoin(stripped.AsView(), project::kDistContentPak).AsView());
        REQUIRE(pak.IsValid());
        foundation::content::ContentDatabase db(DefaultAllocator(), pak, BinarySerializerFactory(),
                                                project::kCookedAssetExtension);
        foundation::content::Instance* product = db.GetInstance(u8"glow");
        REQUIRE(product != nullptr);
        RefPtr<ISerializable> object = product->ReadObject();
        const auto* source = Cast<foundation::shaders::ShaderSource>(object.Get());
        REQUIRE(source != nullptr);
        CHECK(source->vertexSource.IsEmpty());
        CHECK(source->fragmentSource.IsEmpty());
        CHECK(source->fragmentEntryPoint == u8"PSMain"); // the rest of the product stays
        CHECK(source->fragmentVariantMask ==
              static_cast<u32>(foundation::shaders::ShaderFlags::GBuffer));
        CHECK(source->Properties().Size() == 1u);
    }
    // The project's own product keeps its source (the editor compiles from it).
    {
        RefPtr<ISerializable> object = project->CookedDb().GetInstance(u8"glow")->ReadObject();
        const auto* source = Cast<foundation::shaders::ShaderSource>(object.Get());
        REQUIRE(source != nullptr);
        CHECK_FALSE(source->fragmentSource.IsEmpty());
    }

    // --- the preset keeps the source ---
    const String kept = exportWith(true, u8"kept");
    {
        foundation::vfs::PakFileSystem pak(
            PathJoin(kept.AsView(), project::kDistContentPak).AsView());
        REQUIRE(pak.IsValid());
        foundation::content::ContentDatabase db(DefaultAllocator(), pak, BinarySerializerFactory(),
                                                project::kCookedAssetExtension);
        RefPtr<ISerializable> object = db.GetInstance(u8"glow")->ReadObject();
        const auto* source = Cast<foundation::shaders::ShaderSource>(object.Get());
        REQUIRE(source != nullptr);
        CHECK_FALSE(source->fragmentSource.IsEmpty());
    }

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: a template built against a different engine version warns but still exports")
{
    const String projectDir = TempDir(u8"scratch_ev_proj");
    const String rootDir = TempDir(u8"scratch_ev_root");
    const String toolDir = TempDir(u8"scratch_ev_tool");
    const String outRoot = TempDir(u8"scratch_ev_out");
    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"EngineVersionTest", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(project->SaveSettings().IsOk());

    // An imported template for the host platform stamped with a different engine version.
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), u8"old-template").AsView()));
    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate old;
    old.id = String(TEMPLATE_ID_PREFIX u8"-old-engine");
    old.platform = String(GetHostPlatformName());
    old.engineVersion = String(u8"0.0.0-ancient");
    old.playerBinary = GetExecutableName(u8"Player");
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), old, u8"old-template/template.xml")
                .IsOk());
    // The player file the driver stages from the template dir.
    foundation::vfs::NativeFileSystem oldDirFs(PathJoin(rootDir.AsView(), u8"old-template").AsView(), foundation::core::DefaultAllocator());
    SaveText(oldDirFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");

    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    editor::TemplateRegistry registry;
    registry.Refresh(rootDir.AsView(), &rootFs, toolDir.AsView(), &toolFs);

    editor::ExportPreset preset;
    preset.name = String(u8"Old Engine Build");
    preset.templateId = String(TEMPLATE_ID_PREFIX u8"-old-engine"); // resolve to the mismatched template
    preset.outputSubdir = String(u8"old");

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult result;
    // Export still succeeds (a soft match) ...
    REQUIRE(
        editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result)
            .IsOk());
    // ... but records the version mismatch for the caller to surface.
    CHECK_FALSE(result.engineVersionWarning.IsEmpty());

    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: ImportTemplate installs a bundle the registry then resolves")
{
    const String src = TempDir(u8"scratch_tmpl_src");
    const String root = TempDir(u8"scratch_tmpl_root2");
    NukeTree(src.AsView());
    NukeTree(root.AsView());
    REQUIRE(CreateDirectory(src.AsView()));

    // A source bundle: template.xml, a fake player and a sidecar.
    foundation::vfs::NativeFileSystem srcFs(src.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate t;
    t.id = String(TEMPLATE_ID_PREFIX u8"-win64-import");
    t.platform = String(u8"Win64");
    t.playerBinary = String(u8"Player.exe");
    t.sidecars.PushBack(String(u8"SDL3.dll"));
    REQUIRE(editor::SaveTemplateManifest(*srcFs.AsWritable(), t).IsOk());
    SaveText(srcFs, u8"Player.exe", u8"exe\n");
    SaveText(srcFs, u8"SDL3.dll", u8"dll\n");

    String importedId;
    REQUIRE(editor::ImportTemplate(src.AsView(), root.AsView(), &importedId).IsOk());
    CHECK(importedId == TEMPLATE_ID_PREFIX u8"-win64-import");

    // The registry over the root now resolves it (alongside the synthesized host template).
    foundation::vfs::NativeFileSystem rootFs(root.AsView(), foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem toolFs(src.AsView(), foundation::core::DefaultAllocator()); // any dir for the host template
    editor::TemplateRegistry reg;
    reg.Refresh(root.AsView(), &rootFs, src.AsView(), &toolFs);
    const editor::ExportTemplate* found = reg.FindById(TEMPLATE_ID_PREFIX u8"-win64-import");
    REQUIRE(found != nullptr);
    CHECK(found->platform == u8"Win64");
    REQUIRE(found->sidecars.Size() == 1u);
    CHECK(found->sidecars[0] == u8"SDL3.dll");
    CHECK(found->directory == PathJoin(root.AsView(), TEMPLATE_ID_PREFIX u8"-win64-import"));

    // A source with no template.xml fails.
    const String empty = TempDir(u8"scratch_tmpl_empty");
    NukeTree(empty.AsView());
    REQUIRE(CreateDirectory(empty.AsView()));
    CHECK_FALSE(editor::ImportTemplate(empty.AsView(), root.AsView()).IsOk());

    NukeTree(src.AsView());
    NukeTree(root.AsView());
    NukeTree(empty.AsView());
}

TEST_CASE("export: CreateTemplate packages a Bin/<Config> dir and the registry then resolves it")
{
    const String base = TempDir(u8"scratch_createtmpl");
    const String root = TempDir(u8"scratch_createtmpl_root");
    NukeTree(base.AsView());
    NukeTree(root.AsView());

    // A fake build dir with the canonical layout "…/Bin/<Config>/<Platform>-<Compiler>", holding a
    // player, its runtime-libs manifest and the one sidecar it lists.
    String leaf(GetHostPlatformName());
    leaf += u8"-Clang";
    const String binDir = PathJoin(
        PathJoin(PathJoin(base.AsView(), u8"Bin").AsView(), u8"Release").AsView(), leaf.AsView());
    REQUIRE(CreateDirectories(binDir.AsView()));
    foundation::vfs::NativeFileSystem binFs(binDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(binFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    SaveText(binFs, u8"Player.runtime-libs", u8"libfoo.so\n");
    SaveText(binFs, u8"libfoo.so", u8"foo\n");

    // Install mode writes into <root>/<id>. The config and compiler come from the packaged dir path.
    String createdId, createdDir;
    REQUIRE(editor::CreateTemplate(binDir.AsView(), root.AsView(), editor::TemplateOutput::Install,
                                   &createdId, &createdDir)
                .IsOk());
    // id = <prefix>-<platform>-<config>-<engineVersion> (platform and config lowercased).
    String expectedId(TEMPLATE_ID_PREFIX u8"-");
    expectedId += editor::AsciiLower(GetHostPlatformName());
    expectedId += u8"-release-";
    expectedId += engine::project::kEngineVersionString;
    CHECK(createdId == expectedId.AsView());
    CHECK(createdDir == PathJoin(root.AsView(), createdId.AsView()));

    // The bundle exists on disk: manifest, player and the sidecar.
    foundation::vfs::NativeFileSystem bundleFs(createdDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(bundleFs.Exists(u8"template.xml"));
    CHECK(bundleFs.Exists(GetExecutableName(u8"Player").AsView()));
    CHECK(bundleFs.Exists(u8"libfoo.so"));

    // The manifest stamped config = Release (from the dir), compiler = Clang (from the leaf).
    editor::ExportTemplate manifest;
    REQUIRE(editor::LoadTemplateManifest(bundleFs, manifest).IsOk());
    CHECK(manifest.config == u8"Release");
    CHECK(manifest.compiler == u8"Clang");
    CHECK(manifest.platform == GetHostPlatformName());
    REQUIRE(manifest.sidecars.Size() == 1u);
    CHECK(manifest.sidecars[0] == u8"libfoo.so");

    // The registry over the root now finds the created template.
    foundation::vfs::NativeFileSystem rootFs(root.AsView(), foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem toolFs(base.AsView(), foundation::core::DefaultAllocator()); // any dir for the host template
    editor::TemplateRegistry reg;
    reg.Refresh(root.AsView(), &rootFs, base.AsView(), &toolFs);
    const editor::ExportTemplate* found = reg.FindById(createdId.AsView());
    REQUIRE(found != nullptr);
    CHECK_FALSE(found->isHost);
    CHECK(found->config == u8"Release");
    CHECK(reg.FindBy(GetHostPlatformName(), u8"Release") ==
          found); // resolves by (platform, config)

    // A second bundle of the same platform under an identity of its own (the Steam Deck build):
    // it sits beside the first rather than replacing it, its name and notes as given.
    String deckId, deckDir;
    REQUIRE(editor::CreateTemplate(binDir.AsView(), root.AsView(), editor::TemplateOutput::Install, &deckId,
                                   &deckDir,
                                   editor::TemplateIdentity{u8"steamdeck-release", u8"Steam Deck",
                                                            u8"glibc 2.35", u8"handheld"})
                .IsOk());
    CHECK(deckId == StringView(u8"steamdeck-release"));
    reg.Refresh(root.AsView(), &rootFs, base.AsView(), &toolFs);
    const editor::ExportTemplate* deck = reg.FindById(u8"steamdeck-release");
    REQUIRE(deck != nullptr);
    CHECK(deck->name == StringView(u8"Steam Deck"));
    CHECK(deck->notes == StringView(u8"glibc 2.35"));
    CHECK(reg.FindById(createdId.AsView()) != nullptr); // the first is still there

    // Reinstalling an id replaces its bundle whole: a sidecar the build no longer lists does not
    // linger (the player's DXC, dropped from its runtime-libs).
    SaveText(bundleFs, u8"stale.so", u8"old\n");
    REQUIRE(bundleFs.Exists(u8"stale.so"));
    REQUIRE(editor::CreateTemplate(binDir.AsView(), root.AsView(), editor::TemplateOutput::Install).IsOk());
    CHECK_FALSE(bundleFs.Exists(u8"stale.so"));
    CHECK(bundleFs.Exists(u8"libfoo.so"));

    NukeTree(base.AsView());
    NukeTree(root.AsView());
}

// A player's plugin list may name a package folder relative to the player's own folder as well as
// absolutely; making a template reads either and carries the package's manifest.
TEST_CASE("export: CreateTemplate finds a linked plugin's package by a path relative to the player")
{
    const String base = TempDir(u8"scratch_createtmpl_plugins");
    const String out = TempDir(u8"scratch_createtmpl_plugins_out");
    NukeTree(base.AsView());
    NukeTree(out.AsView());
    String leaf(GetHostPlatformName());
    leaf += u8"-Clang";
    const String binDir = PathJoin(PathJoin(PathJoin(base.AsView(), u8"Bin").AsView(), u8"Release").AsView(), leaf.AsView());
    REQUIRE(CreateDirectories(binDir.AsView()));
    foundation::vfs::NativeFileSystem binFs(binDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(binFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    SaveText(binFs, u8"Player.runtime-libs", u8"");
    SaveText(binFs, u8"Player.plugins", u8"widget|../../../Code/Plugins/Widget\n");

    foundation::runtime::PluginManifest manifest;
    manifest.id = String(u8"widget");
    manifest.name = String(u8"Widget");
    manifest.version = String(u8"1.2.0");
    manifest.engineVersion = String(engine::project::kEngineVersionString);
    manifest.parts.PushBack(foundation::runtime::PluginManifestPart{String(u8"Engine")});
    manifest.platforms.PushBack(foundation::runtime::PluginPlatform{String(GetHostPlatformName())});
    const String packageDir = PathJoin(base.AsView(), u8"Code/Plugins/Widget");
    REQUIRE(CreateDirectories(packageDir.AsView()));
    MemoryStream xml;
    REQUIRE(foundation::runtime::WritePluginManifest(manifest, xml).IsOk());
    REQUIRE(WriteFile(PathJoin(packageDir.AsView(), u8"Plugin.xml").AsView(), xml.Bytes()).IsOk());

    REQUIRE(editor::CreateTemplate(binDir.AsView(), out.AsView(), editor::TemplateOutput::ExportFolder).IsOk());
    CHECK(FileExists(PathJoin(out.AsView(), u8"plugins/widget/Plugin.xml").AsView()));
    const Result<Array<byte>> list = ReadFile(PathJoin(out.AsView(), u8"Player.plugins").AsView());
    REQUIRE(list.HasValue());
    CHECK(StringView(reinterpret_cast<const utf8char*>(list.Value().Data()), list.Value().Size()) ==
          StringView(u8"widget|plugins/widget\n"));
    NukeTree(base.AsView());
    NukeTree(out.AsView());
}

TEST_CASE("export: CreateTemplate --out mode writes a self-contained bundle to the folder")
{
    const String base = TempDir(u8"scratch_createtmpl_out");
    const String outFolder = TempDir(u8"scratch_createtmpl_bundle");
    NukeTree(base.AsView());
    NukeTree(outFolder.AsView());

    String leaf(GetHostPlatformName());
    leaf += u8"-GCC";
    const String binDir = PathJoin(
        PathJoin(PathJoin(base.AsView(), u8"Bin").AsView(), u8"Debug").AsView(), leaf.AsView());
    REQUIRE(CreateDirectories(binDir.AsView()));
    foundation::vfs::NativeFileSystem binFs(binDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(binFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    // No runtime-libs manifest means no sidecars (an rpath-style build); the player alone still
    // packages.

    String createdId, createdDir;
    REQUIRE(editor::CreateTemplate(binDir.AsView(), outFolder.AsView(),
                                   editor::TemplateOutput::ExportFolder, &createdId, &createdDir)
                .IsOk());
    // ExportFolder writes straight into the given folder (zip it to distribute).
    CHECK(createdDir == outFolder);
    foundation::vfs::NativeFileSystem bundleFs(outFolder.AsView(), foundation::core::DefaultAllocator());
    CHECK(bundleFs.Exists(u8"template.xml"));
    CHECK(bundleFs.Exists(GetExecutableName(u8"Player").AsView()));

    editor::ExportTemplate manifest;
    REQUIRE(editor::LoadTemplateManifest(bundleFs, manifest).IsOk());
    CHECK(manifest.config == u8"Debug"); // from the Bin/Debug path
    CHECK(manifest.compiler == u8"GCC");

    // A missing player binary is a hard failure (nothing to package).
    const String emptyBin = PathJoin(base.AsView(), u8"empty");
    REQUIRE(CreateDirectories(emptyBin.AsView()));
    CHECK_FALSE(editor::CreateTemplate(emptyBin.AsView(), outFolder.AsView(),
                                       editor::TemplateOutput::ExportFolder)
                    .IsOk());

    NukeTree(base.AsView());
    NukeTree(outFolder.AsView());
}

TEST_CASE("export: FindBy resolves exact (platform,config) and falls back preferring Release")
{
    const String rootDir = TempDir(u8"scratch_findby_root");
    const String hostDir = TempDir(u8"scratch_findby_host");
    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(hostDir.AsView()));

    // Two imported templates for the same non-host platform: a Debug one and a Release one.
    const StringView hostPlatform = GetHostPlatformName();
    const String plat =
        (hostPlatform == StringView(u8"Win64")) ? String(u8"Linux64") : String(u8"Win64");

    const auto writeTemplate = [&](StringView id, StringView cfg, StringView subdir)
    {
        REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), subdir).AsView()));
        foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
        editor::ExportTemplate t;
        t.id = String(id);
        t.platform = plat;
        t.config = String(cfg);
        t.playerBinary = String(u8"Player");
        const String manifestPath = PathJoin(subdir, u8"template.xml");
        REQUIRE(
            editor::SaveTemplateManifest(*rootFs.AsWritable(), t, manifestPath.AsView()).IsOk());
    };
    writeTemplate(TEMPLATE_ID_PREFIX u8"-dbg", u8"Debug", u8"dbg");
    writeTemplate(TEMPLATE_ID_PREFIX u8"-rel", u8"Release", u8"rel");

    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem hostFs(hostDir.AsView(), foundation::core::DefaultAllocator());
    editor::TemplateRegistry reg;
    reg.Refresh(rootDir.AsView(), &rootFs, hostDir.AsView(), &hostFs);

    // Exact match by config.
    const editor::ExportTemplate* dbg = reg.FindById(TEMPLATE_ID_PREFIX u8"-dbg");
    const editor::ExportTemplate* rel = reg.FindById(TEMPLATE_ID_PREFIX u8"-rel");
    REQUIRE(dbg != nullptr);
    REQUIRE(rel != nullptr);
    CHECK(reg.FindBy(plat.AsView(), u8"Debug") == dbg);
    CHECK(reg.FindBy(plat.AsView(), u8"Release") == rel);

    // No RelWithDebInfo template for this platform: the platform-only fallback prefers Release.
    CHECK(reg.FindBy(plat.AsView(), u8"RelWithDebInfo") == rel);
    // Empty config defaults to Release (exact match).
    CHECK(reg.FindBy(plat.AsView(), u8"") == rel);

    // A preset selecting (platform, Debug) resolves to the Debug template.
    editor::ExportPreset p;
    p.platform = plat;
    p.config = String(u8"Debug");
    CHECK(reg.Resolve(p) == dbg);
    p.config = String(u8"Release");
    CHECK(reg.Resolve(p) == rel);
    p.config.Clear(); // blank means Release
    CHECK(reg.Resolve(p) == rel);

    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
}

TEST_CASE("export: ExportOne stages template symbols only when the preset opts in")
{
    const String projectDir = TempDir(u8"scratch_sym_proj");
    const String rootDir = TempDir(u8"scratch_sym_root");
    const String toolDir = TempDir(u8"scratch_sym_tool");
    const String outRoot = TempDir(u8"scratch_sym_out");
    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"SymbolsTest", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(project->SaveSettings().IsOk());

    // An imported template with a player, one required sidecar, and one symbol file.
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), u8"sym-template").AsView()));
    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate t;
    t.id = String(TEMPLATE_ID_PREFIX u8"-sym");
    t.platform = String(GetHostPlatformName());
    t.playerBinary = GetExecutableName(u8"Player");
    t.sidecars.PushBack(String(u8"libfoo.so"));
    t.symbols.PushBack(String(u8"Player.debug"));
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), t, u8"sym-template/template.xml")
                .IsOk());
    foundation::vfs::NativeFileSystem tmplDirFs(
        PathJoin(rootDir.AsView(), u8"sym-template").AsView(), DefaultAllocator());
    SaveText(tmplDirFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    SaveText(tmplDirFs, u8"libfoo.so", u8"foo\n");
    SaveText(tmplDirFs, u8"Player.debug", u8"dwarf\n");

    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    editor::TemplateRegistry registry;
    registry.Refresh(rootDir.AsView(), &rootFs, toolDir.AsView(), &toolFs);

    pipeline::BuilderRegistry builders{DefaultAllocator()};

    // Default preset: symbols stripped from the dist (sidecar staged, symbol not).
    {
        editor::ExportPreset preset;
        preset.name = String(u8"Stripped");
        preset.templateId = String(TEMPLATE_ID_PREFIX u8"-sym");
        preset.outputSubdir = String(u8"stripped");
        editor::ExportResult result;
        REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                                  &result)
                    .IsOk());
        foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), foundation::core::DefaultAllocator());
        CHECK(distFs.Exists(GetExecutableName(u8"Player").AsView()));
        CHECK(distFs.Exists(u8"libfoo.so"));                // required sidecar always staged
        CHECK_FALSE(distFs.Exists(u8"Player.debug")); // symbols stripped by default
        CHECK(result.filesStaged == 4u);                    // player, pack, marker, sidecar
    }

    // Opt-in preset: symbols staged too.
    {
        editor::ExportPreset preset;
        preset.name = String(u8"WithSymbols");
        preset.templateId = String(TEMPLATE_ID_PREFIX u8"-sym");
        preset.outputSubdir = String(u8"symbols");
        preset.stageSymbols = true;
        editor::ExportResult result;
        REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                                  &result)
                    .IsOk());
        foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), foundation::core::DefaultAllocator());
        CHECK(distFs.Exists(u8"Player.debug")); // opted in
        CHECK(result.filesStaged == 5u);              // player, pack, marker, sidecar, symbol
    }

    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: a v1 export_presets.xml (another data version) is REFUSED, not defaulted")
{
    const String dir = TempDir(u8"scratch_presets_v1");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    // A hand-written v1 export_presets.xml (dataVersion 1, no config or stageSymbols on the preset)
    // refused by the versioned-payload reader; the presets file is re-created from the editor.
    const StringView v1 = u8"<root>"
                          u8"<array name=\"dataVersions\" count=\"1\">"
                          u8"<u64 name=\"type\">0</u64><u32 name=\"version\">1</u32>"
                          u8"</array>"
                          u8"<array name=\"presets\" count=\"1\">"
                          u8"<object>"
                          u8"<string name=\"name\">Legacy</string>"
                          u8"<string name=\"platform\">Win64</string>"
                          u8"<string name=\"templateId\"></string>"
                          u8"<string name=\"playerName\"></string>"
                          u8"<string name=\"outputSubdir\">Win64</string>"
                          u8"<array name=\"additionalFiles\" count=\"0\"></array>"
                          u8"</object>"
                          u8"</array>"
                          u8"</root>";
    SaveText(root, u8"export_presets.xml", v1);

    editor::ExportPresetSet loaded;
    CHECK_FALSE(editor::LoadExportPresets(root, loaded).IsOk());

    NukeTree(dir.AsView());
}

TEST_CASE("export: ResolveTemplatesRoot prefers an explicit override")
{
    // An explicit override (the editor's EditorExportSettings::templatesRoot) wins verbatim.
    CHECK(editor::ResolveTemplatesRoot(u8"/shared/templates") == u8"/shared/templates");
    // An empty override falls through to the environment or the default: a non-empty root, the
    // same as the no-argument form the CLI uses (both resolve identically when no setting is set).
    const String fallback = editor::ResolveTemplatesRoot(u8"");
    CHECK_FALSE(fallback.IsEmpty());
    CHECK(fallback == editor::ResolveTemplatesRoot());
}

TEST_CASE("export: CollectSceneStreams keys what the stager accepts, walking nested groups")
{
    const String dir = TempDir(u8"scratch_scene_streams");
    NukeTree(dir.AsView());
    REQUIRE(editor::EditorProject::Create(foundation::core::DefaultAllocator(), dir.AsView(), u8"Streams", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project =
        editor::EditorProject::Open(foundation::core::DefaultAllocator(), dir.AsView());
    REQUIRE(project);
    foundation::content::Group* root = project->SourceDb().RootGroup();
    foundation::content::Instance* top = root->CreateInstance(u8"Top", scene::SceneDocument::StaticType());
    foundation::content::Group* nested = root->CreateGroup(u8"nested");
    foundation::content::Instance* deep = nested->CreateInstance(u8"Deep", scene::SceneDocument::StaticType());
    (void)nested->CreateInstance(u8"NotAScene", scene::SceneDocument::StaticType());

    // The stager decides: anything named "NotAScene" is declined and stays out of the map.
    HashMap<Guid, Array<byte>> streams;
    editor::CollectSceneStreams(
        *root,
        [](foundation::content::Instance& instance, Array<byte>& out)
        {
            if (instance.Name() == StringView(u8"NotAScene"))
            {
                return false;
            }
            out.PushBack(static_cast<byte>(instance.Name().Size()));
            return true;
        },
        streams);
    CHECK(streams.Size() == 2u);
    REQUIRE(streams.Find(top->Id()) != nullptr);
    REQUIRE(streams.Find(deep->Id()) != nullptr);
    CHECK(streams.Find(deep->Id())->Size() == 1u);
    project = nullptr;
    NukeTree(dir.AsView());
}

TEST_CASE("export: EditorExportSettings round-trips through the editor settings store")
{
    namespace settings = foundation::settings;
    editor::RegisterEditorSettingsTypes(); // so Settings::Load can instantiate the section

    const String dir = TempDir(u8"scratch_editor_settings");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    // First run: no file gives NotFound, and the section is absent (it reads as its defaults on
    // access).
    {
        settings::Settings store(foundation::core::DefaultAllocator());
        CHECK_FALSE(editor::LoadEditorSettings(root, store).IsOk());
        CHECK(store.Find<editor::EditorExportSettings>() == nullptr);
    }

    // Author a store with a custom templates root and persist it.
    {
        settings::Settings store(foundation::core::DefaultAllocator());
        store.Section<editor::EditorExportSettings>().templatesRoot = String(u8"/shared/templates");
        REQUIRE(editor::SaveEditorSettings(root, store).IsOk());
    }

    // Load it back into a fresh store: the override survives the XML round-trip.
    {
        settings::Settings store(foundation::core::DefaultAllocator());
        REQUIRE(editor::LoadEditorSettings(root, store).IsOk());
        const editor::EditorExportSettings* s = store.Find<editor::EditorExportSettings>();
        REQUIRE(s != nullptr);
        CHECK(s->templatesRoot == u8"/shared/templates");
    }

    NukeTree(dir.AsView());
}

#if defined(HAS_PLUGIN_ANGELSCRIPT) || defined(HAS_PLUGIN_LUAU)
TEST_CASE("export: a pruned export from a clean cache cooks the project's code, which no root names")
{
    namespace script = foundation::script;
    RegisterScriptExportDeps();
    const ScriptSample sample = FirstScriptSample();
    const String projectDir = TempDir(u8"scratch_pruned_code_proj");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"PrunedCode", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    const String file = project->SourceFile(PathJoin(pipeline::kCodeGroup, sample.file).AsView());
    REQUIRE(CreateDirectories(PathParent(file.AsView())));
    REQUIRE(WriteFile(file.AsView(),
                      Span<const byte>(reinterpret_cast<const byte*>(sample.source.Data()), sample.source.Size()))
                .IsOk());

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(DefaultAllocator().New<pipeline::ScriptClassBuilder>(),
                                                         DefaultAllocator()));

    // No root names the class: a behavior is named by its key, never by an asset reference.
    editor::ExportStats stats;
    Array<Guid> reachable;
    REQUIRE(editor::CookReachable(*project, builders, Span<const Guid>(), /*cook*/ true, /*rebuild*/ false, stats,
                                  reachable)
                .IsOk());
    const Guid classId = script::BehaviorClassId(sample.language, sample.file);
    bool reached = false;
    for (const Guid& id : reachable)
    {
        reached = reached || (id == classId);
    }
    CHECK(reached);
    CHECK(stats.cooked >= 1u);
    project.Reset();
    NukeTree(projectDir.AsView());
}
#endif // HAS_PLUGIN_ANGELSCRIPT || HAS_PLUGIN_LUAU

TEST_CASE("export: an asset the game uses whose source does not read stops the export")
{
    pipeline::RegisterMeshAssets();
    const String projectDir = TempDir(u8"scratch_unreadable_proj");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Unreadable", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    const Guid good = AuthorMesh(*project->SourceDb().RootGroup(), u8"Good");
    const Guid bad = AuthorMesh(*project->SourceDb().RootGroup(), u8"Bad");
    const char8_t junk[] = u8"<this is not a mesh";
    REQUIRE(WriteFile(PathJoin(PathJoin(project->Directory(), engine::project::kProjectContentDir).AsView(), u8"Bad.xasset").AsView(),
                      Span<const byte>(reinterpret_cast<const byte*>(junk), sizeof(junk) - 1))
                .IsOk());
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(DefaultAllocator().New<pipeline::StaticMeshAssetBuilder>(), DefaultAllocator()));

    editor::ExportStats stats;
    Array<Guid> reachable;
    CHECK(editor::CookReachable(*project, builders, Span<const Guid>(&good, 1), /*cook*/ true, /*rebuild*/ false, stats, reachable).IsOk());
    CHECK_FALSE(editor::CookReachable(*project, builders, Span<const Guid>(&bad, 1), /*cook*/ true, false, stats, reachable).IsOk());
    // The editor cooks before its export job, which only plans: the refusal holds there too.
    CHECK_FALSE(editor::CookReachable(*project, builders, Span<const Guid>(&bad, 1), /*cook*/ false, false, stats, reachable).IsOk());
    project.Reset();
    NukeTree(projectDir.AsView());
}

TEST_CASE("export: pruned dist keeps the referenced closure, drops the rest, and reports both")
{
    GlobalTypeRegistry().Register(scene::SceneDocument::StaticType());
    RegisterSerializable<scene::SceneDocument>();
    pipeline::RegisterMeshAssets();
    GlobalTypeRegistry().Register(geometry::StaticMeshSource::StaticType());
    RegisterSerializable<geometry::StaticMeshSource>();

    const String projectDir = TempDir(u8"scratch_prune_proj");
    const String toolDir = TempDir(u8"scratch_prune_tool");
    const String outRoot = TempDir(u8"scratch_prune_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Prune", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    // Two authored meshes; the scene references only the first.
    foundation::content::Group* meshes = project->SourceDb().RootGroup()->CreateGroup(u8"Meshes");
    const Guid meshRefId = AuthorMesh(*meshes, u8"Referenced");
    const Guid meshDeadId = AuthorMesh(*meshes, u8"Unreferenced");

    foundation::content::Group* scenes = project->SourceDb().RootGroup()->CreateGroup(u8"Scenes");
    foundation::content::Instance* sceneInst =
        scenes->CreateInstance(u8"Main", scene::SceneDocument::StaticType());
    REQUIRE(sceneInst != nullptr);
    {
        scene::SceneDocument doc;
        doc.name = String(u8"Main");
        REQUIRE(sceneInst->WriteObject(doc).IsOk());
    }
    const Guid sceneId = sceneInst->Id();
    {
        scene::Scene scene(DefaultAllocator(), u8"Main");
        scene.AddSystem<engine::render::MeshComponentManager>();
        const scene::EntityHandle e = scene.CreateEntity(u8"Box");
        scene.GetSystem<engine::render::MeshComponentManager>()->Add(e).mesh.SetId(meshRefId);
        REQUIRE(scene::SaveScene(scene, *sceneInst).IsOk());
    }
    project->Settings().defaultSceneId = sceneId;
    project->Settings().defaultScene = String(u8"Scenes/Main");
    REQUIRE(project->SaveSettings().IsOk());

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::StaticMeshAssetBuilder>(), DefaultAllocator()));
    editor::TemplateRegistry registry;
    SetupHostTemplate(toolDir.AsView(), registry);
    const editor::SceneReferenceScanner scanner = MakePruningScanner();

    // --- pruned export: only the reachable closure ships ---
    editor::ExportPreset preset;
    preset.name = String(u8"Pruned");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"pruned");
    preset.pruneToReachable = true;
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                              &result, {}, true, nullptr, &scanner)
                .IsOk());

    foundation::vfs::PakFileSystem pak(
        PathJoin(result.outputDir.AsView(), project::kDistContentPak).AsView());
    REQUIRE(pak.IsValid());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), pak, BinarySerializerFactory(),
                                          project::kCookedAssetExtension);
    CHECK(db.GetInstance(sceneId) != nullptr);    // scene staged
    CHECK(db.GetInstance(meshRefId) != nullptr);  // referenced mesh kept
    CHECK(db.GetInstance(meshDeadId) == nullptr); // unreferenced mesh pruned

    // The report is loud: pruned, one default-scene root, the unreferenced mesh named as dropped.
    CHECK(result.pruning.pruned);
    REQUIRE(result.pruning.roots.Size() == 1u);
    CHECK(result.pruning.roots[0].reason == editor::ExportRootReason::DefaultScene);
    CHECK(result.pruning.roots[0].id == sceneId);
    bool droppedDead = false;
    for (const String& d : result.pruning.dropped)
    {
        if (d == u8"Meshes/Unreferenced")
        {
            droppedDead = true;
        }
    }
    CHECK(droppedDead);
    foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(distFs.Exists(u8"export-report.txt")); // report written beside the dist

    // --- non-pruned (default) export: everything ships and no report is written ---
    editor::ExportPreset full;
    full.name = String(u8"Full");
    full.platform = String(GetHostPlatformName());
    full.outputSubdir = String(u8"full"); // pruneToReachable defaults false
    editor::ExportResult fullResult;
    REQUIRE(editor::ExportOne(*project, full, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                              &fullResult, {}, true, nullptr, &scanner)
                .IsOk());
    foundation::vfs::PakFileSystem fullPak(
        PathJoin(fullResult.outputDir.AsView(), project::kDistContentPak).AsView());
    REQUIRE(fullPak.IsValid());
    foundation::content::ContentDatabase fullDb(foundation::core::DefaultAllocator(), fullPak, BinarySerializerFactory(),
                                              project::kCookedAssetExtension);
    CHECK(fullDb.GetInstance(meshRefId) != nullptr);
    CHECK(fullDb.GetInstance(meshDeadId) != nullptr); // unreferenced ships when not pruning
    CHECK_FALSE(fullResult.pruning.pruned);
    foundation::vfs::NativeFileSystem fullFs(fullResult.outputDir.AsView(), foundation::core::DefaultAllocator());
    CHECK_FALSE(fullFs.Exists(u8"export-report.txt"));

    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE(
    "export: precomputed reachable roots prune like an inline scanner (editor main-thread path)")
{
    GlobalTypeRegistry().Register(scene::SceneDocument::StaticType());
    RegisterSerializable<scene::SceneDocument>();
    pipeline::RegisterMeshAssets();
    GlobalTypeRegistry().Register(geometry::StaticMeshSource::StaticType());
    RegisterSerializable<geometry::StaticMeshSource>();

    const String projectDir = TempDir(u8"scratch_prune_pre_proj");
    const String toolDir = TempDir(u8"scratch_prune_pre_tool");
    const String outRoot = TempDir(u8"scratch_prune_pre_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"PrunePre", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    foundation::content::Group* meshes = project->SourceDb().RootGroup()->CreateGroup(u8"Meshes");
    const Guid meshRefId = AuthorMesh(*meshes, u8"Referenced");
    const Guid meshDeadId = AuthorMesh(*meshes, u8"Unreferenced");

    foundation::content::Group* scenes = project->SourceDb().RootGroup()->CreateGroup(u8"Scenes");
    foundation::content::Instance* sceneInst =
        scenes->CreateInstance(u8"Main", scene::SceneDocument::StaticType());
    REQUIRE(sceneInst != nullptr);
    {
        scene::SceneDocument doc;
        doc.name = String(u8"Main");
        REQUIRE(sceneInst->WriteObject(doc).IsOk());
    }
    const Guid sceneId = sceneInst->Id();
    {
        scene::Scene scene(DefaultAllocator(), u8"Main");
        scene.AddSystem<engine::render::MeshComponentManager>();
        const scene::EntityHandle e = scene.CreateEntity(u8"Box");
        scene.GetSystem<engine::render::MeshComponentManager>()->Add(e).mesh.SetId(meshRefId);
        REQUIRE(scene::SaveScene(scene, *sceneInst).IsOk());
    }
    project->Settings().defaultSceneId = sceneId;
    project->Settings().defaultScene = String(u8"Scenes/Main");
    REQUIRE(project->SaveSettings().IsOk());

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::StaticMeshAssetBuilder>(), DefaultAllocator()));
    editor::TemplateRegistry registry;
    SetupHostTemplate(toolDir.AsView(), registry);

    // Main-thread pre-scan: expand the reachable closure with a scanner (as the editor does before
    // submitting the background job), then export with a null scanner and the precomputed guid set.
    // The scene loading, which is unsafe off the main thread, has already happened.
    const editor::SceneReferenceScanner scanner = MakePruningScanner();
    const Array<editor::ExportRoot> seeds = editor::CollectExportRoots(*project, nullptr, GetHostPlatformName());
    const Array<Guid> reachable = editor::ExpandReachableRoots(*project, seeds, scanner);
    CHECK(reachable.Size() >= 2u); // at least the scene and its referenced mesh

    editor::ExportPreset preset;
    preset.name = String(u8"Pruned");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"pruned");
    preset.pruneToReachable = true;
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                              &result, {}, true, nullptr, /*scanner*/ nullptr, &reachable)
                .IsOk());

    foundation::vfs::PakFileSystem pak(
        PathJoin(result.outputDir.AsView(), project::kDistContentPak).AsView());
    REQUIRE(pak.IsValid());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), pak, BinarySerializerFactory(),
                                          project::kCookedAssetExtension);
    CHECK(db.GetInstance(sceneId) != nullptr);
    CHECK(db.GetInstance(meshRefId) != nullptr);
    CHECK(db.GetInstance(meshDeadId) == nullptr); // pruned via the precomputed set, no live scanner
    CHECK(result.pruning.pruned);

    // Pruning requested with neither a scanner nor a precomputed set falls back safely (pack
    // everything, no prune) rather than producing a silently broken dist.
    editor::ExportPreset noHelp;
    noHelp.name = String(u8"NoHelp");
    noHelp.platform = String(GetHostPlatformName());
    noHelp.outputSubdir = String(u8"nohelp");
    noHelp.pruneToReachable = true;
    editor::ExportResult noHelpResult;
    REQUIRE(editor::ExportOne(*project, noHelp, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                              &noHelpResult)
                .IsOk());
    foundation::vfs::PakFileSystem noHelpPak(
        PathJoin(noHelpResult.outputDir.AsView(), project::kDistContentPak).AsView());
    REQUIRE(noHelpPak.IsValid());
    foundation::content::ContentDatabase noHelpDb(foundation::core::DefaultAllocator(), noHelpPak, BinarySerializerFactory(),
                                                project::kCookedAssetExtension);
    CHECK(noHelpDb.GetInstance(meshDeadId) != nullptr); // fell back to pack-everything
    CHECK_FALSE(noHelpResult.pruning.pruned);

    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: pruning keeps a scene -> prefab -> asset chain")
{
    GlobalTypeRegistry().Register(scene::SceneDocument::StaticType());
    RegisterSerializable<scene::SceneDocument>();
    GlobalTypeRegistry().Register(scene::PrefabDocument::StaticType());
    RegisterSerializable<scene::PrefabDocument>();
    pipeline::RegisterMeshAssets();
    GlobalTypeRegistry().Register(geometry::StaticMeshSource::StaticType());
    RegisterSerializable<geometry::StaticMeshSource>();

    const String projectDir = TempDir(u8"scratch_prunepf_proj");
    const String toolDir = TempDir(u8"scratch_prunepf_tool");
    const String outRoot = TempDir(u8"scratch_prunepf_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"PrunePrefab", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    foundation::content::Group* meshes = project->SourceDb().RootGroup()->CreateGroup(u8"Meshes");
    const Guid meshInPrefab = AuthorMesh(*meshes, u8"PrefabMesh");
    const Guid meshDead = AuthorMesh(*meshes, u8"Unreferenced");

    // The prefab body: an entity with a MeshComponent referencing meshInPrefab, captured into the
    // prefab instance's "scene" stream. meshInPrefab is reachable only through this prefab.
    foundation::content::Group* prefabsGroup =
        project->SourceDb().RootGroup()->CreateGroup(u8"Prefabs");
    foundation::content::Instance* prefabInst =
        prefabsGroup->CreateInstance(u8"Barrel", scene::PrefabDocument::StaticType());
    REQUIRE(prefabInst != nullptr);
    {
        scene::PrefabDocument doc;
        doc.name = String(u8"Barrel");
        REQUIRE(prefabInst->WriteObject(doc).IsOk());
    }
    const Guid prefabId = prefabInst->Id();
    {
        scene::Scene author(DefaultAllocator(), u8"Barrel");
        author.AddSystem<engine::render::MeshComponentManager>();
        const scene::EntityHandle e = author.CreateEntity(u8"Body");
        author.GetSystem<engine::render::MeshComponentManager>()->Add(e).mesh.SetId(meshInPrefab);
        MemoryStream payload;
        REQUIRE(scene::CapturePrefab(author, e, payload).IsOk());
        const Span<const byte> bytes = payload.Bytes();
        REQUIRE(prefabInst->WriteData(u8"scene", bytes).IsOk());
    }

    // The main scene spawns the prefab, then saves it. It persists as a ref and deltas, which load
    // as a PendingPrefabInstance, not a flattened mesh.
    foundation::content::Group* scenes = project->SourceDb().RootGroup()->CreateGroup(u8"Scenes");
    foundation::content::Instance* sceneInst =
        scenes->CreateInstance(u8"Main", scene::SceneDocument::StaticType());
    REQUIRE(sceneInst != nullptr);
    {
        scene::SceneDocument doc;
        doc.name = String(u8"Main");
        REQUIRE(sceneInst->WriteObject(doc).IsOk());
    }
    const Guid sceneId = sceneInst->Id();
    {
        scene::Scene scene(DefaultAllocator(), u8"Main");
        scene.AddSystem<engine::render::MeshComponentManager>();
        UniquePtr<IStream> payloadStream = prefabInst->ReadData(u8"scene");
        REQUIRE(payloadStream.Get() != nullptr);
        const scene::EntityHandle spawned = scene::SpawnPrefab(scene, *payloadStream, prefabId);
        REQUIRE(spawned.IsAssigned());
        REQUIRE(scene.PrefabInstanceCount() == 1u);
        REQUIRE(scene::SaveScene(scene, *sceneInst).IsOk());
    }
    project->Settings().defaultSceneId = sceneId;
    project->Settings().defaultScene = String(u8"Scenes/Main");
    REQUIRE(project->SaveSettings().IsOk());

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::StaticMeshAssetBuilder>(), DefaultAllocator()));
    editor::TemplateRegistry registry;
    SetupHostTemplate(toolDir.AsView(), registry);
    const editor::SceneReferenceScanner scanner = MakePruningScanner();

    editor::ExportPreset preset;
    preset.name = String(u8"Pruned");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"pruned");
    preset.pruneToReachable = true;
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                              &result, {}, true, nullptr, &scanner)
                .IsOk());

    // The whole chain is kept: the scene is staged, the prefab is staged (scene -> prefab), and the
    // prefab's mesh is cooked in (prefab -> asset); the unreferenced mesh is gone.
    foundation::vfs::PakFileSystem pak(
        PathJoin(result.outputDir.AsView(), project::kDistContentPak).AsView());
    REQUIRE(pak.IsValid());
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), pak, BinarySerializerFactory(),
                                          project::kCookedAssetExtension);
    CHECK(db.GetInstance(sceneId) != nullptr);
    CHECK(db.GetInstance(prefabId) != nullptr);     // prefab staged
    CHECK(db.GetInstance(meshInPrefab) != nullptr); // reachable only through the prefab
    CHECK(db.GetInstance(meshDead) == nullptr);     // unreferenced dropped

    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE(
    "export: ExportPresetsController round-trips add/edit/duplicate/delete through save->load")
{
    const String dir = TempDir(u8"scratch_presets_controller");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    // First load with no file yet: seeded with the built-in default (one host-platform preset).
    editor::ExportPresetsController ctl;
    ctl.Load(root);
    REQUIRE(ctl.Count() == 1u);
    CHECK(ctl.At(0).platform == GetHostPlatformName());

    // Add two presets; the second collides on name and is auto-uniqued to "Windows Copy".
    editor::ExportPreset a;
    a.name = String(u8"Windows");
    a.platform = String(u8"Win64");
    a.config = String(u8"Release");
    a.stageSymbols = true;
    const usize ia = ctl.Add(a);
    CHECK(ctl.At(ia).name == u8"Windows");
    editor::ExportPreset dup;
    dup.name = String(u8"Windows");
    dup.platform = String(u8"Win64");
    const usize idup = ctl.Add(dup);
    CHECK(ctl.At(idup).name == u8"Windows Copy"); // name collision resolved on Add
    REQUIRE(ctl.Count() == 3u);

    // Edit: rename and change fields on the "Windows" preset.
    editor::ExportPreset edited = ctl.At(ia);
    edited.name = String(u8"Windows Ship");
    edited.playerName = String(u8"MyGame.exe");
    edited.additionalFiles.PushBack(String(u8"icon.ico"));
    ctl.Update(ia, edited);
    CHECK(ctl.At(ia).name == u8"Windows Ship");
    CHECK(ctl.At(ia).playerName == u8"MyGame.exe");

    // Duplicate: a distinct " Copy" name off the source, appended at the end.
    const usize icopy = ctl.Duplicate(ia);
    CHECK(icopy == ctl.Count() - 1u);
    CHECK(ctl.At(icopy).name == u8"Windows Ship Copy");
    CHECK(ctl.At(icopy).playerName == u8"MyGame.exe"); // fields carried over

    // Persist and reload into a fresh controller: every mutation survives the XML round-trip.
    REQUIRE(ctl.Save(*root.AsWritable()).IsOk());
    editor::ExportPresetsController reloaded;
    reloaded.Load(root);
    REQUIRE(reloaded.Count() == ctl.Count());
    const editor::ExportPreset* ship = reloaded.Set().Find(u8"Windows Ship");
    REQUIRE(ship != nullptr);
    CHECK(ship->playerName == u8"MyGame.exe");
    CHECK(ship->stageSymbols);
    REQUIRE(ship->additionalFiles.Size() == 1u);
    CHECK(ship->additionalFiles[0] == u8"icon.ico");
    CHECK(reloaded.Set().Find(u8"Windows Ship Copy") != nullptr);

    // Delete: drop the duplicate, save and reload; it is gone and the rest stays.
    for (usize i = 0; i < reloaded.Count(); ++i)
    {
        if (reloaded.At(i).name == u8"Windows Ship Copy")
        {
            reloaded.Remove(i);
            break;
        }
    }
    REQUIRE(reloaded.Save(*root.AsWritable()).IsOk());
    editor::ExportPresetsController afterDelete;
    afterDelete.Load(root);
    CHECK(afterDelete.Set().Find(u8"Windows Ship Copy") == nullptr);
    CHECK(afterDelete.Set().Find(u8"Windows Ship") != nullptr);

    NukeTree(dir.AsView());
}

TEST_CASE("export: RemoveTemplate deletes an installed bundle the registry then drops")
{
    const String rootDir = TempDir(u8"scratch_removetmpl_root");
    const String hostDir = TempDir(u8"scratch_removetmpl_host");
    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(hostDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), TEMPLATE_ID_PREFIX u8"-remove-me").AsView()));

    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    foundation::vfs::NativeFileSystem hostFs(hostDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate t;
    t.id = String(TEMPLATE_ID_PREFIX u8"-remove-me");
    t.platform = String(u8"Win64");
    t.playerBinary = String(u8"Player.exe");
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), t, TEMPLATE_ID_PREFIX u8"-remove-me/template.xml")
                .IsOk());

    // Present before removal.
    {
        editor::TemplateRegistry reg;
        reg.Refresh(rootDir.AsView(), &rootFs, hostDir.AsView(), &hostFs);
        REQUIRE(reg.FindById(TEMPLATE_ID_PREFIX u8"-remove-me") != nullptr);
    }

    // Remove the bundle dir; a fresh registry no longer sees it (host template remains).
    REQUIRE(editor::RemoveTemplate(rootDir.AsView(), TEMPLATE_ID_PREFIX u8"-remove-me").IsOk());
    {
        foundation::vfs::NativeFileSystem rootFs2(rootDir.AsView(), foundation::core::DefaultAllocator());
        editor::TemplateRegistry reg;
        reg.Refresh(rootDir.AsView(), &rootFs2, hostDir.AsView(), &hostFs);
        CHECK(reg.FindById(TEMPLATE_ID_PREFIX u8"-remove-me") == nullptr);
        CHECK(reg.Count() == 1u); // just the synthesized host template
    }

    // Removing a non-existent id fails softly (NotFound), never crashes; empty id is rejected.
    CHECK_FALSE(editor::RemoveTemplate(rootDir.AsView(), TEMPLATE_ID_PREFIX u8"-remove-me").IsOk());
    CHECK_FALSE(editor::RemoveTemplate(rootDir.AsView(), u8"").IsOk());

    NukeTree(rootDir.AsView());
    NukeTree(hostDir.AsView());
}

TEST_CASE("export: TemplateEngineMatches flags a version mismatch, passes host + unstamped")
{
    // The synthesized host template carries this build's engine version, so it matches.
    editor::ExportTemplate host;
    host.engineVersion = String(engine::project::kEngineVersionString);
    CHECK(editor::TemplateEngineMatches(host));

    // A stamped, differing version is a mismatch (the "!" note in the templates manager).
    editor::ExportTemplate old;
    old.engineVersion = String(u8"0.0.0-ancient");
    CHECK_FALSE(editor::TemplateEngineMatches(old));

    // An unstamped (hand-written) manifest is treated as a match (the driver only soft-warns on a
    // stamp that really differs).
    editor::ExportTemplate blank;
    CHECK(editor::TemplateEngineMatches(blank));
}

// === Reachability: the "Always Export" roots set ===

TEST_CASE("export: ExportRootsSet membership toggle is idempotent and round-trips through XML")
{
    const String dir = TempDir(u8"scratch_export_roots_set");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    editor::ExportRootsSet set;
    CHECK(set.IsEmpty());

    const Guid a{0x1111111111111111ull, 0x2222222222222222ull};
    const Guid b{0x3333333333333333ull, 0x4444444444444444ull};

    CHECK(set.ToggleInstance(a) == true); // a is now a root
    CHECK(set.HasInstance(a));
    CHECK_FALSE(set.HasInstance(b));
    CHECK(set.SetInstance(a, true) == true);   // adding a present guid is a no-op
    REQUIRE(set.instances.Size() == 1u);       // not duplicated
    CHECK(set.SetInstance(b, false) == false); // removing an absent guid is a no-op
    REQUIRE(set.instances.Size() == 1u);

    CHECK(set.ToggleGroup(u8"Weapons/Runtime") == true);
    CHECK(set.HasGroup(u8"Weapons/Runtime"));
    CHECK_FALSE(set.IsEmpty());

    REQUIRE(editor::SaveExportRoots(*root.AsWritable(), set).IsOk());

    editor::ExportRootsSet loaded;
    REQUIRE(editor::LoadExportRoots(root, loaded).IsOk());
    REQUIRE(loaded.instances.Size() == 1u);
    REQUIRE(loaded.groups.Size() == 1u);
    CHECK(loaded.HasInstance(a));
    CHECK(loaded.HasGroup(u8"Weapons/Runtime"));

    // Toggling off drops membership (and the reverse of the earlier toggle).
    CHECK(loaded.ToggleInstance(a) == false);
    CHECK_FALSE(loaded.HasInstance(a));
    CHECK(loaded.ToggleGroup(u8"Weapons/Runtime") == false);
    CHECK(loaded.IsEmpty());

    // A project with no export_roots.xml gives NotFound (the caller treats it as the empty set).
    editor::ExportRootsSet none;
    CHECK(editor::LoadExportRoots(root, none, u8"does_not_exist.xml").Code() ==
          ErrorCode::NotFound);

    NukeTree(dir.AsView());
}

TEST_CASE("export: CollectGroupInstances enumerates a group subtree, not its siblings")
{
    const String projectDir = TempDir(u8"scratch_export_roots_group");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Roots", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    foundation::content::ContentDatabase& db = project->SourceDb();
    const TypeInfo& ty = scene::SceneDocument::StaticType(); // any type; enumeration ignores it

    foundation::content::Group* weapons = db.RootGroup()->CreateGroup(u8"Weapons");
    const Guid sword = weapons->CreateInstance(u8"Sword", ty)->Id();
    const Guid axe = weapons->CreateInstance(u8"Axe", ty)->Id();
    foundation::content::Group* rare = weapons->CreateGroup(u8"Rare"); // nested subtree
    const Guid excalibur = rare->CreateInstance(u8"Excalibur", ty)->Id();

    foundation::content::Group* props = db.RootGroup()->CreateGroup(u8"Props");
    const Guid crate = props->CreateInstance(u8"Crate", ty)->Id();

    // "Weapons" pulls its own instances and the nested Rare subtree, but not the Props sibling.
    Array<Guid> got;
    editor::CollectGroupInstances(db, u8"Weapons", got);
    const auto has = [&](const Guid& id)
    {
        for (const Guid& g : got)
        {
            if (g == id)
            {
                return true;
            }
        }
        return false;
    };
    CHECK(got.Size() == 3u);
    CHECK(has(sword));
    CHECK(has(axe));
    CHECK(has(excalibur));
    CHECK_FALSE(has(crate));

    // An empty path is the whole DB (the root subtree); a missing group contributes nothing.
    Array<Guid> all;
    editor::CollectGroupInstances(db, u8"", all);
    CHECK(all.Size() == 4u);
    Array<Guid> missing;
    editor::CollectGroupInstances(db, u8"NoSuchGroup", missing);
    CHECK(missing.IsEmpty());

    NukeTree(projectDir.AsView());
}

TEST_CASE("export: CollectExportRoots seeds Always-Export flags + group members, deduped by guid")
{
    const String projectDir = TempDir(u8"scratch_export_roots_seed");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Roots", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    foundation::content::ContentDatabase& db = project->SourceDb();
    const TypeInfo& ty = scene::SceneDocument::StaticType();

    foundation::content::Group* scenes = db.RootGroup()->CreateGroup(u8"Scenes");
    const Guid mainScene = scenes->CreateInstance(u8"Main", ty)->Id();
    const Guid weaponMesh =
        db.RootGroup()->CreateGroup(u8"Meshes")->CreateInstance(u8"Sword", ty)->Id();
    foundation::content::Group* runtime = db.RootGroup()->CreateGroup(u8"RuntimeLoaded");
    const Guid table = runtime->CreateInstance(u8"LootTable", ty)->Id();

    project->Settings().defaultSceneId = mainScene;
    project->ExportRoots().SetInstance(weaponMesh, true);     // an explicit instance flag
    project->ExportRoots().SetGroup(u8"RuntimeLoaded", true); // a group subtree flag
    // The default scene is also flagged directly; it must dedupe to one root, keeping DefaultScene.
    project->ExportRoots().SetInstance(mainScene, true);

    const Array<editor::ExportRoot> roots = editor::CollectExportRoots(*project, nullptr, GetHostPlatformName());

    const auto reasonOf = [&](const Guid& id) -> const editor::ExportRoot*
    {
        for (const editor::ExportRoot& r : roots)
        {
            if (r.id == id)
            {
                return &r;
            }
        }
        return nullptr;
    };
    // Three distinct roots (the default scene deduped despite the redundant flag).
    CHECK(roots.Size() == 3u);
    REQUIRE(reasonOf(mainScene) != nullptr);
    CHECK(reasonOf(mainScene)->reason == editor::ExportRootReason::DefaultScene); // wins over Flag
    REQUIRE(reasonOf(weaponMesh) != nullptr);
    CHECK(reasonOf(weaponMesh)->reason == editor::ExportRootReason::Flag);
    REQUIRE(reasonOf(table) != nullptr);
    CHECK(reasonOf(table)->reason == editor::ExportRootReason::Group);

    // The set persists: save it, reopen the project, the flags survive (Open reads export_roots.xml).
    REQUIRE(project->SaveExportRoots().IsOk());
    project.Reset();
    UniquePtr<editor::EditorProject> reopened = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(reopened));
    CHECK(reopened->ExportRoots().HasInstance(weaponMesh));
    CHECK(reopened->ExportRoots().HasGroup(u8"RuntimeLoaded"));

    NukeTree(projectDir.AsView());
}

namespace rootprobe
{
    // A plugin's settings naming an asset, as the audio's name its bus layout.
    class ChimeSettings final : public ISerializable
    {
        RTTI_OBJECT(ChimeSettings, ISerializable)
    public:
        Guid toneId;

        void Serialize(ISerializer& ar) override { foundation::core::Serialize(ar, "toneId", toneId); }
    };

    REFLECT_MEMBERS(ChimeSettings, "rtti::rootprobe")
    {
        builder.DataVersion(1);
        builder.Property<&ChimeSettings::toneId>("toneId")
            .PropAttribute(foundation::settings::kSettingAssetTypeAttribute, String(u8"SceneDocument"));
    }
}

namespace
{
    constexpr char8_t kChimePlugin[] = u8"chime";
    rootprobe::ChimeSettings* g_chimeSettings = nullptr;

    void LoadChime(foundation::runtime::PluginContext& context)
    {
        g_chimeSettings = context.Settings<rootprobe::ChimeSettings>();
    }
    void UnloadChime(foundation::runtime::PluginContext&) { g_chimeSettings = nullptr; }
    const foundation::runtime::PluginPart* ChimeEngine()
    {
        static constexpr foundation::runtime::PluginPart part{kChimePlugin, foundation::runtime::PluginPartKind::Engine,
                                                              &LoadChime, &UnloadChime};
        return &part;
    }
}

// An asset only a plugin's settings name is a root when the export has the plugin loaded and the
// project enables it on the export's platform, so a pruned dist carries it.
TEST_CASE("export: CollectExportRoots seeds the assets a loaded plugin's settings name")
{
    const String projectDir = TempDir(u8"scratch_export_roots_plugin");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Roots", {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    const Guid tone =
        project->SourceDb().RootGroup()->CreateInstance(u8"Tone", scene::SceneDocument::StaticType())->Id();

    foundation::runtime::EnabledPlugin entry;
    entry.id = String(kChimePlugin);
    entry.platforms.PushBack(String(GetHostPlatformName()));
    project->Settings().plugins.PushBack(Move(entry));

    foundation::runtime::PluginManifest manifest;
    manifest.id = String(kChimePlugin);
    manifest.version = String(u8"1.0.0");
    manifest.engineVersion = String(engine::project::kEngineVersionString);
    manifest.parts.PushBack(foundation::runtime::PluginManifestPart{String(u8"Engine")});
    manifest.platforms.PushBack(foundation::runtime::PluginPlatform{String(GetHostPlatformName())});
    MemoryStream xml;
    REQUIRE(foundation::runtime::WritePluginManifest(manifest, xml).IsOk());
    Array<byte> manifestText;
    for (byte b : xml.Bytes())
    {
        manifestText.PushBack(b);
    }
    manifestText.PushBack(byte{0});
    const foundation::runtime::PluginPartEntryFn parts[] = {&ChimeEngine};
    const foundation::runtime::LinkedPlugin linked{reinterpret_cast<const char8_t*>(manifestText.Data()), parts, 1};

    foundation::runtime::SubsystemManager subsystems(DefaultAllocator());
    foundation::runtime::PluginHost host(DefaultAllocator(), subsystems, foundation::runtime::HostRole::Export,
                                         engine::project::kEngineVersionString);
    REQUIRE(host.AddLinked(Span<const foundation::runtime::LinkedPlugin>(&linked, 1)).IsOk());
    REQUIRE(host.Load(Span<const foundation::runtime::EnabledPlugin>(project->Settings().plugins.Data(),
                                                                     project->Settings().plugins.Size()))
                .loaded.Size() == 1u);
    REQUIRE(g_chimeSettings != nullptr);
    g_chimeSettings->toneId = tone;

    const Array<editor::ExportRoot> roots = editor::CollectExportRoots(*project, &host, GetHostPlatformName());
    REQUIRE(roots.Size() == 1u);
    CHECK(roots[0].id == tone);
    CHECK(roots[0].reason == editor::ExportRootReason::ManifestDefault);
    CHECK(roots[0].name.AsView().EndsWith(u8"Tone"));

    // Not on a platform the project does not enable the plugin on, nor without a host.
    CHECK(editor::CollectExportRoots(*project, &host, u8"Web").IsEmpty());
    CHECK(editor::CollectExportRoots(*project, nullptr, GetHostPlatformName()).IsEmpty());

    host.Unload();
    project.Reset();
    NukeTree(projectDir.AsView());
}

// A plugin carries its shaders in its package; the export's shader pack takes those of the plugins
// the project enables on the preset's platform, and none of a plugin it leaves off there.
TEST_CASE("export: the shader pack takes the shaders of the plugins the project enables on the platform")
{
    const String projectDir = TempDir(u8"scratch_export_plugin_shaders");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Lamps", {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    // A project package, Plugins/Lamp, with a shader folder, made for the host platform alone.
    const String package = PathJoin(projectDir.AsView(), u8"Plugins/Lamp");
    REQUIRE(CreateDirectories(PathJoin(package.AsView(), u8"Data/Engine/Shaders").AsView()));
    foundation::runtime::PluginManifest manifest;
    manifest.id = String(u8"lamp");
    manifest.version = String(u8"1.0.0");
    manifest.engineVersion = String(engine::project::kEngineVersionString);
    manifest.parts.PushBack(foundation::runtime::PluginManifestPart{String(u8"Engine")});
    manifest.platforms.PushBack(foundation::runtime::PluginPlatform{String(GetHostPlatformName())});
    MemoryStream xml;
    REQUIRE(foundation::runtime::WritePluginManifest(manifest, xml).IsOk());
    REQUIRE(WriteFile(PathJoin(package.AsView(), u8"Plugin.xml").AsView(), xml.Bytes()).IsOk());

    foundation::runtime::EnabledPlugin entry;
    entry.id = String(u8"lamp");
    entry.path = String(u8"Plugins/Lamp");
    project->Settings().plugins.PushBack(Move(entry));

    const Array<String> host = editor::detail::PluginShaderFolders(*project, u8"", GetHostPlatformName());
    REQUIRE(host.Size() == 1u);
    CHECK(host[0] == PathJoin(package.AsView(), u8"Data/Engine/Shaders"));
    CHECK(editor::detail::PluginShaderFolders(*project, u8"", u8"Web").IsEmpty()); // the plugin is not made for it

    project->Settings().plugins.Clear();
    CHECK(editor::detail::PluginShaderFolders(*project, u8"", GetHostPlatformName()).IsEmpty()); // not enabled

    project.Reset();
    NukeTree(projectDir.AsView());
}

TEST_CASE("export: template create recognizes a WEB build dir (player page + web sidecars)")
{
    // A wasm build dir holds the browser player page (html) and js/wasm sidecars, not a host
    // executable. CreateTemplate must synthesize a platform "Web" template whose player is the
    // page: the reusable web export template. The player fetches the dist from the serving
    // folder, so nothing project-specific is inside.
    const String dir = TempDir(u8"scratch_web_template_src");
    const String dest = TempDir(u8"scratch_web_template_out");
    NukeTree(dir.AsView());
    NukeTree(dest.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    SaveText(root, u8"Player.html", u8"<html>player page</html>");
    SaveText(root, u8"Player.js", u8"// glue");
    SaveText(root, u8"Player.wasm", u8"\0asm");
    SaveText(root, u8"serve.py", u8"# server");
    SaveText(root, u8"Player.runtime-libs",
             u8"Player.js\nPlayer.wasm\nserve.py\n");

    String id, outDir;
    REQUIRE(editor::CreateTemplate(dir.AsView(), dest.AsView(),
                                   editor::TemplateOutput::ExportFolder, &id, &outDir)
                .IsOk());

    foundation::vfs::NativeFileSystem out(outDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate created;
    REQUIRE(editor::LoadTemplateManifest(out, created).IsOk());
    CHECK(created.platform == u8"Web");
    CHECK(created.compiler == u8"Emscripten");
    CHECK(created.playerBinary == u8"Player.html");
    REQUIRE(created.sidecars.Size() == 3u);
    CHECK(created.sidecars[0] == u8"Player.js");
    CHECK(created.sidecars[1] == u8"Player.wasm");
    CHECK(created.sidecars[2] == u8"serve.py");
    // The bundle holds the page and every sidecar.
    CHECK(out.Exists(u8"Player.html"));
    CHECK(out.Exists(u8"Player.js"));
    CHECK(out.Exists(u8"Player.wasm"));
    CHECK(out.Exists(u8"serve.py"));

    NukeTree(dir.AsView());
    NukeTree(dest.AsView());
}

TEST_CASE("export: template create recognizes an ANDROID build dir (the app's library + its Gradle project)")
{
    // An Android build dir (Bin/<Config>/Android64-<Compiler>) holds the player as the library the
    // app loads and the app's Gradle project beside it, listed in the runtime-libs. The template
    // takes its platform from the directory, whatever host packages it, and carries the project's
    // files in their folders.
    const String bin = TempDir(u8"scratch_android_template_src");
    const String dir = PathJoin(bin.AsView(), u8"RelWithDebInfo/Android64-Clang");
    const String dest = TempDir(u8"scratch_android_template_out");
    NukeTree(bin.AsView());
    NukeTree(dest.AsView());
    REQUIRE(CreateDirectories(PathJoin(dir.AsView(), u8"android/app").AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());

    SaveText(root, u8"libPlayer.so", u8"\x7f" u8"ELF");
    SaveText(root, u8"THIRD-PARTY-NOTICES.txt", u8"notices");
    SaveText(root, u8"android/settings.gradle", u8"// settings");
    SaveText(root, u8"android/app/build.gradle", u8"// app");
    SaveText(root, u8"Player.runtime-libs",
             u8"THIRD-PARTY-NOTICES.txt\nandroid/settings.gradle\nandroid/app/build.gradle\n");

    String id, outDir;
    REQUIRE(editor::CreateTemplate(dir.AsView(), dest.AsView(), editor::TemplateOutput::ExportFolder, &id, &outDir)
                .IsOk());

    foundation::vfs::NativeFileSystem out(outDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate created;
    REQUIRE(editor::LoadTemplateManifest(out, created).IsOk());
    CHECK(created.platform == u8"Android64");
    CHECK(created.config == u8"RelWithDebInfo");
    CHECK(created.compiler == u8"Clang");
    CHECK(created.playerBinary == u8"libPlayer.so");
    CHECK(id.AsView().Contains(u8"-android64-relwithdebinfo-"));
    REQUIRE(created.sidecars.Size() == 3u);
    CHECK(out.Exists(u8"libPlayer.so"));
    CHECK(out.Exists(u8"THIRD-PARTY-NOTICES.txt"));
    CHECK(out.Exists(u8"android/settings.gradle"));
    CHECK(out.Exists(u8"android/app/build.gradle"));
    // Its icon is the phone's.
    created.directory = outDir;
    CHECK(editor::TemplateIconSvg(created, foundation::core::DefaultAllocator()) ==
          editor::BuiltInTemplateIconSvg(u8"phone"));

    // A file each platform's build makes of the player.
    CHECK(editor::ExportPlayerFile(u8"Android64", u8"Player") == u8"libPlayer.so");
    CHECK(editor::ExportPlayerFile(u8"Win64", u8"Player") == u8"Player.exe");
    CHECK(editor::ExportPlayerFile(u8"Linux64", u8"Player") == u8"Player");
    CHECK(editor::ExportPlayerFile(u8"Mac64", u8"Player") == u8"Player");

    NukeTree(bin.AsView());
    NukeTree(dest.AsView());
}

TEST_CASE("export: a Web preset stages the browser player + a WGSL shader pack")
{
    // The full web export pipeline: a preset for platform Web resolves to the imported Web
    // template and produces a served-folder dist (the player page, js, wasm, serve.py,
    // Content.pak, player.xml and a WGSL-format shaders.dpak). This is the export-from-editor
    // flow; the output folder is directly servable (serve.py) and the player fetches the dist.
    const String projectDir = TempDir(u8"scratch_webexport_proj");
    const String rootDir = TempDir(u8"scratch_webexport_root");
    const String toolDir = TempDir(u8"scratch_webexport_tool");
    const String outRoot = TempDir(u8"scratch_webexport_out");
    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"WebExportTest", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(project->SaveSettings().IsOk());

    // An installed Web template (the shape `--template create <wasm build dir>` produces).
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), u8"web-template").AsView()));
    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate web;
    web.id = String(TEMPLATE_ID_PREFIX u8"-web-debug-test");
    web.platform = String(u8"Web");
    web.compiler = String(u8"Emscripten");
    web.playerBinary = String(u8"Player.html");
    web.sidecars.PushBack(String(u8"Player.js"));
    web.sidecars.PushBack(String(u8"Player.wasm"));
    web.sidecars.PushBack(String(u8"serve.py"));
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), web, u8"web-template/template.xml")
                .IsOk());
    foundation::vfs::NativeFileSystem webDirFs(PathJoin(rootDir.AsView(), u8"web-template").AsView(), foundation::core::DefaultAllocator());
    SaveText(webDirFs, u8"Player.html", u8"<html>player</html>");
    SaveText(webDirFs, u8"Player.js", u8"// glue");
    SaveText(webDirFs, u8"Player.wasm", u8"\0asm");
    SaveText(webDirFs, u8"serve.py", u8"# server");

    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    editor::TemplateRegistry registry;
    registry.Refresh(rootDir.AsView(), &rootFs, toolDir.AsView(), &toolFs);

    editor::ExportPreset preset;
    preset.name = String(u8"Web Build");
    preset.platform = String(u8"Web"); // resolves to the Web template by platform
    preset.outputSubdir = String(u8"web");

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult result;
    REQUIRE(
        editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result)
            .IsOk());

    // The served folder: page, sidecars, content and the engine shader pack.
    foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(distFs.Exists(u8"Player.html"));
    CHECK(distFs.Exists(u8"Player.js"));
    CHECK(distFs.Exists(u8"Player.wasm"));
    CHECK(distFs.Exists(u8"serve.py"));
    // A web dist ships two variant content paks (BC for desktop browsers, ASTC for mobile), and the
    // wasm boot picks one by the adapter's compressed-texture family. There is no single Content.pak.
    CHECK(distFs.Exists(u8"Content-bc.pak"));
    CHECK(distFs.Exists(u8"Content-astc.pak"));
    CHECK_FALSE(distFs.Exists(u8"Content.pak"));
    CHECK(distFs.Exists(u8"player.xml"));
    // A single shader pack (keyed by platform, independent of texture compression) at the same
    // Data/ layout a desktop dist stages: the web player fetches Data/.dataroot and
    // Data/Engine/Shaders/shaders.dpak into MEMFS.
    CHECK(distFs.Exists(u8"Data/.dataroot"));
    CHECK(distFs.Exists(u8"Data/Engine/Shaders/shaders.dpak"));
    CHECK_FALSE(distFs.Exists(u8"shaders.dpak")); // not at the serving-folder root

    // The pack is WGSL-format (the Web platform's runtime format), not SPIR-V/DXIL.
    {
        UniquePtr<IStream> packStream = distFs.Open(u8"Data/Engine/Shaders/shaders.dpak", FileMode::Read);
        REQUIRE(static_cast<bool>(packStream));
        foundation::shaders::CookedShaderPack pack;
        REQUIRE(pack.Read(*packStream).IsOk());
        CHECK(pack.Find(u8"tonemap", foundation::shaders::ShaderStage::Fragment,
                        foundation::shaders::ShaderFlags::None,
                        foundation::shaders::CookedShaderFormat::Wgsl) != nullptr);
        CHECK(pack.Find(u8"tonemap", foundation::shaders::ShaderStage::Fragment,
                        foundation::shaders::ShaderFlags::None,
                        foundation::shaders::CookedShaderFormat::SpirV) == nullptr);
    }

    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

// A distortion surface ships to the browser: its forward program, the offset template, cooks to
// WGSL, whose rules on where a texture is sampled are the strictest. It has no G-buffer variant: it
// never draws there.
TEST_CASE("export: a distortion surface cooks to WGSL for the web")
{
    GlobalTypeRegistry().Register(foundation::shaders::ShaderSource::StaticType());
    RegisterSerializable<foundation::shaders::ShaderSource>();
    pipeline::RegisterShaderAsset();
    foundation::shaders::Compiler* probe = nullptr;
    if (!foundation::shaders::createCompiler(foundation::shaders::CompilerDesc{}, probe).IsOk() ||
        probe == nullptr)
    {
        MESSAGE("DXC unavailable; skipping");
        return;
    }
    probe->Destroy();

    const String projectDir = TempDir(u8"scratch_export_distortion_proj");
    const String rootDir = TempDir(u8"scratch_export_distortion_root");
    const String toolDir = TempDir(u8"scratch_export_distortion_tool");
    const String outRoot = TempDir(u8"scratch_export_distortion_out");
    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Shimmer", {}, {})
                .IsOk());
    UniquePtr<editor::EditorProject> project =
        editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    {
        foundation::vfs::NativeFileSystem sources(project->SourcesRoot().AsView(),
                                                  DefaultAllocator());
        SaveText(sources, u8"shimmer.hlsl",
                 u8"// surface: distortion\n"
                 u8"properties\n{\n    float   DistortionStrength = 0.2;\n    Texture Noise;\n"
                 u8"    Sampler MainSampler;\n}\n"
                 u8"void Surface(SurfaceInput input, inout SurfaceOutput surface) {\n"
                 u8"    surface.distortion = Noise.Sample(MainSampler, input.uv + Time() * 0.2).rg * 2.0 - 1.0;\n"
                 u8"}\n");
        pipeline::ShaderAsset asset;
        pipeline::ShaderImporter::Import(u8"shimmer", u8"shimmer.hlsl", asset);
        foundation::content::Instance* inst = project->SourceDb().RootGroup()->CreateInstance(
            u8"shimmer", pipeline::ShaderAsset::StaticType());
        REQUIRE(inst != nullptr);
        REQUIRE(inst->WriteObject(asset).IsOk());
    }

    // An installed Web template, as the web export test has.
    REQUIRE(CreateDirectory(rootDir.AsView()));
    REQUIRE(CreateDirectory(PathJoin(rootDir.AsView(), u8"web-template").AsView()));
    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), DefaultAllocator());
    editor::ExportTemplate web;
    web.id = String(TEMPLATE_ID_PREFIX u8"-web-debug-test");
    web.platform = String(u8"Web");
    web.compiler = String(u8"Emscripten");
    web.playerBinary = String(u8"Player.html");
    web.sidecars.PushBack(String(u8"Player.js"));
    web.sidecars.PushBack(String(u8"Player.wasm"));
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), web, u8"web-template/template.xml")
                .IsOk());
    foundation::vfs::NativeFileSystem webDirFs(PathJoin(rootDir.AsView(), u8"web-template").AsView(),
                                               DefaultAllocator());
    SaveText(webDirFs, u8"Player.html", u8"<html>player</html>");
    SaveText(webDirFs, u8"Player.js", u8"// glue");
    SaveText(webDirFs, u8"Player.wasm", u8"\0asm");
    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), DefaultAllocator());
    editor::TemplateRegistry registry;
    registry.Refresh(rootDir.AsView(), &rootFs, toolDir.AsView(), &toolFs);

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::ShaderAssetBuilder>(TestDataRoot()), DefaultAllocator()));
    editor::ExportPreset preset;
    preset.name = String(u8"Web Build");
    preset.platform = String(u8"Web");
    preset.outputSubdir = String(u8"web");
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(),
                              false, &result)
                .IsOk());
    CHECK(result.content.cookFailed == 0u);

    foundation::shaders::CookedShaderPack pack;
    FileStream in(PathJoin(result.outputDir.AsView(), u8"Data/Engine/Shaders/shaders.dpak").AsView(),
                  FileMode::Read);
    REQUIRE(in.IsValid());
    REQUIRE(pack.Read(in).IsOk());
    using foundation::shaders::ShaderFlags;
    using foundation::shaders::ShaderStage;
    const auto wgsl = foundation::shaders::CookedShaderFormat::Wgsl;
    CHECK(pack.Find(u8"shimmer", ShaderStage::Fragment, ShaderFlags::NoMotion, wgsl) != nullptr);
    CHECK(pack.Find(u8"shimmer", ShaderStage::Fragment, ShaderFlags::GBuffer, wgsl) == nullptr);

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(rootDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

TEST_CASE("export: VariantsForPlatform - desktop single pak, web BC + ASTC siblings")
{
    const String projectDir = TempDir(u8"scratch_variants_proj");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"V", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));

    // Desktop: exactly one variant, empty key, the host Content.pak from Cooked/.
    const Array<editor::ContentVariant> desk =
        editor::VariantsForPlatform(*project, u8"Win64");
    REQUIRE(desk.Size() == 1u);
    CHECK(desk[0].key.IsEmpty());
    CHECK(desk[0].pakName == u8"Content.pak");
    CHECK(desk[0].cookedDir.AsView().EndsWith(u8"Cooked"));

    // Web: two complete variants, BC and ASTC, packed from sibling Cooked-web-*/ dirs (not under
    // Cooked/).
    const Array<editor::ContentVariant> web = editor::VariantsForPlatform(*project, u8"Web");
    REQUIRE(web.Size() == 2u);
    CHECK(web[0].key == u8"bc");
    CHECK(web[0].pakName == u8"Content-bc.pak");
    CHECK(web[0].cookedDir.AsView().EndsWith(u8"Cooked-web-bc"));
    CHECK(web[1].key == u8"astc");
    CHECK(web[1].pakName == u8"Content-astc.pak");
    CHECK(web[1].cookedDir.AsView().EndsWith(u8"Cooked-web-astc"));
    CHECK(web[0].targetId == u8"web-bc");
    CHECK(web[1].targetId == u8"web-astc");

    // Android: one Content.pak, cooked for the "android" target (ASTC) into a sibling Cooked-android/.
    const Array<editor::ContentVariant> android = editor::VariantsForPlatform(*project, u8"Android64");
    REQUIRE(android.Size() == 1u);
    CHECK(android[0].key == u8"android");
    CHECK(android[0].pakName == u8"Content.pak");
    CHECK(android[0].cookedDir.AsView().EndsWith(u8"Cooked-android"));
    CHECK(android[0].targetId == u8"android");
    CHECK(pipeline::CookTargetFor(u8"android").astc);
    CHECK_FALSE(pipeline::CookTargetFor(u8"android").bc);

    NukeTree(projectDir.AsView());
}

#if defined(HAS_PLUGIN_ANGELSCRIPT) || defined(HAS_PLUGIN_LUAU)
TEST_CASE("export: desktop Content.pak is byte-identical with a sibling target DB present (Q2)")
{
    // A materialized per-target DB (Cooked-web-astc/) is a sibling of Cooked/, so the desktop pack
    // (which walks Cooked/ recursively) can never sweep it in. Export the same project twice, once
    // clean and once with a junk-filled sibling target DB present, and assert the desktop
    // Content.pak is byte-for-byte identical. The startup script is only cookable content here (the
    // subject is the pak's bytes), so any enabled backend serves.
    RegisterScriptExportDeps();
    const ScriptSample sample = FirstScriptSample();

    const String projectDir = TempDir(u8"scratch_byteident_proj");
    const String distA = TempDir(u8"scratch_byteident_distA");
    const String distB = TempDir(u8"scratch_byteident_distB");
    NukeTree(projectDir.AsView());
    NukeTree(distA.AsView());
    NukeTree(distB.AsView());

    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"B", {}, {}).IsOk());
    {
        UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
        REQUIRE(static_cast<bool>(project));
        const String file = project->SourceFile(PathJoin(pipeline::kCodeGroup, sample.file).AsView());
        REQUIRE(CreateDirectories(PathParent(file.AsView())));
        REQUIRE(WriteFile(file.AsView(),
                          Span<const byte>(reinterpret_cast<const byte*>(sample.source.Data()),
                                           sample.source.Size()))
                    .IsOk());
        project->Settings().runBehaviorLanguage = String(sample.language);
        project->Settings().runBehaviorClass = String(sample.file);
        REQUIRE(project->SaveSettings().IsOk());
    }

    pipeline::BuilderRegistry registry{DefaultAllocator()};
    registry.Register(UniquePtr<pipeline::IAssetBuilder>(
        DefaultAllocator().New<pipeline::ScriptClassBuilder>(), DefaultAllocator()));

    const auto readPak = [](StringView dir) {
        foundation::vfs::NativeFileSystem fs(dir, foundation::core::DefaultAllocator());
        UniquePtr<IStream> s = fs.Open(project::kDistContentPak, FileMode::Read);
        REQUIRE(static_cast<bool>(s));
        Array<byte> bytes;
        bytes.Resize(static_cast<usize>(s->Size()));
        REQUIRE(s->Read(bytes.Data(), bytes.Size()) == bytes.Size());
        return bytes;
    };

    // Export 1: clean project.
    {
        UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
        editor::ExportStats stats;
        REQUIRE(editor::ExportProject(*project, distA.AsView(), registry, false, &stats).IsOk());
    }
    const Array<byte> pakA = readPak(distA.AsView());

    // Plant a junk-filled sibling target DB, then export again.
    {
        String siblingDir(projectDir);
        siblingDir.Append(u8"/Cooked-web-astc");
        REQUIRE(CreateDirectory(siblingDir.AsView()));
        String junk(siblingDir);
        junk.Append(u8"/junk.rasset");
        const StringView j = u8"NOT DESKTOP CONTENT";
        REQUIRE(WriteFile(junk.AsView(),
                          Span<const byte>(reinterpret_cast<const byte*>(j.Data()), j.Size()))
                    .IsOk());

        UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
        editor::ExportStats stats;
        REQUIRE(editor::ExportProject(*project, distB.AsView(), registry, false, &stats).IsOk());
    }
    const Array<byte> pakB = readPak(distB.AsView());

    // Byte-for-byte identical: the sibling target DB never leaked into the desktop pak.
    REQUIRE(pakA.Size() == pakB.Size());
    CHECK(MemCompare(pakA.Data(), pakB.Data(), pakA.Size()) == 0);

    NukeTree(projectDir.AsView());
    NukeTree(distA.AsView());
    NukeTree(distB.AsView());
}
#endif // HAS_PLUGIN_ANGELSCRIPT || HAS_PLUGIN_LUAU

TEST_CASE("export: player output name carries the executable or page extension (target-platform aware)")
{
    using editor::detail::PlayerOutputName;
    // Windows: a bare name gains .exe; an already-suffixed name is left alone (idempotent).
    CHECK(PlayerOutputName(u8"Win64", u8"MyGame", u8"Player.exe") == StringView(u8"MyGame.exe"));
    CHECK(PlayerOutputName(u8"Win64", u8"MyGame.exe", u8"x") == StringView(u8"MyGame.exe"));
    // Empty playerName falls back to the template binary (which may or may not already carry .exe).
    CHECK(PlayerOutputName(u8"Win64", u8"", u8"Player.exe") == StringView(u8"Player.exe"));
    CHECK(PlayerOutputName(u8"Win64", u8"", u8"Player") == StringView(u8"Player.exe"));
    // Non-Windows targets carry no executable suffix.
    CHECK(PlayerOutputName(u8"Linux64", u8"MyGame", u8"Player") == StringView(u8"MyGame"));
    // The web player is its page: a renamed one keeps .html, or the browser downloads it.
    CHECK(PlayerOutputName(u8"Web", u8"SkyHopper", u8"Player.html") == StringView(u8"SkyHopper.html"));
    CHECK(PlayerOutputName(u8"Web", u8"SkyHopper.html", u8"Player.html") == StringView(u8"SkyHopper.html"));
    CHECK(PlayerOutputName(u8"Web", u8"", u8"Player.html") == StringView(u8"Player.html"));
}

// --- The project's own packages ----------------------------------------------------------
TEST_CASE("export: ship output suffix is per-project and filesystem-safe")
{
    using editor::detail::ShipOutputSuffix;
    CHECK(ShipOutputSuffix(u8"PaperKid") == u8"-Ship-PaperKid");
    CHECK(ShipOutputSuffix(u8"My Game 2!") == u8"-Ship-My-Game-2-");
}

TEST_CASE("export: the NativeSample fixture pins the game-package conventions")
{
    // The committed reference project (Data/SampleProjects/NativeSample) must stay a valid input
    // to the package pipeline: its manifest enables its own package, whose Plugin.xml reads, names
    // the same id and lists every part kind, each with its folder.
    const String root = Format(u8"{}/Data/SampleProjects/NativeSample",
                               StringView(reinterpret_cast<const char8_t*>(TEST_SOURCE_DIR)));
    foundation::vfs::NativeFileSystem fs(root.AsView(), foundation::core::DefaultAllocator());
    engine::project::ProjectSettings settings;
    REQUIRE(engine::project::LoadProjectSettings(fs, settings).IsOk());
    CHECK(settings.name == u8"NativeSample");
    const foundation::runtime::EnabledPlugin* entry = settings.FindPlugin(u8"nativesample");
    REQUIRE(entry != nullptr);
    CHECK(entry->path == u8"Plugins/NativeSample");

    foundation::runtime::PluginManifest manifest;
    REQUIRE(foundation::runtime::LoadPluginManifest(PathJoin(root.AsView(), entry->path.AsView()).AsView(), manifest,
                                                    DefaultAllocator())
                .IsOk());
    CHECK(manifest.id == u8"nativesample");
    String why;
    CHECK(foundation::runtime::CheckPluginManifest(manifest, engine::project::kEngineVersionString, why));
    // Every part kind, each a folder with its CMakeLists (Integration.Plugins builds and loads them).
    for (foundation::runtime::PluginPartKind kind : foundation::runtime::kPluginPartKinds)
    {
        CAPTURE(foundation::runtime::PluginPartKindName(kind));
        CHECK(manifest.HasPart(kind));
        CHECK(fs.Exists(Format(u8"Plugins/NativeSample/NativeSample.{}/CMakeLists.txt", foundation::runtime::PluginPartKindName(kind)).AsView()));
    }
}

TEST_CASE("export: Add Native Code scaffolds the game's package with the parts asked for, and adds parts to it")
{
    const StringView dir = u8"scaffold-proj"; // harness cwd = .test-scratch
    NukeTree(dir);
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), dir, u8"My Scaffold 7!", {}, {}).IsOk());
    auto project = editor::EditorProject::Open(DefaultAllocator(), dir);
    REQUIRE(project);

    CHECK(editor::NativeTargetNameFromProjectName(u8"My Scaffold 7!") == u8"MyScaffold7");
    CHECK(editor::NativeTargetNameFromProjectName(u8"123!") == u8"Native"); // leading digits drop
    CHECK(editor::ProjectPackageDirs(*project).IsEmpty());
    CHECK_FALSE(editor::FindGamePackage(*project));

    using foundation::runtime::PluginPartKind;
    const PluginPartKind engine[] = {PluginPartKind::Engine};
    REQUIRE(editor::ScaffoldGamePackage(*project, Span<const PluginPartKind>(engine, 1)).IsOk());
    const foundation::runtime::EnabledPlugin* entry = project->Settings().FindPlugin(u8"myscaffold7");
    REQUIRE(entry != nullptr);
    CHECK(entry->path == u8"Plugins/MyScaffold7");

    // The manifest persisted; the package reads, and its part follows the fixture's shape.
    foundation::vfs::NativeFileSystem fs(dir, DefaultAllocator());
    engine::project::ProjectSettings reread;
    REQUIRE(engine::project::LoadProjectSettings(fs, reread).IsOk());
    CHECK(reread.FindPlugin(u8"myscaffold7") != nullptr);
    foundation::runtime::PluginManifest manifest;
    REQUIRE(foundation::runtime::LoadPluginManifest(PathJoin(dir, u8"Plugins/MyScaffold7").AsView(), manifest,
                                                    DefaultAllocator())
                .IsOk());
    CHECK(manifest.id == u8"myscaffold7");
    CHECK(manifest.name == u8"My Scaffold 7!");
    // A new package supports every platform a game exports to, Android among them.
    for (const editor::ExportPlatform& platform : editor::kExportPlatforms)
    {
        CHECK(manifest.FindPlatform(platform.tag) != nullptr);
    }
    CHECK(manifest.FindPlatform(u8"Android64") != nullptr);
    String why;
    CHECK(foundation::runtime::CheckPluginManifest(manifest, engine::project::kEngineVersionString, why));
    CHECK(fs.Exists(u8"Plugins/MyScaffold7/MyScaffold7.Engine/CMakeLists.txt"));
    CHECK(fs.Exists(u8"Plugins/MyScaffold7/MyScaffold7.Engine/MyScaffold7Engine.cpp"));
    const Array<String> packages = editor::ProjectPackageDirs(*project);
    REQUIRE(packages.Size() == 1u);
    CHECK(packages[0].AsView().EndsWith(u8"Plugins/MyScaffold7"));

    // A part it has is refused, and nothing is written over.
    CHECK(editor::ScaffoldGamePackage(*project, Span<const PluginPartKind>(engine, 1)).Code() == ErrorCode::AlreadyExists);

    // Parts it lacks are added, listed in load order whatever order they were asked in, each with its
    // service found at load.
    const PluginPartKind more[] = {PluginPartKind::Editor, PluginPartKind::Pipeline, PluginPartKind::Engine};
    REQUIRE(editor::ScaffoldGamePackage(*project, Span<const PluginPartKind>(more, 3)).IsOk());
    const Optional<editor::GamePackage> package = editor::FindGamePackage(*project);
    REQUIRE(package);
    REQUIRE(package->parts.Size() == 3u);
    CHECK(package->parts[0] == PluginPartKind::Engine);
    CHECK(package->parts[1] == PluginPartKind::Pipeline);
    CHECK(package->parts[2] == PluginPartKind::Editor);
    CHECK(fs.Exists(u8"Plugins/MyScaffold7/MyScaffold7.Pipeline/CMakeLists.txt"));
    CHECK(fs.Exists(u8"Plugins/MyScaffold7/MyScaffold7.Editor/MyScaffold7Editor.cpp"));
    CHECK_FALSE(fs.Exists(u8"Plugins/MyScaffold7/MyScaffold7.Tooling"));
    {
        Result<Array<byte>> source = ReadFile(PathJoin(dir, u8"Plugins/MyScaffold7/MyScaffold7.Pipeline/MyScaffold7Pipeline.cpp").AsView());
        REQUIRE(source.HasValue());
        const StringView text(reinterpret_cast<const utf8char*>(source.Value().Data()), source.Value().Size());
        CHECK(text.Contains(u8"context.Find<pipeline::PipelinePluginServices>()"));
        CHECK(text.Contains(u8"PLUGIN_PART(&Load, &Unload)"));
    }
    CHECK(project->Settings().plugins.Size() == 1u); // one entry, as before

    NukeTree(dir);
}


// A template carries its own icon (icon.svg, named by its manifest), which the editor shows for
// it. The icon is the platform's built-in one unless the template's maker names another (the Deck
// build's `handheld`) or supplies an .svg; an unknown name refuses the template. The host
// template, and a manifest without an icon, show the platform's built-in icon.
TEST_CASE("export: a created template carries its icon, the platform's unless one is named")
{
    const String base = TempDir(u8"scratch_createtmpl_icon");
    const String outFolder = TempDir(u8"scratch_createtmpl_icon_bundle");
    NukeTree(base.AsView());
    NukeTree(outFolder.AsView());

    String leaf(GetHostPlatformName());
    leaf += u8"-GCC";
    const String binDir = PathJoin(
        PathJoin(PathJoin(base.AsView(), u8"Bin").AsView(), u8"Release").AsView(), leaf.AsView());
    REQUIRE(CreateDirectories(binDir.AsView()));
    foundation::vfs::NativeFileSystem binFs(binDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(binFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");

    const auto create = [&](editor::TemplateIdentity identity)
    {
        return editor::CreateTemplate(binDir.AsView(), outFolder.AsView(),
                                      editor::TemplateOutput::ExportFolder, nullptr, nullptr, identity);
    };
    // The icon the bundle's manifest names, as the editor reads it.
    const auto bundledIcon = [&outFolder]()
    {
        foundation::vfs::NativeFileSystem bundleFs(outFolder.AsView(), foundation::core::DefaultAllocator());
        editor::ExportTemplate manifest;
        REQUIRE(editor::LoadTemplateManifest(bundleFs, manifest).IsOk());
        CHECK(manifest.icon == editor::kTemplateIconFile);
        manifest.directory = outFolder;
        return editor::TemplateIconSvg(manifest, foundation::core::DefaultAllocator());
    };

    // No icon named: the platform's built-in one, in the bundle and named by the manifest.
    REQUIRE(create({}).IsOk());
    const StringView platformIcon =
        editor::BuiltInTemplateIconSvg(editor::DefaultTemplateIconName(GetHostPlatformName()));
    REQUIRE_FALSE(platformIcon.IsEmpty());
    CHECK(bundledIcon() == platformIcon);

    // Each export platform's own icon; a platform not among them gets the plain desktop.
    CHECK(editor::DefaultTemplateIconName(u8"Android64") == u8"phone");
    CHECK(editor::DefaultTemplateIconName(u8"Web") == u8"web");
    CHECK(editor::DefaultTemplateIconName(u8"Mac64") == u8"desktop");
    CHECK(editor::ExportPlatformList() == u8"Linux64, Win64, Web, Android64");

    // A built-in one by name: the Deck build's handheld.
    editor::TemplateIdentity handheld;
    handheld.icon = u8"handheld";
    REQUIRE(create(handheld).IsOk());
    CHECK(bundledIcon() == editor::BuiltInTemplateIconSvg(u8"handheld"));

    // An .svg the maker supplies is copied in.
    const StringView own = u8"<svg viewBox=\"0 0 24 24\"><circle cx=\"12\" cy=\"12\" r=\"9\"/></svg>";
    SaveText(binFs, u8"own.svg", own);
    editor::TemplateIdentity custom;
    const String ownPath = PathJoin(binDir.AsView(), u8"own.svg");
    custom.icon = ownPath.AsView();
    REQUIRE(create(custom).IsOk());
    CHECK(bundledIcon() == own);

    // An unknown name, or an .svg that is not there, refuses the template.
    editor::TemplateIdentity unknown;
    unknown.icon = u8"toaster";
    CHECK_FALSE(create(unknown).IsOk());
    editor::TemplateIdentity missing;
    missing.icon = u8"/nowhere/at/all.svg";
    CHECK_FALSE(create(missing).IsOk());

    // Refused before anything is written: an installed bundle of that id still stands (Install
    // must not delete it first).
    const String root = TempDir(u8"scratch_createtmpl_icon_root");
    NukeTree(root.AsView());
    String installedId, installedDir;
    REQUIRE(editor::CreateTemplate(binDir.AsView(), root.AsView(), editor::TemplateOutput::Install, &installedId,
                                   &installedDir)
                .IsOk());
    CHECK_FALSE(editor::CreateTemplate(binDir.AsView(), root.AsView(), editor::TemplateOutput::Install, nullptr,
                                       nullptr, unknown)
                    .IsOk());
    foundation::vfs::NativeFileSystem installedFs(installedDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(installedFs.Exists(u8"template.xml"));
    CHECK(installedFs.Exists(editor::kTemplateIconFile));
    NukeTree(root.AsView());

    // The host template (no bundle icon) and an unreadable icon show the platform's built-in one.
    editor::ExportTemplate host;
    host.platform = String(u8"Web");
    host.isHost = true;
    CHECK(editor::TemplateIconSvg(host, foundation::core::DefaultAllocator()) ==
          editor::BuiltInTemplateIconSvg(u8"web"));
    host.icon = String(u8"gone.svg");
    host.directory = outFolder;
    CHECK(editor::TemplateIconSvg(host, foundation::core::DefaultAllocator()) ==
          editor::BuiltInTemplateIconSvg(u8"web"));

    NukeTree(base.AsView());
    NukeTree(outFolder.AsView());
}

namespace
{
    // A plugin package on disk: its Plugin.xml (supported on `platforms`) and, for the host's
    // platform, one deploy file.
    void WritePackage(StringView dir, StringView id, StringView version, std::initializer_list<StringView> platforms)
    {
        NukeTree(dir);
        REQUIRE(CreateDirectories(PathJoin(dir, u8"Deploy").AsView()));
        foundation::runtime::PluginManifest manifest;
        manifest.id = String(id);
        manifest.version = String(version);
        manifest.engineVersion = String(engine::project::kEngineVersionString);
        manifest.parts.PushBack(foundation::runtime::PluginManifestPart{String(u8"Engine")});
        for (StringView platform : platforms)
        {
            foundation::runtime::PluginPlatform entry{String(platform)};
            if (platform == GetHostPlatformName())
            {
                entry.deploy.PushBack(Format(u8"Deploy/{}-runtime.bin", id));
            }
            manifest.platforms.PushBack(Move(entry));
        }
        MemoryStream xml;
        REQUIRE(foundation::runtime::WritePluginManifest(manifest, xml).IsOk());
        REQUIRE(WriteFile(PathJoin(dir, u8"Plugin.xml").AsView(), xml.Bytes()).IsOk());
        const String deploy = Format(u8"{} runtime\n", id);
        REQUIRE(WriteFile(PathJoin(dir, Format(u8"Deploy/{}-runtime.bin", id).AsView()).AsView(),
                          Span<const byte>(reinterpret_cast<const byte*>(deploy.Data()), deploy.Size()))
                    .IsOk());
    }
}

// A template records the plugins its player links (the build's <player>.plugins), each with its
// version, and carries each one's Plugin.xml and deploy files for its platform, so an export has them
// with no engine checkout.
TEST_CASE("export: a created template records the plugins its player links and carries their package files")
{
    const String base = TempDir(u8"scratch_tmpl_plugins");
    const String root = TempDir(u8"scratch_tmpl_plugins_root");
    const String package = TempDir(u8"scratch_tmpl_plugins_pkg");
    NukeTree(base.AsView());
    NukeTree(root.AsView());
    WritePackage(package.AsView(), u8"steamish", u8"1.4.0", {GetHostPlatformName()});

    String leaf(GetHostPlatformName());
    leaf += u8"-Clang";
    const String binDir = PathJoin(PathJoin(PathJoin(base.AsView(), u8"Bin").AsView(), u8"Release").AsView(), leaf.AsView());
    REQUIRE(CreateDirectories(binDir.AsView()));
    foundation::vfs::NativeFileSystem binFs(binDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(binFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    SaveText(binFs, u8"Player.plugins", Format(u8"steamish|{}\n", package).AsView());

    String createdId, createdDir;
    REQUIRE(editor::CreateTemplate(binDir.AsView(), root.AsView(), editor::TemplateOutput::Install, &createdId, &createdDir).IsOk());
    foundation::vfs::NativeFileSystem bundleFs(createdDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(bundleFs.Exists(u8"plugins/steamish/Plugin.xml"));
    CHECK(bundleFs.Exists(u8"plugins/steamish/Deploy/steamish-runtime.bin"));
    const Array<foundation::runtime::LinkedPluginFolder> listed = foundation::runtime::ReadLinkedPluginFolders(createdDir.AsView(), u8"Player");
    REQUIRE(listed.Size() == 1u);
    CHECK(listed[0].packageDir == PathJoin(createdDir.AsView(), u8"plugins/steamish")); // the bundle's copy

    editor::ExportTemplate read;
    REQUIRE(editor::LoadTemplateManifest(bundleFs, read).IsOk());
    REQUIRE(read.plugins.Size() == 1u);
    CHECK(read.plugins[0].id == u8"steamish");
    CHECK(read.plugins[0].version == u8"1.4.0");

    NukeTree(base.AsView());
    NukeTree(root.AsView());
    NukeTree(package.AsView());
}

// Which player a dist runs, from the plugins the project enables on the preset's platform: the
// template's when it carries them all at a recent enough version, one built for the project
// otherwise (its own package enabled there, a plugin the template lacks or carries older), and no
// export at all for an entry enabled on a platform its plugin does not support or a plugin no
// package holds.
TEST_CASE("export: the template's player when it carries the project's plugins, a built one when not, a refusal when they cannot ship")
{
    const String projectDir = TempDir(u8"scratch_choose_player");
    const String carriedDir = TempDir(u8"scratch_choose_player_carried");
    NukeTree(projectDir.AsView());
    const StringView host = GetHostPlatformName();
    const StringView other = host == StringView(u8"Linux64") ? StringView(u8"Win64") : StringView(u8"Linux64");
    WritePackage(carriedDir.AsView(), u8"carried", u8"1.0.0", {host});
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Choose", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);

    // The template's player lists the carried plugin (as the host template does from Bin).
    editor::ExportTemplate tmpl;
    tmpl.id = String(u8"test-template");
    tmpl.directory = TempDir(u8"scratch_choose_player_tmpl");
    NukeTree(tmpl.directory.AsView());
    REQUIRE(CreateDirectories(tmpl.directory.AsView()));
    {
        foundation::vfs::NativeFileSystem fs(tmpl.directory.AsView(), foundation::core::DefaultAllocator());
        SaveText(fs, u8"Player.plugins", Format(u8"carried|{}\n", carriedDir).AsView());
    }
    tmpl.plugins.PushBack(editor::TemplatePlugin{String(u8"carried"), String(u8"1.0.0")});

    const auto enable = [&](StringView id, StringView path, std::initializer_list<StringView> platforms)
    {
        project->Settings().plugins.Clear();
        foundation::runtime::EnabledPlugin entry;
        entry.id = String(id);
        entry.path = String(path);
        for (StringView platform : platforms)
            entry.platforms.PushBack(String(platform));
        project->Settings().plugins.PushBack(Move(entry));
    };

    // Carried, enabled here: the template's player, and the plugin's deploy files go with it.
    enable(u8"carried", u8"", {});
    editor::detail::PlayerChoice choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK(choice.refusal.IsEmpty());
    CHECK_FALSE(choice.build);
    REQUIRE(choice.enabled.Size() == 1u);
    // Enabled elsewhere only: absent here, so nothing to carry.
    enable(u8"carried", u8"", {other});
    choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK_FALSE(choice.build);
    CHECK(choice.enabled.IsEmpty());
    // Carried older than the version known: built.
    tmpl.plugins[0].version = String(u8"0.9.0");
    enable(u8"carried", u8"", {});
    choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK(choice.build);
    CHECK(choice.reason.AsView().Contains(u8"older than 1.0.0"));
    // Not carried at all: built.
    tmpl.plugins.Clear();
    choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK(choice.build);
    CHECK(choice.reason.AsView().Contains(u8"does not carry plugin 'carried'"));
    // The project's own package enabled here: built.
    WritePackage(PathJoin(projectDir.AsView(), u8"Plugins/Own").AsView(), u8"own", u8"0.1.0", {host});
    enable(u8"own", u8"Plugins/Own", {});
    choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK(choice.build);
    CHECK(choice.reason.AsView().Contains(u8"the project's own package 'own'"));
    // Named on a platform its manifest lacks: refused.
    WritePackage(PathJoin(projectDir.AsView(), u8"Plugins/Elsewhere").AsView(), u8"elsewhere", u8"0.1.0", {other});
    enable(u8"elsewhere", u8"Plugins/Elsewhere", {host});
    choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK(choice.refusal.AsView().Contains(u8"is enabled on"));
    CHECK(choice.refusal.AsView().Contains(u8"which it does not support"));
    // A plugin in no package: refused.
    enable(u8"nowhere_at_all", u8"", {});
    choice = editor::detail::ChoosePlayer(*project, tmpl, host);
    CHECK(choice.refusal.AsView().Contains(u8"plugin 'nowhere_at_all' is in no package"));

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(carriedDir.AsView());
    NukeTree(tmpl.directory.AsView());
}

// An export whose template carries the project's plugins ships the template's player, with each
// enabled plugin's deploy files beside it and the result saying which player it is; a template
// export of a project that needs its own player is refused and told to export natively; an export
// the plugins cannot ship is refused, with the reason, and writes nothing.
TEST_CASE("export: ExportOne ships an enabled plugin's deploy files beside the template's player, and refuses what cannot ship")
{
    const String projectDir = TempDir(u8"scratch_export_plugins_proj");
    const String toolDir = TempDir(u8"scratch_export_plugins_tool");
    const String outRoot = TempDir(u8"scratch_export_plugins_out");
    const String package = TempDir(u8"scratch_export_plugins_pkg");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    WritePackage(package.AsView(), u8"carried", u8"1.0.0", {GetHostPlatformName()});
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Plugins Export", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    foundation::runtime::EnabledPlugin entry;
    entry.id = String(u8"carried");
    project->Settings().plugins.PushBack(Move(entry));
    REQUIRE(project->SaveSettings().IsOk());

    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    SaveText(toolFs, u8"Player.plugins", Format(u8"carried|{}\n", package).AsView());
    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs); // the host template, which records the plugin

    editor::ExportPreset preset;
    preset.name = String(u8"Host Build");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"host");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result).IsOk());
    foundation::vfs::NativeFileSystem distFs(result.outputDir.AsView(), foundation::core::DefaultAllocator());
    CHECK(distFs.Exists(GetExecutableName(u8"Player").AsView()));
    CHECK(distFs.Exists(u8"carried-runtime.bin")); // beside the player
    CHECK(result.playerReason.AsView().Contains(u8"carries every plugin"));

    // A plugin the template does not carry: the game needs its own player, which a template export
    // never builds, so it is refused and told to export natively (it used to build one unasked).
    const String ownPackage = TempDir(u8"scratch_export_plugins_own");
    WritePackage(ownPackage.AsView(), u8"uncarried", u8"1.0.0", {GetHostPlatformName()});
    {
        foundation::runtime::EnabledPlugin uncarried; // the project's own package
        uncarried.id = String(u8"uncarried");
        uncarried.path = String(ownPackage);
        project->Settings().plugins.PushBack(Move(uncarried));
        editor::ExportResult template_;
        CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &template_).IsOk());
        CHECK(template_.refusal.AsView().Contains(u8"needs its own player"));
        CHECK(template_.refusal.AsView().Contains(u8"make 'Host Build' a native export"));
        project->Settings().plugins.PopBack();
        NukeTree(ownPackage.AsView());
    }

    // A plugin no package holds: refused, with the reason.
    project->Settings().plugins[0].id = String(u8"missing_plugin");
    editor::ExportResult refused;
    CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &refused).IsOk());
    CHECK(refused.refusal.AsView().Contains(u8"plugin 'missing_plugin' is in no package"));

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    NukeTree(package.AsView());
}

// A plugin's export hooks run once a dist is staged, in the order they were added, over the staged
// folder; one that fails fails the export, its reason in the result.
TEST_CASE("export: ExportOne runs the plugins' export hooks over the staged dist, and a failing one fails it")
{
    const String projectDir = TempDir(u8"scratch_export_hooks_proj");
    const String toolDir = TempDir(u8"scratch_export_hooks_tool");
    const String outRoot = TempDir(u8"scratch_export_hooks_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Hooked", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs);
    editor::ExportPreset preset;
    preset.name = String(u8"Host Build");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"host");
    pipeline::BuilderRegistry builders{DefaultAllocator()};

    editor::ExportPluginServices hooks(DefaultAllocator());
    Array<String> ran;
    REQUIRE(hooks.AddHook(u8"first", [&ran](const editor::ExportHookContext& at) -> String
                          {
                              ran.PushBack(String(u8"first"));
                              CHECK(FileExists(PathJoin(at.outputDir, u8"player.xml").AsView())); // after staging
                              CHECK(at.preset->name == u8"Host Build");
                              return String{};
                          }));
    REQUIRE(hooks.AddHook(u8"second", [&ran](const editor::ExportHookContext&) -> String
                          {
                              ran.PushBack(String(u8"second"));
                              return String{};
                          }));
    CHECK_FALSE(hooks.AddHook(u8"empty", editor::ExportHook{}));
    editor::ExportResult result;
    REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result, {}, true,
                              nullptr, nullptr, nullptr, editor::ExportPlugins{nullptr, &hooks})
                .IsOk());
    REQUIRE(ran.Size() == 2u);
    CHECK(ran[0] == u8"first");
    CHECK(ran[1] == u8"second");

    REQUIRE(hooks.AddHook(u8"breaks", [](const editor::ExportHookContext&) -> String { return String(u8"no signing key"); }));
    editor::ExportResult failed;
    CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &failed, {}, true,
                                  nullptr, nullptr, nullptr, editor::ExportPlugins{nullptr, &hooks})
                    .IsOk());
    CHECK(failed.refusal == u8"export hook breaks: no signing key");

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}

#ifdef HAS_PLUGIN_ANGELSCRIPT
// A plugin whose Engine part gives scripts a type of its own (`Beacon`), as a platform service's
// facade would: what the per-platform script check is about.
namespace scriptprobe
{
    struct Beacon
    {
        f32 level = 0.0f;
        Beacon() = default;
        explicit Beacon(f32 value) : level(value) {}
    };
    REFLECT_VALUE(Beacon, "rtti::scriptprobe")
    {
        builder.Property<&Beacon::level>("level").Constructor<f32>();
    }
}

namespace
{
    constexpr char8_t kBeaconPlugin[] = u8"beaconplugin";

    void LoadBeacon(foundation::runtime::PluginContext& context)
    {
        scriptprobe::RttiRegisterValue_Beacon();
        context.Types().Register(TypeOf<scriptprobe::Beacon>());
    }
    const foundation::runtime::PluginPart* BeaconEngine()
    {
        static constexpr foundation::runtime::PluginPart part{kBeaconPlugin, foundation::runtime::PluginPartKind::Engine,
                                                              &LoadBeacon, nullptr};
        return &part;
    }

    // The beacon plugin linked as a host links it: its manifest (Linux64 and Win64) and its part.
    struct BeaconLinked
    {
        Array<byte> manifest;
        foundation::runtime::PluginPartEntryFn parts[1] = {&BeaconEngine};
        foundation::runtime::LinkedPlugin linked{};

        BeaconLinked()
        {
            foundation::runtime::PluginManifest m;
            m.id = String(kBeaconPlugin);
            m.version = String(u8"1.0.0");
            m.engineVersion = String(engine::project::kEngineVersionString);
            m.parts.PushBack(foundation::runtime::PluginManifestPart{String(u8"Engine")});
            m.platforms.PushBack(foundation::runtime::PluginPlatform{String(u8"Linux64")});
            m.platforms.PushBack(foundation::runtime::PluginPlatform{String(u8"Win64")});
            MemoryStream xml;
            REQUIRE(foundation::runtime::WritePluginManifest(m, xml).IsOk());
            for (byte b : xml.Bytes())
            {
                manifest.PushBack(b);
            }
            manifest.PushBack(byte{0});
            linked = foundation::runtime::LinkedPlugin{reinterpret_cast<const char8_t*>(manifest.Data()), parts, 1};
        }
    };

    // A script under the project's Code/: code, as the cook and the export's checks find it.
    void AddScript(editor::EditorProject& project, StringView fileName, StringView source)
    {
        const String file = project.SourceFile(PathJoin(pipeline::kCodeGroup, fileName).AsView());
        REQUIRE(CreateDirectories(PathParent(file.AsView())));
        REQUIRE(WriteFile(file.AsView(), Span<const byte>(reinterpret_cast<const byte*>(source.Data()), source.Size())).IsOk());
    }
}

// A plugin the project enables on Win64 only takes its types away from Linux64: a script using one
// passes the check for Win64 and is refused for Linux64, naming the script, the platform, the plugin
// and the line, and an export for Linux64 is refused with that reason before anything is cooked.
TEST_CASE("export: a script using a plugin's type is refused on a platform the plugin is not enabled on")
{
    RegisterScriptExportDeps();
    const String projectDir = TempDir(u8"scratch_export_script_plugins_proj");
    const String toolDir = TempDir(u8"scratch_export_script_plugins_tool");
    const String outRoot = TempDir(u8"scratch_export_script_plugins_out");
    const String package = TempDir(u8"scratch_export_script_plugins_pkg");
    WritePackage(package.AsView(), kBeaconPlugin, u8"1.0.0", {u8"Linux64", u8"Win64"});
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Script Plugins",
                                          editor::kNewProjectLanguages, {})
                .IsOk()); // AngelScript, its language, and no physics: the template carries none
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    foundation::runtime::EnabledPlugin entry;
    entry.id = String(kBeaconPlugin);
    entry.platforms.PushBack(String(u8"Win64"));
    project->Settings().plugins.PushBack(Move(entry));
    AddScript(*project, u8"Lamp.as",
              u8"double shine()\n{\n    Beacon b(2.0f);\n    return b.level;\n}\n");

    // The project's plugins as a Win64 host loads them: the beacon plugin is there.
    const BeaconLinked linked;
    foundation::runtime::SubsystemManager subsystems(DefaultAllocator());
    foundation::runtime::PluginHost host(DefaultAllocator(), subsystems, foundation::runtime::HostRole::Export,
                                         engine::project::kEngineVersionString, u8"Win64");
    REQUIRE(host.AddLinked(Span<const foundation::runtime::LinkedPlugin>(&linked.linked, 1)).IsOk());
    REQUIRE(host.Load(Span<const foundation::runtime::EnabledPlugin>(project->Settings().plugins.Data(),
                                                                     project->Settings().plugins.Size()))
                .loaded.Size() == 1u);

    CHECK(editor::detail::CheckScriptsOn(*project, &host, u8"Win64").IsEmpty());
    const String linux = editor::detail::CheckScriptsOn(*project, &host, u8"Linux64");
    CHECK(linux.AsView().Contains(u8"script 'Code/Lamp.as' cannot run on Linux64, where plugin(s) 'beaconplugin' are not enabled"));
    CHECK(linux.AsView().Contains(u8"line 3"));
    CHECK(editor::detail::CheckScriptsOn(*project, nullptr, u8"Linux64").IsEmpty()); // no host: nothing to check

    // The export for this host's platform is refused with it.
    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    // The template carries the beacon plugin and the scripts' language, so the export gets as far as the scripts.
    const String angelscript = PathJoin(PathParent(TestDataRoot()), u8"Code/Plugins/AngelScript");
    SaveText(toolFs, u8"Player.plugins",
             Format(u8"{}|{}\nangelscript|{}\n", StringView(kBeaconPlugin), package, angelscript).AsView());
    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs); // the host template, which carries the plugin
    editor::ExportPreset preset;
    preset.name = String(u8"Host Build");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"host");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    if (StringView(GetHostPlatformName()) == StringView(u8"Linux64"))
    {
        editor::ExportResult refused;
        CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false,
                                      &refused, {}, true, nullptr, nullptr, nullptr,
                                      editor::ExportPlugins{&host, nullptr})
                        .IsOk());
        CHECK(refused.refusal.AsView().Contains(u8"cannot run on Linux64"));
    }

    host.Unload();
    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    NukeTree(package.AsView());
}

// A behavior the project names is missing when no file or class of its code has its key in its
// language; a setting with no language beside it matches any. A missing one is offered the keys
// closest to it, a file moved into a folder first. The run behavior is named by its setting.
TEST_CASE("export: a behavior no file or class provides is missing, with the nearest keys")
{
    RegisterScriptExportDeps();
    const String projectDir = TempDir(u8"scratch_export_missing_behaviors");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Missing", editor::kNewProjectLanguages, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    AddScript(*project, u8"Pickups/Coin.as", u8"// a coin\n");
    AddScript(*project, u8"Door.as", u8"// a door\n");
    project->Settings().runBehaviorLanguage = String(u8"angelscript");
    project->Settings().runBehaviorClass = String(u8"Gam.as");

    using editor::NamedBehavior;
    using foundation::script::BehaviorClassKey;
    Array<NamedBehavior> named;
    named.PushBack(NamedBehavior{String(u8"Level1, entity Coin"), BehaviorClassKey{String(u8"angelscript"), String(u8"Coin.as")}});
    named.PushBack(NamedBehavior{String(u8"Level1, entity Gold"), BehaviorClassKey{String(u8"angelscript"), String(u8"Pickups/Coin.as")}});
    named.PushBack(NamedBehavior{String(u8"a setting"), BehaviorClassKey{String{}, String(u8"Door.as")}});
    named.PushBack(NamedBehavior{String(u8"Level1, entity Exit"), BehaviorClassKey{String(u8"luau"), String(u8"Door.as")}});
    editor::CollectSettingBehaviors(*project, nullptr, named);
    REQUIRE(named.Size() == 5u);
    CHECK(named[4].where == u8"the project's setting 'runBehaviorClass'");
    CHECK(named[4].key == BehaviorClassKey{String(u8"angelscript"), String(u8"Gam.as")});

    const Array<editor::MissingBehavior> missing = editor::FindMissingBehaviors(*project, Span<const NamedBehavior>(named.Data(), named.Size()));
    REQUIRE(missing.Size() == 3u);
    CHECK(missing[0].where == u8"Level1, entity Coin");
    REQUIRE(missing[0].nearest.Size() >= 1u);
    CHECK(missing[0].nearest[0] == u8"Pickups/Coin.as"); // the file, moved into a folder
    CHECK(editor::DescribeMissingBehavior(missing[0]) ==
          u8"Level1, entity Coin: no angelscript behavior 'Coin.as' (nearest: Pickups/Coin.as)");
    CHECK(missing[1].where == u8"Level1, entity Exit"); // Door.as is AngelScript, not Luau
    CHECK(missing[1].nearest.IsEmpty());                // nothing of Luau's
    CHECK(missing[2].key.key == u8"Gam.as");
    CHECK(missing[2].nearest.IsEmpty()); // no key is near enough to offer
    project.Reset();
    NukeTree(projectDir.AsView());
}

// The check a host runs after a cook reads every scene, so it runs only when the keys the code
// provides changed since its last run: the first time, then after a file is added, not after a cook
// that changed no code.
TEST_CASE("export: the named-behavior check runs again only when the code's keys changed")
{
    RegisterScriptExportDeps();
    const String projectDir = TempDir(u8"scratch_export_behavior_check_runs");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Runs", editor::kNewProjectLanguages, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    REQUIRE(project->SourceDb().RootGroup()->CreateInstance(u8"Level1", foundation::scene::SceneDocument::StaticType()) != nullptr);
    usize scans = 0;
    const editor::SceneReferenceScanner scanner =
        [&scans](foundation::content::Instance&, foundation::content::ContentDatabase&, editor::SceneReferences& out)
    {
        ++scans;
        out.behaviors.PushBack(foundation::script::BehaviorUse{{String(u8"angelscript"), String(u8"Coin.as")}, String(u8"Gold")});
    };
    editor::NamedBehaviorCheck check;
    Array<editor::MissingBehavior> missing;
    REQUIRE(check.RunIfCodeChanged(*project, nullptr, scanner, missing));
    CHECK(scans == 1u);
    REQUIRE(missing.Size() == 1u); // no Coin.as yet
    CHECK_FALSE(check.RunIfCodeChanged(*project, nullptr, scanner, missing)); // the code is as it was
    CHECK(scans == 1u);
    AddScript(*project, u8"Coin.as", u8"// a coin\n");
    REQUIRE(check.RunIfCodeChanged(*project, nullptr, scanner, missing));
    CHECK(scans == 2u);
    CHECK(missing.IsEmpty());
    project.Reset();
    NukeTree(projectDir.AsView());
}

// An export whose scenes name a behavior the code does not provide is refused before anything is
// built, each one named with where it is; the scenes are read through the scanner the host gives.
TEST_CASE("export: an export naming a missing behavior is refused, saying where")
{
    RegisterScriptExportDeps();
    const String projectDir = TempDir(u8"scratch_export_missing_behavior_proj");
    const String toolDir = TempDir(u8"scratch_export_missing_behavior_tool");
    const String outRoot = TempDir(u8"scratch_export_missing_behavior_out");
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Missing", editor::kNewProjectLanguages, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    AddScript(*project, u8"Coin.as", u8"// a coin\n");
    foundation::content::Group* levels = project->SourceDb().RootGroup()->CreateGroup(u8"Levels");
    REQUIRE(levels != nullptr);
    REQUIRE(levels->CreateInstance(u8"Level1", foundation::scene::SceneDocument::StaticType()) != nullptr);
    // What the scene names, as the host's scan reads it.
    const editor::SceneReferenceScanner scanner =
        [](foundation::content::Instance&, foundation::content::ContentDatabase&, editor::SceneReferences& out)
    {
        out.behaviors.PushBack(foundation::script::BehaviorUse{{String(u8"angelscript"), String(u8"Coin.as")}, String(u8"Gold")});
        out.behaviors.PushBack(foundation::script::BehaviorUse{{String(u8"angelscript"), String(u8"Coins.as")}, String(u8"Silver")});
    };

    REQUIRE(CreateDirectory(toolDir.AsView()));
    foundation::vfs::NativeFileSystem toolFs(toolDir.AsView(), foundation::core::DefaultAllocator());
    SaveText(toolFs, GetExecutableName(u8"Player").AsView(), u8"#!player\n");
    const String angelscript = PathJoin(PathParent(TestDataRoot()), u8"Code/Plugins/AngelScript");
    SaveText(toolFs, u8"Player.plugins", Format(u8"angelscript|{}\n", angelscript).AsView());
    editor::TemplateRegistry registry;
    registry.Refresh(StringView{}, nullptr, toolDir.AsView(), &toolFs);
    editor::ExportPreset preset;
    preset.name = String(u8"Host Build");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"host");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    editor::ExportResult refused;
    CHECK_FALSE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &refused, {}, true, nullptr,
                                  &scanner, nullptr, editor::ExportPlugins{})
                    .IsOk());
    CHECK(refused.refusal.AsView().Contains(u8"Levels/Level1, entity Silver: no angelscript behavior 'Coins.as' (nearest: Coin.as)"));
    CHECK_FALSE(refused.refusal.AsView().Contains(u8"entity Gold")); // its behavior is there
    CHECK_FALSE(FileExists(PathJoin(outRoot.AsView(), u8"host").AsView())); // nothing was built

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(toolDir.AsView());
    NukeTree(outRoot.AsView());
}
#endif // HAS_PLUGIN_ANGELSCRIPT

TEST_CASE("export: a pruned or stripped asset's files are its own, never a dotted neighbour's")
{
    using editor::detail::FileOwnerReachable;
    HashMap<String, u8> paths;
    paths.InsertOrAssign(String(u8"Models/Rock"), u8{1});
    CHECK(FileOwnerReachable(u8"Models/Rock.rasset", paths));
    CHECK(FileOwnerReachable(u8"Models/Rock.geometry.bin", paths));
    // "Rock.2" is another asset: reaching (or stripping) "Rock" says nothing about it.
    CHECK_FALSE(FileOwnerReachable(u8"Models/Rock.2.rasset", paths));
    CHECK_FALSE(FileOwnerReachable(u8"Models/Rock.2.geometry.bin", paths));
    CHECK_FALSE(FileOwnerReachable(u8"Models/RockBig.rasset", paths));
    CHECK_FALSE(FileOwnerReachable(u8"Models/Rock.notes.txt", paths));
}

TEST_CASE("export: unreadable presets are set aside before the defaults are saved, never written over")
{
    const String dir = TempDir(u8"scratch_presets_damaged");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());
    const StringView damaged = u8"<presets><preset name=\"Web\"";
    REQUIRE(root.Save(editor::kExportPresetsFile, Span<const byte>(reinterpret_cast<const byte*>(damaged.Data()), damaged.Size()))
                .IsOk());

    editor::ExportPresetsController ctl;
    ctl.Load(root);
    CHECK(ctl.Count() == 1u); // the defaults, so the panel has something to show
    CHECK(ctl.LoadProblem().Contains(u8"export_presets.xml.unreadable"));
    const String aside = Format(u8"{}.unreadable", editor::kExportPresetsFile);
    Result<Array<byte>> kept = ReadFile(PathJoin(dir.AsView(), aside.AsView()).AsView());
    REQUIRE(kept.HasValue());
    CHECK(kept.Value().Size() == damaged.Size());

    // Saving now writes the presets file afresh; the damaged one stays beside it.
    REQUIRE(ctl.Save(*root.AsWritable()).IsOk());
    editor::ExportPresetsController reloaded;
    reloaded.Load(root);
    CHECK(reloaded.LoadProblem().IsEmpty());
    CHECK(root.Exists(aside.AsView()));
    NukeTree(dir.AsView());
}

TEST_CASE("export: unreadable editor settings are set aside before anything saves over them")
{
    namespace settings = foundation::settings;
    editor::RegisterEditorSettingsTypes();
    const String dir = TempDir(u8"scratch_editor_settings_damaged");
    NukeTree(dir.AsView());
    REQUIRE(CreateDirectory(dir.AsView()));
    foundation::vfs::NativeFileSystem root(dir.AsView(), foundation::core::DefaultAllocator());
    const StringView damaged = u8"<settings><sections";
    REQUIRE(root.Save(editor::kEditorSettingsFile, Span<const byte>(reinterpret_cast<const byte*>(damaged.Data()), damaged.Size()))
                .IsOk());

    settings::Settings store(foundation::core::DefaultAllocator());
    const Status loaded = editor::LoadEditorSettings(root, store);
    CHECK_FALSE(loaded.IsOk());
    CHECK(loaded.Code() != ErrorCode::NotFound);
    CHECK_FALSE(root.Exists(editor::kEditorSettingsFile));
    const String aside = Format(u8"{}.unreadable", editor::kEditorSettingsFile);
    CHECK(root.Exists(aside.AsView()));
    NukeTree(dir.AsView());
}

TEST_CASE("export: removing a template deletes the folder its manifest names, never a path from its id")
{
    const String rootDir = TempDir(u8"scratch_templates_remove_safe");
    const String victim = TempDir(u8"scratch_templates_victim");
    NukeTree(rootDir.AsView());
    NukeTree(victim.AsView());
    REQUIRE(CreateDirectories(rootDir.AsView()));
    REQUIRE(CreateDirectories(victim.AsView()));
    const StringView keep = u8"keep";
    REQUIRE(WriteFile(PathJoin(victim.AsView(), u8"f.txt").AsView(),
                      Span<const byte>(reinterpret_cast<const byte*>(keep.Data()), keep.Size()))
                .IsOk());

    // An id that is a path out of the root names no template there: nothing is deleted.
    const String escape = Format(u8"../{}", PathFilename(victim.AsView()));
    CHECK(editor::RemoveTemplate(rootDir.AsView(), escape.AsView()).Code() == ErrorCode::NotFound);
    CHECK(FileExists(PathJoin(victim.AsView(), u8"f.txt").AsView()));

    // A template whose folder was renamed by hand is still the one removed by its id.
    foundation::vfs::NativeFileSystem rootFs(rootDir.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate t;
    t.id = String(u8"web-release");
    t.platform = String(u8"Web");
    REQUIRE(editor::SaveTemplateManifest(*rootFs.AsWritable(), t, u8"renamed-by-hand/template.xml").IsOk());
    REQUIRE(editor::RemoveTemplate(rootDir.AsView(), u8"web-release").IsOk());
    CHECK_FALSE(DirectoryExists(PathJoin(rootDir.AsView(), u8"renamed-by-hand").AsView()));

    NukeTree(rootDir.AsView());
    NukeTree(victim.AsView());
}

TEST_CASE("export: importing a template whose id is a path is refused")
{
    const String src = TempDir(u8"scratch_templates_import_src");
    const String rootDir = TempDir(u8"scratch_templates_import_root");
    NukeTree(src.AsView());
    NukeTree(rootDir.AsView());
    REQUIRE(CreateDirectories(src.AsView()));
    foundation::vfs::NativeFileSystem srcFs(src.AsView(), foundation::core::DefaultAllocator());
    editor::ExportTemplate t;
    t.id = String(u8"../escaped");
    t.platform = String(u8"Web");
    REQUIRE(editor::SaveTemplateManifest(*srcFs.AsWritable(), t).IsOk());
    CHECK(editor::ImportTemplate(src.AsView(), rootDir.AsView()).Code() == ErrorCode::InvalidArgument);
    CHECK_FALSE(DirectoryExists(PathJoin(rootDir.AsView(), u8"../escaped").AsView()));
    NukeTree(src.AsView());
    NukeTree(rootDir.AsView());
}

TEST_CASE("export: the editor's Android SDK and JDK stand in for the environment's while set")
{
    const editor::ExportToolEnvironment was = editor::ExportToolEnvironment::Current();
    editor::ExportToolEnvironment started;
    started.androidHome = String(u8"/started/sdk");
    editor::EditorExportSettings settings;
    settings.androidSdk = String(u8"/chosen/sdk");
    settings.javaHome = String(u8"/chosen/jdk");
    editor::ApplyExportToolEnvironment(settings, started);
    CHECK(*GetEnvironmentVariable(editor::kAndroidHomeVariable) == StringView(u8"/chosen/sdk"));
    CHECK(*GetEnvironmentVariable(editor::kJavaHomeVariable) == StringView(u8"/chosen/jdk"));
    // Cleared, what the process started with comes back; none started, none.
    settings.androidSdk.Clear();
    settings.javaHome.Clear();
    editor::ApplyExportToolEnvironment(settings, started);
    CHECK(*GetEnvironmentVariable(editor::kAndroidHomeVariable) == StringView(u8"/started/sdk"));
    const Optional<String> jdk = GetEnvironmentVariable(editor::kJavaHomeVariable);
    CHECK((!jdk.HasValue() || jdk->IsEmpty()));
    // Put back as the test found them.
    editor::EditorExportSettings none;
    editor::ApplyExportToolEnvironment(none, was);
}

// A built player's configure: each script language on where the project enables it and off
// elsewhere, the plugins enabled there as the ones it links (none when none is), the plugins'
// definitions, and a name an earlier configure was given dropped when it is
// not given now (a project that took C# out, say).
TEST_CASE("export: a built player is configured with the project's languages and the plugins' definitions, dropping old ones")
{
    const String enabled[] = {String(u8"particles"), String(u8"angelscript")};
    const String definitions[] = {String(u8"-DGAME_CODE=/game"), String(u8"-DGAME_EXTRA=1")};
    const auto has = [](const editor::detail::PlayerBuildArguments& built, StringView arg)
    {
        bool found = false;
        for (const String& a : built.arguments)
        {
            found = found || a.AsView() == arg;
        }
        return found;
    };
    editor::detail::PlayerBuildArguments built =
        editor::detail::PlayerBuildArgumentsFor(Span<const String>(enabled, 2), Span<const String>(definitions, 2), {});
    CHECK(has(built, u8"-DOPTION_PLUGIN_ANGELSCRIPT=ON"));
    CHECK(has(built, u8"-DOPTION_PLUGIN_LUAU=OFF"));
    CHECK(has(built, u8"-DOPTION_PLUGIN_CSHARP=OFF"));
    CHECK(has(built, u8"-DENGINE_PLAYER_PLUGINS=particles;angelscript"));
    CHECK(has(built, u8"-DGAME_CODE=/game"));
    CHECK(has(built, u8"-DGAME_EXTRA=1"));
    CHECK(built.given == StringView(u8"GAME_CODE\nGAME_EXTRA\n"));

    // The next configure gives GAME_CODE alone: GAME_EXTRA is dropped from the cache.
    built = editor::detail::PlayerBuildArgumentsFor(Span<const String>(enabled, 2), Span<const String>(definitions, 1),
                                                    u8"GAME_CODE\nGAME_EXTRA\n");
    CHECK(has(built, u8"-UGAME_EXTRA"));
    CHECK_FALSE(has(built, u8"-UGAME_CODE"));
    CHECK(built.given == StringView(u8"GAME_CODE\n"));

    // No plugin enabled: the player links none of the engine's.
    built = editor::detail::PlayerBuildArgumentsFor({}, {}, {});
    CHECK(has(built, u8"-DENGINE_PLAYER_PLUGINS="));
}

// A plugin's player hook decides whether a project needs a player of its own (a language compiled
// into it): the export asks it with the plugins enabled on the platform, builds the player when it
// says so, with its definitions, and refuses with its name when it refuses.
TEST_CASE("export: a plugin's player hook chooses a player of the project's own, or refuses")
{
    const String projectDir = TempDir(u8"scratch_export_player_hook_proj");
    NukeTree(projectDir.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Player Hook", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(project);
    foundation::runtime::EnabledPlugin entry;
    entry.id = String(u8"particles"); // an official plugin, found in the engine's checkout
    project->Settings().plugins.PushBack(Move(entry));
    editor::ExportTemplate tmpl;
    tmpl.id = String(u8"test-template");
    tmpl.plugins.PushBack(editor::TemplatePlugin{String(u8"particles"), String(u8"9.9.9")}); // carried: no build for it
    const StringView host = GetHostPlatformName();

    // No hook: the template's player.
    editor::ExportPluginServices services(DefaultAllocator());
    CHECK_FALSE(editor::detail::ChoosePlayer(*project, tmpl, host, &services).build);

    String askedWith;
    bool refuse = false;
    REQUIRE(services.AddPlayerHook(u8"compiled", [&](const editor::PlayerHookContext& context)
                                   {
                                       askedWith.Clear();
                                       for (const String& id : context.enabled)
                                       {
                                           askedWith.Append(id.AsView());
                                       }
                                       editor::PlayerNeed need;
                                       if (refuse)
                                       {
                                           need.refusal = String(u8"not here");
                                           return need;
                                       }
                                       need.build = true;
                                       need.reason = String(u8"its code is compiled in");
                                       need.definitions.PushBack(String(u8"-DGAME_CODE=/game"));
                                       return need;
                                   }));
    editor::detail::PlayerChoice choice = editor::detail::ChoosePlayer(*project, tmpl, host, &services);
    CHECK(askedWith == StringView(u8"particles")); // asked with the plugins enabled there
    CHECK(choice.refusal.IsEmpty());
    CHECK(choice.build);
    CHECK(choice.reason == StringView(u8"its code is compiled in"));
    REQUIRE(choice.definitions.Size() == 1u);
    CHECK(choice.definitions[0] == StringView(u8"-DGAME_CODE=/game"));

    refuse = true;
    CHECK(editor::detail::ChoosePlayer(*project, tmpl, host, &services).refusal == StringView(u8"compiled: not here"));

    project.Reset();
    NukeTree(projectDir.AsView());
}

namespace plugincontent
{
    // An asset that may refer to one other (its product needs that one at runtime).
    class LinkedAsset final : public pipeline::Asset
    {
        RTTI_OBJECT(LinkedAsset, pipeline::Asset)
    public:
        Guid refers;
        void Serialize(ISerializer& ar) override
        {
            pipeline::Asset::Serialize(ar);
            foundation::core::Serialize(ar, "refers", refers);
        }
    };

    class LinkedProduct final : public ISerializable
    {
        RTTI_OBJECT(LinkedProduct, ISerializable)
    public:
        i32 value = 0;
        void Serialize(ISerializer& ar) override { foundation::core::Serialize(ar, "value", value); }
    };

    class LinkedBuilder final : public pipeline::DefaultAssetBuilder
    {
    public:
        [[nodiscard]] const TypeInfo* AssetType() const override { return &LinkedAsset::StaticType(); }
        [[nodiscard]] const TypeInfo* ProductType() const override { return &LinkedProduct::StaticType(); }
        void ScanDependencies(const pipeline::Asset& asset, pipeline::AssetBuildContext&, pipeline::AssetDependencies& out) override
        {
            const auto& linked = static_cast<const LinkedAsset&>(asset);
            if (!linked.refers.IsNil())
                out.references.PushBack(linked.refers);
        }
        [[nodiscard]] Status Build(const pipeline::Asset&, pipeline::AssetBuildContext& ctx) override
        {
            LinkedProduct product;
            product.value = 1;
            return ctx.output->WriteObject(product);
        }
    };
}
RTTI_DEFINE_OBJECT(plugincontent::LinkedAsset, "rtti::tests::export::plugincontent")
RTTI_DEFINE_OBJECT(plugincontent::LinkedProduct, "rtti::tests::export::plugincontent")

// A plugin's content ships only where the game reaches it, whether or not the preset prunes: the
// project's own asset refers to the plugin's glass, so it ships and the plugin's spare does not, until
// it is flagged Always Export; with the plugin off nothing of it ships, the reference kept as written.
TEST_CASE("export: a plugin's content ships where the project's reaches it or it is flagged, and not when the plugin is off")
{
    GlobalTypeRegistry().Register(plugincontent::LinkedAsset::StaticType());
    GlobalTypeRegistry().Register(plugincontent::LinkedProduct::StaticType());
    RegisterSerializable<plugincontent::LinkedAsset>();
    RegisterSerializable<plugincontent::LinkedProduct>();
    const String projectDir = TempDir(u8"scratch_export_plugin_content");
    const String outRoot = TempDir(u8"scratch_export_plugin_content_out");
    NukeTree(projectDir.AsView());
    NukeTree(outRoot.AsView());
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), projectDir.AsView(), u8"Lamps", {}, {}).IsOk());
    UniquePtr<editor::EditorProject> project = editor::EditorProject::Open(DefaultAllocator(), projectDir.AsView());
    REQUIRE(static_cast<bool>(project));
    REQUIRE(CreateDirectories(PathJoin(projectDir.AsView(), u8"Plugins/Lamp/Content").AsView()));
    project->Settings().EnablePlugin(u8"lamp").path = String(u8"Plugins/Lamp");
    REQUIRE(project->SaveSettings().IsOk());
    (void)project->RelinkPluginContent();

    foundation::content::Group* root = project->SourceDb().RootGroup();
    foundation::content::Group* lamp = root->CreateGroup(u8"Plugins")->CreateGroup(u8"lamp");
    const auto make = [](foundation::content::Group& group, StringView name, const Guid& refers)
    {
        foundation::content::Instance* record = group.CreateInstance(name, plugincontent::LinkedAsset::StaticType());
        REQUIRE(record != nullptr);
        plugincontent::LinkedAsset asset;
        asset.refers = refers;
        REQUIRE(record->WriteObject(asset).IsOk());
        return record->Id();
    };
    const Guid glass = make(*lamp, u8"glass", Guid{});
    const Guid spare = make(*lamp, u8"spare", Guid{});
    (void)make(*root, u8"post", glass);

    editor::TemplateRegistry registry;
    editor::ExportPreset preset;
    preset.name = String(u8"Host");
    preset.platform = String(GetHostPlatformName());
    preset.outputSubdir = String(u8"host");
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(DefaultAllocator().New<plugincontent::LinkedBuilder>(), DefaultAllocator()));
    const editor::SceneReferenceScanner noScenes = [](foundation::content::Instance&, foundation::content::ContentDatabase&, editor::SceneReferences&) {};

    const auto shipped = [&](StringView path, bool cook = true)
    {
        editor::ExportResult result;
        REQUIRE(editor::ExportOne(*project, preset, registry, builders, outRoot.AsView(), TestDataRoot(), false, &result, {}, cook,
                                  nullptr, &noScenes, nullptr, {}, /*contentOnly*/ true)
                    .IsOk());
        foundation::vfs::PakFileSystem pak(PathJoin(result.outputDir.AsView(), project::kDistContentPak).AsView());
        REQUIRE(pak.IsValid());
        foundation::content::ContentDatabase db(DefaultAllocator(), pak, BinarySerializerFactory(), project::kCookedAssetExtension);
        return db.GetInstance(path) != nullptr;
    };
    CHECK(shipped(u8"post"));
    CHECK(shipped(u8"Plugins/lamp/glass"));
    CHECK_FALSE(shipped(u8"Plugins/lamp/spare"));

    // Flagged Always Export, it ships though nothing reaches it.
    project->ExportRoots().instances.PushBack(spare);
    CHECK(shipped(u8"Plugins/lamp/spare"));
    project->ExportRoots().instances.Clear();

    // The plugin off: its content is gone, the project's asset still ships, its reference kept.
    REQUIRE(project->Settings().DisablePlugin(u8"lamp"));
    (void)project->RelinkPluginContent();
    CHECK(project->SourceDb().GetInstance(glass) == nullptr);
    // An export that does not cook (the editor's, after its cook service) packs what is cooked, the
    // plugin's products still among it, and leaves them out all the same.
    CHECK(shipped(u8"post", /*cook*/ false));
    CHECK_FALSE(shipped(u8"Plugins/lamp/glass", /*cook*/ false));
    CHECK(shipped(u8"post"));
    CHECK_FALSE(shipped(u8"Plugins/lamp/glass"));

    project.Reset();
    NukeTree(projectDir.AsView());
    NukeTree(outRoot.AsView());
}
