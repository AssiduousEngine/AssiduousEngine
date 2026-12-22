// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Editor::Core tests: the cook service's observable lifecycle over a scratch project. A
// request runs on the worker and lands through Update (the revision bumps, OnCookFinished
// fires, the summary is readable), a request that arrives mid-cook is remembered and re-issued,
// and Shutdown joins whatever is in flight; a Sources/ change swept on a task lane cooks once no
// reader has the databases.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import pipeline.core;
import script.pipeline; // ScriptClassAsset and its builder: a script whose language is not loaded
import foundation.script.resource; // RegisterScriptResource (the builder's product type)
import foundation.script; // a language backend naming its build output
import foundation.content;
import editor.core;
#ifdef HAS_PLUGIN_ANGELSCRIPT
import angelscript.foundation; // the AngelScript backend: its files' extension and its cook
import angelscript.pipeline;
#endif
#ifdef HAS_PLUGIN_LUAU
import luau.foundation; // the Luau backend
import luau.pipeline;
#endif

using namespace foundation::core;
using namespace editor;

namespace
{
    // Pumps the service until `done` says so or ~5 s pass (a cook of nothing takes far less).
    template <typename Done>
    bool PumpUntil(EditorCookService& cook, Done done)
    {
        for (u32 i = 0; i < 5000; ++i)
        {
            cook.Update({});
            if (done())
            {
                return true;
            }
            SleepMilliseconds(1);
        }
        return false;
    }

    // PumpUntil with sweeps on a task lane: each one's completion runs as it goes, so the next
    // can start.
    template <typename Done>
    bool PumpWithTasks(EditorCookService& cook, TaskPool& tasks, Done done)
    {
        return PumpUntil(cook, [&tasks, &done]()
                         {
                             tasks.Finish();
                             return done();
                         });
    }
}

TEST_CASE("cook-service: a request lands through Update - revision, OnCookFinished, the summary; "
          "a request mid-cook is remembered; Shutdown joins")
{
    (void)RemoveDirectoryRecursive(u8"cook_service_project");
    REQUIRE(EditorProject::Create(DefaultAllocator(), u8"cook_service_project", u8"Cooked").IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), u8"cook_service_project");
    REQUIRE(project);
    pipeline::BuilderRegistry builders{DefaultAllocator()}; // nothing buildable: an empty plan

    EditorCookService cook;
    CHECK_FALSE(cook.IsReady());
    cook.Initialize(*project, builders);
    REQUIRE(cook.IsReady());
    CHECK(cook.IsIdle());
    CHECK(cook.Revision() == 0u);
    u32 finished = 0;
    cook.OnCookFinished = [&finished]() { ++finished; };

    // One cook: it runs on the worker and is observed only through Update on this thread.
    cook.RequestCook(false);
    CHECK_FALSE(cook.IsIdle());
    REQUIRE(PumpUntil(cook, [&cook]() { return cook.Revision() == 1u && cook.IsIdle(); }));
    CHECK(finished == 1u);
    const CookSummary& summary = cook.LastCookSummary();
    CHECK(summary.planned == 0u);
    CHECK(summary.cooked == 0u);
    CHECK(summary.failed == 0u);
    CHECK(cook.LastCookedProducts().Size() == 0u);

    // A request while one is in flight is remembered and re-issued: two cooks land.
    cook.RequestCook(false);
    cook.RequestCook(true); // arrives mid-cook (or just after the plan); it is not lost
    REQUIRE(PumpUntil(cook, [&cook]() { return cook.Revision() == 3u && cook.IsIdle(); }));
    CHECK(finished == 3u);

    // Shutdown joins whatever is running; a request after it is ignored.
    cook.RequestCook(false);
    cook.Shutdown();
    CHECK_FALSE(cook.IsReady());
    cook.RequestCook(false);
    CHECK(cook.IsIdle());
    project = nullptr;
    (void)RemoveDirectoryRecursive(u8"cook_service_project");
}

// A Sources/ file changed outside, swept on a task pool's lane when the window comes back: the
// change found is acted on (a cook) once no reader has the databases, not dropped while one does.
TEST_CASE("cook-service: a Sources/ change swept on a task lane cooks, held while a reader has the databases")
{
    (void)RemoveDirectoryRecursive(u8"cook_service_sources");
    REQUIRE(EditorProject::Create(DefaultAllocator(), u8"cook_service_sources", u8"Sourced").IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), u8"cook_service_sources");
    REQUIRE(project);
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    TaskPool tasks(DefaultAllocator(), 1);
    const TaskLane lane = tasks.CreateLane(u8"Watch");
    EditorCookService cook;
    cook.Initialize(*project, builders);
    cook.SetTasks(&tasks, lane);
    bool busy = false;
    cook.ExternalMutationLock = [&busy]() { return busy; };

    // Nothing changed: a look starts no cook.
    cook.PollSoon();
    cook.Update({});
    tasks.Finish();
    CHECK(cook.IsIdle());
    CHECK(cook.Revision() == 0u);

    const String sources = project->SourcesRoot();
    REQUIRE(CreateDirectories(sources.AsView()));
    const StringView text = u8"painted outside";
    REQUIRE(WriteFile(PathJoin(sources.AsView(), u8"note.txt").AsView(),
                      Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size()))
                .IsOk());
    cook.PollSoon();
    cook.Update({});
    busy = true; // a reader took the databases while the sweep was out
    tasks.Finish();
    for (u32 i = 0; i < 20; ++i)
    {
        cook.Update({});
    }
    CHECK(cook.Revision() == 0u); // held, not cooked
    busy = false;
    REQUIRE(PumpUntil(cook, [&cook]() { return cook.Revision() == 1u && cook.IsIdle(); }));

    cook.Shutdown();
    project = nullptr;
    (void)RemoveDirectoryRecursive(u8"cook_service_sources");
}

