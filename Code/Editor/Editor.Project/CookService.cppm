// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Project - :cook_service partition.
//
// EditorCookService is the editor's front end to the cook driver. It owns the project's sources
// and .cache mounts and a CookDriver over the project DBs, and runs cooks on a background thread,
// one at a time, so the UI stays live; progress messages queue through a mutex and drain on the
// main thread in Update(). Cook badges give the Assets panel a cheap per-instance state without
// recomputing recipes (exact dirtiness is the driver's job at cook time):
//   NoBuilder: the instance's type has no registered builder (scenes, raw data)
//   Failed:    the last cook of this asset failed (the Console has the log)
//   Missing:   no record or no product yet (never cooked, or swept)
//   Cooked:    record and product exist (a stale recipe still shows Cooked until the next cook)
//
// The service also watches the project's Sources/ tree (the native mount's stat-sweep
// IChangeSource, polled every couple of seconds from Update and when the window regains focus): an
// external edit of a source file queues an automatic incremental cook, and the driver's plan
// recomputes exactly what the change dirtied. And Content/, through a ContentWatcher polled about
// once a second and when the window regains focus: a record changed, added or deleted outside the
// editor is taken into the source database and reported (OnContentChanged), an asset that cooks
// cooked again. Both sweeps walk every file, so with a task pool (SetTasks) they run on its lane
// and what they found is acted on in the pool's completions, on the main thread; without one they
// run in Update. After every cook,
// LastCookedProducts() lists the rebuilt product guids so the application can hot-reload them
// through the ResourceManager (a proxy swap in live scenes).
//
// Known hazard: editing source assets while a cook runs races the driver's source reads. The UI
// disables cook triggers during a cook but does not lock edits.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module editor.project:cook_service;

import foundation.core;
import foundation.content;
import foundation.vfs;
import pipeline.core;
import pipeline.cook;
import pipeline.importer; // ImporterRegistry (new code found under Code/)
import :project;
import :content_watcher;

using namespace foundation::core;
using namespace pipeline;

export namespace editor
{
    enum class CookBadge : u8
    {
        NoBuilder,
        Cooked,
        Missing,
        Failed,
        Skipped, // not built, no fault of its own: what it needs is not here (its language's plugin)
    };

    /// What the most recent cook did: the plan's split (planned, the dirty items; upToDate;
    /// unbuildable; unreadable) and the build's counts. Valid from when OnCookFinished fires until the
    /// next cook finishes; the app's result toast and the MCP asset_cook read it.
    struct CookSummary
    {
        usize planned = 0;
        usize cooked = 0;
        usize failed = 0;
        usize skipped = 0; // not built, no fault of their own (their plugin is not loaded)
        usize orphansSwept = 0;
        usize upToDate = 0;
        usize unbuildable = 0;
        usize unreadable = 0; // sources with a builder that did not read: never cooked
    };

    class EditorCookService
    {
    public:
        /// Fired on the main thread (from Update) when a cook finishes.
        Function<void()> OnCookFinished;

        /// Records changed, added or removed under Content/ by something other than the editor,
        /// the source database brought in line already: fired on the main thread from Update (or
        /// PollContent), once a batch. `removed` says where each removed record lived. Both are
        /// valid for the call.
        Function<void(const foundation::content::ContentChanges&, Span<const ContentWatcher::RemovedRecord>)> OnContentChanged;

        /// The files a sweep of Sources/ found added, changed or removed (paths in the sources
        /// mount: Code/... for the code folder), on the main thread, as each sweep ends and before
        /// the cook acts on them; the view of the code folder follows it (CodeFolders). Valid for
        /// the call.
        Function<void(Span<const String>)> OnSourcesSwept;

        /// The editor's window regained focus: Sources/ and Content/ are looked at on the next
        /// Update, since what changed on disk changed while the user was elsewhere.
        void PollSoon() noexcept
        {
            m_sourcesPollSoon = true;
            m_contentPollSoon = true;
        }

        /// Where the watchers' sweeps run: on `lane` of `tasks`, one at a time, what they found
        /// acted on in the completions `tasks` runs on the main thread. Null (the default) sweeps
        /// in Update. `tasks` must outlive the service's project (Shutdown waits for a sweep in
        /// flight).
        void SetTasks(TaskPool* tasks, TaskLane lane) noexcept
        {
            m_tasks = tasks;
            m_watchLane = lane;
        }