// Under Code/, what a language's tools write (the folders its backend names, as C# names obj/) and
// a hidden folder are not walked: a build from an outside editor writing there starts no cook,
// while a file beside them does, and is told to OnSourcesSwept.
TEST_CASE("cook-service: a language's build output and hidden folders under Code are not swept")
{
    foundation::script::ScriptBackendDesc builds;
    builds.languageId = String(u8"build-output-test");
    builds.buildOutputFolders.PushBack(String(u8"obj"));
    foundation::script::ScriptBackendRegistry::Get().Register(Move(builds));
    (void)RemoveDirectoryRecursive(u8"cook_service_code_skip");
    REQUIRE(EditorProject::Create(DefaultAllocator(), u8"cook_service_code_skip", u8"Skipped").IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), u8"cook_service_code_skip");
    REQUIRE(project);
    pipeline::BuilderRegistry builders{DefaultAllocator()};
    TaskPool tasks(DefaultAllocator(), 1);
    const TaskLane lane = tasks.CreateLane(u8"Watch");
    EditorCookService cook;
    cook.Initialize(*project, builders);
    cook.SetTasks(&tasks, lane);
    Array<String> swept;
    cook.OnSourcesSwept = [&swept](Span<const String> changed)
    {
        for (const String& path : changed)
            swept.PushBack(path);
    };

    const String code = project->CodeRoot();
    const auto write = [&code](StringView path)
    {
        const String full = PathJoin(code.AsView(), path);
        REQUIRE(CreateDirectories(PathParent(full.AsView())));
        const StringView text = u8"written outside";
        REQUIRE(WriteFile(full.AsView(), Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size())).IsOk());
    };
    write(u8"obj/Debug/Generated.cs");
    write(u8"Tools/obj/project.assets.json");
    write(u8".vscode/launch.json");
    cook.PollSoon();
    cook.Update({});
    tasks.Finish();
    // Given the time a cook takes, none comes.
    CHECK_FALSE(PumpWithTasks(cook, tasks, [&cook]() { return cook.Revision() != 0u; }));
    CHECK(swept.IsEmpty());

    write(u8"Notes.txt");
    cook.PollSoon();
    cook.Update({});
    tasks.Finish();
    REQUIRE(PumpWithTasks(cook, tasks, [&cook]() { return cook.Revision() == 1u && cook.IsIdle(); }));
    // What the sweep found is told as it is found, in the mount's paths (the code tree follows it).
    REQUIRE(swept.Size() == 1u);
    CHECK(swept[0].AsView() == StringView(u8"Code/Notes.txt"));

    cook.Shutdown();
    project = nullptr;
    CHECK(foundation::script::ScriptBackendRegistry::Get().Unregister(u8"build-output-test"));
    (void)RemoveDirectoryRecursive(u8"cook_service_code_skip");
}

// Code cooks from the files under Code/: a code asset an older project kept is passed by, neither
// cooked, failed nor skipped, until the project names its behaviors by key and removes it.
TEST_CASE("cook-service: a code asset an older project kept is passed by")
{
    foundation::script::RegisterScriptResource();
    pipeline::RegisterScriptAssets();
    (void)RemoveDirectoryRecursive(u8"cook_service_skipped");
    REQUIRE(EditorProject::Create(DefaultAllocator(), u8"cook_service_skipped", u8"Skipped", {}, {}).IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), u8"cook_service_skipped");
    REQUIRE(project);
    const StringView text = u8"anything\n";
    REQUIRE(WriteFile(project->SourceFile(u8"lost.lost").AsView(),
                      Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size())).IsOk());
    foundation::content::Instance* instance =
        project->SourceDb().RootGroup()->CreateInstance(u8"Lost", pipeline::ScriptClassAsset::StaticType());
    REQUIRE(instance != nullptr);
    pipeline::ScriptClassAsset script;
    script.fileName = foundation::vfs::SourcePath(u8"lost.lost");
    script.language = String(u8"lostlang");
    REQUIRE(instance->WriteObject(script).IsOk());

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(DefaultAllocator().New<pipeline::ScriptClassAssetBuilder>(), DefaultAllocator()));
    EditorCookService cook;
    cook.Initialize(*project, builders);
    REQUIRE(cook.IsReady());
    cook.RequestCook(false);
    REQUIRE(PumpUntil(cook, [&cook]() { return cook.Revision() == 1u && cook.IsIdle(); }));
    const CookSummary& summary = cook.LastCookSummary();
    CHECK(summary.cooked == 0u);
    CHECK(summary.skipped == 0u);
    CHECK(summary.failed == 0u);
    CHECK(project->CookedDb().GetInstance(instance->Id()) == nullptr);
    cook.Shutdown();
    project = nullptr;
    (void)RemoveDirectoryRecursive(u8"cook_service_skipped");
}

#if defined(HAS_PLUGIN_ANGELSCRIPT) && defined(HAS_PLUGIN_LUAU)
// Code is files: a script under Code/ cooks with no asset of its own, its class stored under the id
// its language and its path within Code/ make, and its file's removal sweeps the class.
TEST_CASE("cook-service: each script under Code cooks with no asset of its own, under the id its path makes")
{
    angelscript::RegisterAngelScriptBackend();
    angelscript::RegisterAngelScriptScriptCook();
    luau::RegisterLuauScriptBackend();
    luau::RegisterLuauScriptCook();
    foundation::script::RegisterScriptResource();
    pipeline::RegisterScriptAssets();
    (void)RemoveDirectoryRecursive(u8"cook_service_code");
    REQUIRE(EditorProject::Create(DefaultAllocator(), u8"cook_service_code", u8"Code", {}, {}).IsOk());
    UniquePtr<EditorProject> project = EditorProject::Open(DefaultAllocator(), u8"cook_service_code");
    REQUIRE(project);
    const auto write = [&project](StringView path, StringView text)
    {
        REQUIRE(CreateDirectories(PathParent(project->SourceFile(path).AsView())));
        REQUIRE(WriteFile(project->SourceFile(path).AsView(), Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size()))
                    .IsOk());
    };
    write(u8"Code/Pickups/Coin.as", u8"class Coin : EntityBehavior {\n  Coin() {}\n  void onStart() {}\n}\n");
    write(u8"Code/Game.luau", u8"Game = RunBehavior.class()\nfunction Game.new() return setmetatable({}, Game) end\n"
                              u8"function Game:onStart() end\n");

    pipeline::BuilderRegistry builders{DefaultAllocator()};
    builders.Register(UniquePtr<pipeline::IAssetBuilder>(DefaultAllocator().New<pipeline::ScriptClassAssetBuilder>(), DefaultAllocator()));
    EditorCookService cook;
    cook.Initialize(*project, builders);
    REQUIRE(cook.IsReady());
    cook.RequestCook(false);
    REQUIRE(PumpUntil(cook, [&cook]() { return cook.Revision() == 1u && cook.IsIdle(); }));
    CHECK(cook.LastCookSummary().cooked == 2u);
    CHECK(cook.LastCookSummary().failed == 0u);

    const Guid coin = foundation::script::BehaviorClassId(u8"angelscript", u8"Pickups/Coin.as");
    const Guid game = foundation::script::BehaviorClassId(u8"luau", u8"Game.luau");
    const Guid cooked[] = {coin, game};
    for (const Guid& id : cooked)
    {
        RefPtr<ISerializable> record = project->CookedDb().ReadObject(id);
        const foundation::script::BehaviorClassSource* made = Cast<foundation::script::BehaviorClassSource>(record.Get());
        REQUIRE(made != nullptr);
        CHECK(made->className == (id == coin ? StringView(u8"Coin") : StringView(u8"Game")));
    }
    // No asset was made for either: the content holds no script.
    Array<const foundation::content::Group*> groups;
    groups.PushBack(project->SourceDb().RootGroup());
    for (usize at = 0; at < groups.Size(); ++at)
    {
        for (const foundation::content::Instance* instance : groups[at]->Instances())
            CHECK(instance->TypeName() != StringView(u8"ScriptClassAsset"));
        for (const foundation::content::Group* child : groups[at]->Groups())
            groups.PushBack(child);
    }

    // The file goes: its class is swept with it.
    REQUIRE(project->SourcesMount().AsWritable()->Delete(u8"Code/Pickups/Coin.as").IsOk());
    cook.RequestCook(false);
    REQUIRE(PumpUntil(cook, [&cook]() { return cook.Revision() == 2u && cook.IsIdle(); }));
    CHECK(project->CookedDb().GetInstance(coin) == nullptr);
    CHECK(project->CookedDb().GetInstance(game) != nullptr);
    cook.Shutdown();
    project = nullptr;
    (void)RemoveDirectoryRecursive(u8"cook_service_code");
}
#endif // HAS_PLUGIN_ANGELSCRIPT && HAS_PLUGIN_LUAU