        /// One look at Content/ now, on this thread (a test drives it; Update without tasks): what has
        /// settled since is taken into the source database and goes to OnContentChanged, and an
        /// asset that cooks, changed, added or removed, has a cook asked for, as a Sources/ change
        /// does. False, with nothing looked at, while a background reader has the databases; else
        /// whether any record changed.
        bool PollContent();

        ~EditorCookService() { Shutdown(); }

        /// Wires the service to the open project. `builders` must outlive the service (the executable
        /// assembles the registry before the project opens).
        void Initialize(EditorProject& project, BuilderRegistry& builders);
        /// The importers new code found under Code/ is imported with (EditorProject::AdoptNewCode,
        /// at each watch poll); null (the default) adopts nothing.
        void SetImporters(const pipeline::ImporterRegistry* importers) noexcept { m_importers = importers; }

        void Shutdown();

        [[nodiscard]] bool IsReady() const noexcept { return m_driver.Get() != nullptr; }
        [[nodiscard]] bool IsCooking() const noexcept { return m_cooking.load(); }
        /// The instance's cook recipe hash (the thumbnail content key), or 0 when
        /// unknown (mid-cook, when the DB belongs to the worker, or never cooked).
        [[nodiscard]] u64 RecipeHashFor(const Guid& id);

        /// An external contributor to the mutation lock, wired by the app. For example, a
        /// background export job reads the source DB structure and packs cooked files from its
        /// worker, so DB mutations and new cooks must hold off just as during a cook.
        Function<bool()> ExternalMutationLock;

        /// True while any background reader of the DBs is in flight (a cook, or an external job
        /// through ExternalMutationLock). Every structural-mutation gate and the watcher check
        /// this, not IsCooking alone.
        [[nodiscard]] bool MutationLocked() const;

        /// Fully quiescent: nothing in flight and no remembered request waiting to be issued
        /// again (a RequestCook that arrived mid-cook). Gates that start something after the cook
        /// (play in editor) check this rather than MutationLocked, because between a finishing
        /// cook and its remembered re-issue there is an idle gap that a MutationLocked poll would
        /// mistake for done.
        [[nodiscard]] bool IsIdle() const
        {
            return !MutationLocked() && !m_pendingCook && m_pendingRoots.IsEmpty();
        }

        /// Bumped when a cook finishes; the UI (badges) refreshes from it.
        [[nodiscard]] u64 Revision() const noexcept { return m_revision; }

        /// Starts a background cook. A request while one is running is remembered and issued
        /// again when it finishes, so a save during a cook does not lose its recook. `force`
        /// rebuilds everything.
        void RequestCook(bool force = false);

        /// Scoped cook: the given source instances plus their dependency closure (a group's
        /// ids, one asset, ...). The same three-phase flow as RequestCook; queued through
        /// RunWhenIdle when a cook is already in flight. No orphan sweep, which is a whole-project
        /// concern.
        void RequestCookFor(Array<Guid> roots, bool force = false);

        /// Hand-off to phases 2 and 3: PrepareProducts on the main thread, then the build worker.
        void StartBuilds();

        /// Main-thread pump: drains progress messages into `status` (e.g. the status bar and
        /// console) and fires OnCookFinished after a cook completes.
        void Update(const Function<void(StringView)>& status);

        /// Defers a main-thread source-DB mutation (import, delete) until no cook is in flight:
        /// the worker reads instance pointers snapshotted at plan time, so creating or deleting
        /// instances mid-cook is a race. Runs immediately when idle. Main thread only, like every
        /// other DB entry point.
        void RunWhenIdle(Function<void()> action);

        /// Products rebuilt by the most recent cook (valid after OnCookFinished fires, until
        /// the next cook finishes). The app hot-reloads these through the ResourceManager.
        [[nodiscard]] Span<const Guid> LastCookedProducts() const noexcept;

        /// The most recent cook's counts (valid when OnCookFinished fires, like
        /// LastCookedProducts).
        [[nodiscard]] const CookSummary& LastCookSummary() const noexcept
        {
            return m_lastSummaryMain;
        }

        /// Cheap per-instance cook state for the Assets panel (no recipe recompute).
        [[nodiscard]] CookBadge BadgeFor(foundation::content::Instance& instance);

    private:
        const pipeline::ImporterRegistry* m_importers = nullptr; // SetImporters
        void Post(String message);

        void JoinWorker();

        static void AppendCount(String& out, usize value);

        [[nodiscard]] static String FormatPlanned(usize dirty, usize orphans);

        // A sweep's findings, written on the worker and read by its completion.
        struct ContentSweep final : RefCounted
        {
            ContentWatcher::Found found;
        };
        struct SourcesSweep final : RefCounted
        {
            Array<String> changed;
        };
        void PollSources();
        void StartSourcesSweep();
        void SkipNoCodeUnderCode();
        void StartContentSweep();
        // What a Content/ sweep found, taken in: the source database refreshed, OnContentChanged
        // told, a cook asked for when what changed cooks.
        bool TakeInContent(const ContentWatcher::Found& found);
        // The Sources/ paths seen changed, acted on once no reader has the databases.
        void ActOnSourceChanges();
        void WaitForSweeps();
        // Takes the project's plugin content links again when they changed: the sources mount's
        // links and the plugins' recipe salts. Main thread, while no cook runs.
        void FollowPluginLinks();
    public:
        /// Adds the assets the project's settings and its loaded plugins' settings name (set by the
        /// session): a plugin's content they name cooks though no record refers to it. Asked on the
        /// main thread before each whole cook.
        Function<void(Array<Guid>&)> SettingsAssets;
    private:

        static constexpr f64 kWatchPollSeconds = 2.0;
        // Content/ is looked at more often than Sources/: what changes there is what open pages show.
        static constexpr f64 kContentPollSeconds = 1.0;

        EditorProject* m_project = nullptr;    // borrowed
        BuilderRegistry* m_builders = nullptr; // borrowed (assembled by the executable)
        UniquePtr<foundation::vfs::NativeFileSystem> m_sources;
        UniquePtr<foundation::vfs::NativeFileSystem> m_cache;
        UniquePtr<JobSystem> m_jobs;
        UniquePtr<CookDriver> m_driver;
        // Each linked plugin's recipe salt, by id (its version, and the engine's for an official
        // one), read by the plan on the worker and changed only while no cook runs.
        HashMap<String, u64> m_pluginSalts;
        u64 m_pluginLinksRevision = ~u64(0); // the project's, as last followed
        UniquePtr<Thread> m_worker;

        Atomic<bool> m_cooking{false};
        Atomic<bool> m_finishedPending{false};
        u64 m_revision = 0;
        Mutex m_queueMutex;
        Array<String> m_queue;
        Array<Guid> m_lastCooked;     // written by the worker under m_queueMutex
        Array<Guid> m_lastCookedMain; // main-thread copy (LastCookedProducts)
        CookSummary m_lastSummary;     // the plan half written on the main thread at StartBuilds,
                                       // the build half by the worker, both under m_queueMutex
        CookSummary m_lastSummaryMain; // main-thread copy (LastCookSummary)
        Array<Function<void()>> m_idleQueue; // main-thread deferred mutations (RunWhenIdle)
        bool m_pendingCook = false;          // a RequestCook arrived while cooking
        bool m_pendingForce = false;
        Array<Guid> m_pendingRoots; // merged scoped requests that arrived mid-cook
        bool m_pendingRootsForce = false;
        CookPlan m_plan; // planned on the worker, prepared on the main thread, built on the worker
        Atomic<bool> m_planReady{false};
        foundation::vfs::IChangeSource* m_watcher = nullptr; // borrowed (sources mount owns it)
        Array<String> m_watchChanged; // seen changed, waiting for no reader to have the databases
        f64 m_lastWatchPoll = 0.0;
        bool m_sourcesPollSoon = false; // the window came back: look at Sources/ on the next Update
        UniquePtr<ContentWatcher> m_contentWatcher;
        foundation::content::ContentChanges m_contentChanges;
        f64 m_lastContentPoll = 0.0;
        bool m_contentPollSoon = false; // the window came back: look at Content/ on the next Update
        TaskPool* m_tasks = nullptr; // borrowed (SetTasks); null sweeps in Update
        TaskLane m_watchLane = TaskLane::Shared;
        RefPtr<TaskHandle> m_sourcesSweep; // in flight, until its completion
        RefPtr<TaskHandle> m_contentSweep;
    };
}
