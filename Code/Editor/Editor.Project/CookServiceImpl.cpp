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
//   Skipped:   the last cook passed it over, through no fault of its own (its plugin is not loaded)
//   Missing:   no record or no product yet (never cooked, or swept)
//   Cooked:    record and product exist (a stale recipe still shows Cooked until the next cook)
//
// The service also watches the project's Sources/ tree (the native mount's stat-sweep
// IChangeSource, polled every couple of seconds from Update): an external edit of a source file
// queues an automatic incremental cook, and the driver's plan recomputes exactly what the change
// dirtied. After every cook, LastCookedProducts() lists the rebuilt product guids so the
// application can hot-reload them through the ResourceManager (a proxy swap in live scenes).
//
// Known hazard: editing source assets while a cook runs races the driver's source reads. The UI
// disables cook triggers during a cook but does not lock edits.

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

module editor.project;

import foundation.core;
import foundation.content;
import foundation.vfs;
import pipeline.core;
import pipeline.cook;
import :project;
import :content_watcher;
import :code_tooling; // what under Code/ is no code (CodeBuildOutputFolders)
import engine.project; // the plugin content links (kPluginContentGroup, the engine's version)

using namespace foundation::core;
using namespace pipeline;

namespace editor
{
    namespace
    {
        // The plugin whose linked content holds the record at `path` (Plugins/<id>/...), or empty.
        [[nodiscard]] StringView PluginOfContent(StringView path)
        {
            StringView rest;
            if (!foundation::vfs::AfterFolder(path, engine::project::kPluginContentGroup, rest))
                return {};
            const usize slash = rest.Find(utf8char('/'));
            return slash == StringView::kNotFound ? StringView{} : rest.SubStr(0, slash);
        }
    }

    void EditorCookService::FollowPluginLinks()
    {
        if (m_project == nullptr || m_project->PluginLinksRevision() == m_pluginLinksRevision)
            return;
        m_pluginLinksRevision = m_project->PluginLinksRevision();
        m_sources->UnlinkAll();
        m_project->LinkSourceFolders(*m_sources);
        m_pluginSalts.Clear();
        for (const engine::project::PluginContentLink& link : m_project->PluginContentLinks())
        {
            const String key = link.official ? Format(u8"{}|{}", link.version, engine::project::kEngineVersionString) : String(link.version.AsView());
            m_pluginSalts.InsertOrAssign(String(link.id.AsView()), HashBytes(key.Data(), key.Size()));
        }
    }

    void EditorCookService::Initialize(EditorProject& project, BuilderRegistry& builders)
    {
        Shutdown();
        m_project = &project;
        m_builders = &builders;
        m_sources = MakeUnique<foundation::vfs::NativeFileSystem>(
            editor::EditorRootAllocator(), project.SourcesRoot().AsView(), editor::EditorRootAllocator());
        project.LinkSourceFolders(*m_sources);
        m_cache = MakeUnique<foundation::vfs::NativeFileSystem>(
            editor::EditorRootAllocator(), project.CacheRoot().AsView(), editor::EditorRootAllocator());
        m_jobs = MakeUnique<JobSystem>(editor::EditorRootAllocator(), editor::EditorRootAllocator());
        m_driver = MakeUnique<CookDriver>(editor::EditorRootAllocator(),
                                          editor::EditorRootAllocator(), project.SourceDb(),
                                          project.CookedDb(), builders, m_sources.Get(),
                                          m_cache.Get(), m_jobs.Get());
        // A plugin's content cooks when the project's reaches it, when it is shown (a page or a
        // thumbnail asks for it) or once it has cooked; and again when its plugin's version changes.
        m_pluginLinksRevision = ~u64(0);
        FollowPluginLinks();
        m_driver->SetHeldBack([](const foundation::content::Instance& instance)
                              { return !PluginOfContent(instance.Path().AsView()).IsEmpty(); });
        EditorCookService* self = this;
        m_driver->SetRecipeSalt(
            [self](const foundation::content::Instance& instance) -> u64
            {
                const u64* salt = self->m_pluginSalts.Find(String(PluginOfContent(instance.Path().AsView())));
                return salt != nullptr ? *salt : 0;
            });

        // Watch Sources/ for external edits (stat sweep; throttled from Update).
        if (foundation::vfs::IWatchableFileSystem* watchable = m_sources->AsWatchable())
        {
            m_watcher = watchable->ChangeSource();
            if (m_watcher != nullptr)
            {
                SkipNoCodeUnderCode();
                m_watcher->Track(u8"");
            }
        }
        m_lastWatchPoll = TicksToSeconds(GetTicks());

        // Content/ watched for outside edits: a stat sweep, throttled from Update, the editor's own
        // writes taken in silently.
        m_contentWatcher = MakeUnique<ContentWatcher>(editor::EditorRootAllocator(), project);
        m_lastContentPoll = m_lastWatchPoll;
        m_contentPollSoon = false;
    }

    void EditorCookService::Shutdown()
    {
        WaitForSweeps(); // they read the mounts that go below
        JoinWorker();
        // Reset to quiescent, whatever phase the join cut short: a worker joined mid-plan never
        // reaches the build that clears m_cooking, and a stuck flag would leave the next project's
        // first request "remembered" forever. The deferred mutations belonged to the closed project.
        m_cooking.store(false);
        m_planReady.store(false);
        m_finishedPending.store(false);
        m_pendingCook = false;
        m_pendingForce = false;
        m_pendingRoots.Clear();
        m_pendingRootsForce = false;
        m_idleQueue.Clear();
        m_watcher = nullptr; // owned by the sources mount
        m_watchChanged.Clear();
        m_sourcesPollSoon = false;
        m_contentWatcher.Reset(); // before the project goes: it stops the project keeping writes
        m_contentPollSoon = false;
        m_driver.Reset();
        m_jobs.Reset();
        m_cache.Reset();
        m_sources.Reset();
        m_project = nullptr;
    }

    bool EditorCookService::MutationLocked() const
    {
        return IsCooking() || (ExternalMutationLock && ExternalMutationLock());
    }

    void EditorCookService::RequestCook(bool force)
    {
        if (!IsReady())
        {
            return;
        }
        if (MutationLocked()) // a cook is running or an external job is reading the DBs
        {
            m_pendingCook = true;
            m_pendingForce = m_pendingForce || force;
            return;
        }
        JoinWorker(); // reap the previous worker's handle
        FollowPluginLinks();
        // The code as it is now (its files, the plugins' native classes), listed here: the plan is
        // the worker's, the registries the main thread's.
        m_driver->SetCode(m_project->ListCode());
        if (SettingsAssets)
        {
            Array<Guid> named;
            SettingsAssets(named);
            m_driver->SetHeldBackRoots(Move(named));
        }

        // Three phases, so the UI never stalls and nothing races:
        //   1. Plan on the worker. It only reads the DBs, and their structure is frozen while
        //      IsCooking(): every main-thread structural mutation (import, delete, rename,
        //      create) goes through RunWhenIdle. Planning hashes every source file, which would
        //      freeze the editor for whole rebuilds on the main thread.
        //   2. PrepareProducts on the main thread (Update drains m_planReady). This is the only
        //      phase that changes the cooked DB, which main-thread resource loads read at any
        //      time.
        //   3. Builds on the worker (no DB queries; it uses snapshotted pointers).
        m_cooking.store(true);
        CookDriver* driver = m_driver.Get();
        EditorCookService* self = this;
        m_worker = MakeUnique<Thread>(editor::EditorRootAllocator(),
                                      [self, driver, force]()
                                      {
                                          self->m_plan = driver->Plan(force);
                                          self->m_planReady.store(true);
                                      });
    }

    void EditorCookService::RequestCookFor(Array<Guid> roots, bool force)
    {
        if (!IsReady() || roots.IsEmpty())
        {
            return;
        }
        if (MutationLocked())
        {
            // Merge rather than queue closures: concurrent requests for overlapping roots (several
            // pages opening over the same uncooked assets) replay as one scoped cook. A pending
            // full cook supersedes them, since its plan covers any roots.
            if (!m_pendingCook)
            {
                for (const Guid& id : roots)
                {
                    bool seen = false;
                    for (const Guid& existing : m_pendingRoots)
                    {
                        if (existing == id)
                        {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen)
                    {
                        m_pendingRoots.PushBack(id);
                    }
                }
                m_pendingRootsForce = m_pendingRootsForce || force;
            }
            return;
        }
        JoinWorker();
        FollowPluginLinks();
        m_cooking.store(true);
        CookDriver* driver = m_driver.Get();
        EditorCookService* self = this;
        m_worker = MakeUnique<Thread>(editor::EditorRootAllocator(),
                                      [self, driver, roots = Move(roots), force]()
                                      {
                                          self->m_plan = driver->PlanFor(
                                              Span<const Guid>{roots.Data(), roots.Size()}, force);
                                          self->m_planReady.store(true);
                                      });
    }

    void EditorCookService::StartBuilds()
    {
        JoinWorker(); // the plan worker has finished (m_planReady was set)
        m_driver->PrepareProducts(m_plan);
        const usize total = m_plan.dirty.Size();
        {
            ScopedLock lock(m_queueMutex);
            m_lastSummary = CookSummary{};
            m_lastSummary.planned = total;
            m_lastSummary.upToDate = m_plan.upToDate;
            m_lastSummary.unbuildable = m_plan.unbuildable;
            m_lastSummary.unreadable = m_plan.unreadable;
        }
        // Plans with no work run silently (no "cooking 0 asset(s)" line): page-open and import
        // requests are cheap to make and often find everything already cooked.
        if (total > 0 || !m_plan.orphans.IsEmpty())
        {
            Post(FormatPlanned(total, m_plan.orphans.Size()));
        }

        CookDriver* driver = m_driver.Get();
        EditorCookService* self = this;
        m_worker = MakeUnique<Thread>(editor::EditorRootAllocator(),
                                      [self, driver, total]()
                                      {
                                          CookPlan& plan = self->m_plan;
                                          CookProgress progress;
                                          progress.onItem = [self, total](usize done, usize,
                                                                          StringView path, CookItemOutcome outcome)
                                          {
                                              String line(outcome == CookItemOutcome::Built     ? u8"cooked "
                                                          : outcome == CookItemOutcome::Skipped ? u8"skipped "
                                                                                                : u8"FAILED ");
                                              line.Append(path);
                                              line.Append(u8" (");
                                              AppendCount(line, done);
                                              line.PushBack(utf8char('/'));
                                              AppendCount(line, total);
                                              line.PushBack(utf8char(')'));
                                              self->Post(Move(line));
                                          };
                                          CookStats stats = driver->ExecuteBuilds(plan, &progress);
                                          if (stats.cooked + stats.failed + stats.skipped + stats.orphansSwept > 0)
                                          {
                                              String done(u8"cook finished: ");
                                              AppendCount(done, stats.cooked);
                                              done.Append(u8" cooked, ");
                                              AppendCount(done, stats.failed);
                                              done.Append(u8" failed");
                                              if (stats.skipped > 0)
                                              {
                                                  done.Append(u8", ");
                                                  AppendCount(done, stats.skipped);
                                                  done.Append(u8" skipped");
                                              }
                                              self->Post(Move(done));
                                          }
                                          {
                                              ScopedLock lock(self->m_queueMutex);
                                              self->m_lastCooked = Move(stats.cookedProducts);
                                              self->m_lastSummary.cooked = stats.cooked;
                                              self->m_lastSummary.failed = stats.failed;
                                              self->m_lastSummary.skipped = stats.skipped;
                                              self->m_lastSummary.orphansSwept = stats.orphansSwept;
                                          }
                                          self->m_cooking.store(false);
                                          self->m_finishedPending.store(true);
                                      });
    }

    void EditorCookService::Update(const Function<void(StringView)>& status)
    {
        // Phase hand-off: the plan worker finished, so pre-create the products on the main thread
        // and start the build worker.
        if (m_planReady.exchange(false))
        {
            StartBuilds();
        }

        Array<String> drained;
        {
            ScopedLock lock(m_queueMutex);
            for (String& s : m_queue)
            {
                drained.PushBack(Move(s));
            }
            m_queue.Clear();
        }
        for (const String& line : drained)
        {
            LOG_INFO(u8"Cook", u8"{}", line);
            if (status)
            {
                status(line.AsView());
            }
        }
        if (m_finishedPending.exchange(false))
        {
            ++m_revision;
            {
                ScopedLock lock(m_queueMutex);
                m_lastCookedMain = Move(m_lastCooked);
                m_lastSummaryMain = m_lastSummary;
            }
            if (OnCookFinished)
            {
                OnCookFinished();
            }
        }

        // Deferred source-DB mutations (imports and deletes queued while the cook worker was
        // reading snapshotted instances), and a cook request that arrived mid-cook.
        if (!MutationLocked())
        {
            if (!m_idleQueue.IsEmpty())
            {
                Array<Function<void()>> pending = Move(m_idleQueue);
                m_idleQueue = Array<Function<void()>>{};
                for (Function<void()>& action : pending)
                {
                    action();
                }
            }
            if (m_pendingCook)
            {
                m_pendingCook = false;
                const bool force = m_pendingForce;
                m_pendingForce = false;
                m_pendingRoots.Clear(); // the full plan covers any scoped roots
                m_pendingRootsForce = false;
                RequestCook(force);
            }
            else if (!m_pendingRoots.IsEmpty())
            {
                Array<Guid> roots = Move(m_pendingRoots);
                m_pendingRoots = Array<Guid>{};
                const bool force = m_pendingRootsForce;
                m_pendingRootsForce = false;
                RequestCookFor(Move(roots), force);
            }
        }

        // Sources/: a throttled stat sweep, where any source change queues an incremental cook.
        // Held off while any background DB reader runs (a cook during an export would rewrite
        // the cooked files the export job is packing).
        if (m_watcher != nullptr && !MutationLocked() && m_sourcesSweep.Get() == nullptr)
        {
            const f64 now = TicksToSeconds(GetTicks());
            if (m_sourcesPollSoon || now - m_lastWatchPoll >= kWatchPollSeconds)
            {
                m_sourcesPollSoon = false;
                m_lastWatchPoll = now;
                if (m_tasks != nullptr)
                {
                    StartSourcesSweep();
                }
                else
                {
                    PollSources();
                }
            }
        }
        ActOnSourceChanges();

        // Content/, about once a second and at once when the window comes back (a pull is made
        // with the editor behind another window); never while a background reader has the
        // databases, since taking a change in changes the source database's index.
        if (m_contentWatcher && !MutationLocked() && m_contentSweep.Get() == nullptr)
        {
            const f64 now = TicksToSeconds(GetTicks());
            if (m_contentPollSoon || now - m_lastContentPoll >= kContentPollSeconds)
            {
                if (m_tasks != nullptr)
                {
                    StartContentSweep();
                }
                else
                {
                    (void)PollContent();
                }
            }
        }
    }

    void EditorCookService::PollSources()
    {
        SkipNoCodeUnderCode();
        const usize before = m_watchChanged.Size();
        (void)m_watcher->Poll(m_watchChanged);
        if (OnSourcesSwept && m_watchChanged.Size() > before)
            OnSourcesSwept(Span<const String>{m_watchChanged.Data() + before, m_watchChanged.Size() - before});
    }

    // The sources sweep passes by what under Code/ is no code (a language's build output, a hidden
    // folder), so a build from an outside editor neither cooks again nor is adopted. The languages
    // are read here, on the main thread, each time: a plugin may have brought one since.
    void EditorCookService::SkipNoCodeUnderCode()
    {
        m_sources->SetChangeSkip(
            [buildOutput = CodeBuildOutputFolders()](StringView folder)
            {
                StringView rest;
                return foundation::vfs::AfterFolder(folder, pipeline::kCodeGroup, rest) && !rest.IsEmpty() &&
                       IsSkippedCodeFolder(PathFilename(rest), Span<const String>{buildOutput.Data(), buildOutput.Size()});
            });
    }

    void EditorCookService::StartSourcesSweep()
    {
        SkipNoCodeUnderCode();
        RefPtr<SourcesSweep> sweep = MakeRef<SourcesSweep>(editor::EditorRootAllocator());
        foundation::vfs::IChangeSource* watcher = m_watcher; // only this sweep touches it while it runs
        EditorCookService* self = this;
        m_sourcesSweep = m_tasks->Submit(
            u8"Sources sweep",
            [watcher, sweep](TaskContext&)
            {
                (void)watcher->Poll(sweep->changed);
                return Status{};
            },
            [self, sweep](Status)
            {
                self->m_sourcesSweep.Reset();
                if (self->OnSourcesSwept && !sweep->changed.IsEmpty())
                    self->OnSourcesSwept(Span<const String>{sweep->changed.Data(), sweep->changed.Size()});
                for (String& path : sweep->changed)
                {
                    self->m_watchChanged.PushBack(Move(path));
                }
                self->ActOnSourceChanges();
            },
            m_watchLane);
    }

    void EditorCookService::ActOnSourceChanges()
    {
        if (m_watchChanged.IsEmpty() || MutationLocked())
        {
            return;
        }
        // New code an outside editor made becomes an asset before the cook takes it.
        if (m_importers != nullptr && m_project != nullptr)
            (void)m_project->AdoptNewCode(Span<const String>{m_watchChanged.Data(), m_watchChanged.Size()}, *m_importers);
        LOG_INFO(u8"Cook", u8"{} source file(s) changed - recooking", m_watchChanged.Size());
        m_watchChanged.Clear();
        RequestCook(false);
    }

    void EditorCookService::StartContentSweep()
    {
        m_contentPollSoon = false;
        m_lastContentPoll = TicksToSeconds(GetTicks());
        RefPtr<ContentSweep> sweep = MakeRef<ContentSweep>(editor::EditorRootAllocator());
        foundation::vfs::NativeFileSystem* mount = &m_contentWatcher->Mount();
        // What was taken in, held read-only until the work ends (the pool drops the work's
        // captures on the worker), so the watcher copies it only if it changes it meanwhile.
        RefPtr<ContentWatcher::Snapshot> baseline = m_contentWatcher->Baseline();
        EditorCookService* self = this;
        m_contentSweep = m_tasks->Submit(
            u8"Content sweep",
            [mount, baseline, sweep](TaskContext&)
            {
                ContentWatcher::Sweep(*mount, StringView{}, sweep->found.files);
                ContentWatcher::Compare(baseline->files, sweep->found);
                return Status{};
            },
            [self, sweep](Status)
            {
                self->m_contentSweep.Reset();
                // A reader that took the databases meanwhile: this look goes, and the next one
                // after it is done sees the same.
                if (self->m_contentWatcher && !self->MutationLocked())
                {
                    (void)self->TakeInContent(sweep->found);
                }
            },
            m_watchLane);
    }

    void EditorCookService::WaitForSweeps()
    {
        const auto wait = [this](RefPtr<TaskHandle>& sweep)
        {
            if (sweep.Get() != nullptr)
            {
                sweep->Cancel(); // its completion never runs
                m_tasks->Wait(*sweep);
                sweep.Reset();
            }
        };
        wait(m_sourcesSweep);
        wait(m_contentSweep);
    }

    bool EditorCookService::PollContent()
    {
        if (!m_contentWatcher || MutationLocked())
        {
            return false;
        }
        m_contentPollSoon = false;
        m_lastContentPoll = TicksToSeconds(GetTicks());
        ContentWatcher::Found found;
        ContentWatcher::Sweep(m_contentWatcher->Mount(), StringView{}, found.files);
        ContentWatcher::Compare(m_contentWatcher->Baseline()->files, found);
        return TakeInContent(found);
    }

    bool EditorCookService::TakeInContent(const ContentWatcher::Found& found)
    {
        if (!m_contentWatcher->Apply(found, m_contentChanges))
        {
            return false;
        }
        LOG_INFO(u8"Content", u8"{} added, {} changed, {} removed outside the editor", m_contentChanges.added.Size(),
                 m_contentChanges.changed.Size(), m_contentChanges.removed.Size());
        if (OnContentChanged)
        {
            OnContentChanged(m_contentChanges, m_contentWatcher->RemovedRecords());
        }

        // A scene or a prefab has no builder: it stages at export and loads from its source. A
        // removed record's product is swept as an orphan by the whole plan.
        const auto cooks = [this](StringView typeName)
        { return m_builders != nullptr && m_builders->FindByTypeName(typeName) != nullptr; };
        bool cook = false;
        foundation::content::ContentDatabase& db = m_project->SourceDb();
        for (const Guid& id : m_contentChanges.added)
        {
            if (const foundation::content::Instance* instance = db.GetInstance(id))
            {
                cook = cook || cooks(instance->TypeName());
            }
        }
        for (const Guid& id : m_contentChanges.changed)
        {
            if (const foundation::content::Instance* instance = db.GetInstance(id))
            {
                cook = cook || cooks(instance->TypeName());
            }
        }
        for (const ContentWatcher::RemovedRecord& removed : m_contentWatcher->RemovedRecords())
        {
            cook = cook || cooks(removed.typeName.AsView());
        }
        if (cook)
        {
            RequestCook(false);
        }
        return true;
    }

    void EditorCookService::RunWhenIdle(Function<void()> action)
    {
        if (!MutationLocked())
        {
            if (action)
            {
                action();
            }
            return;
        }
        m_idleQueue.PushBack(Move(action));
    }

    Span<const Guid> EditorCookService::LastCookedProducts() const noexcept
    {
        return Span<const Guid>(m_lastCookedMain.Data(), m_lastCookedMain.Size());
    }

    u64 EditorCookService::RecipeHashFor(const Guid& id)
    {
        if (!IsReady() || IsCooking())
        {
            return 0; // the db belongs to the worker mid-cook
        }
        const CookRecord* record = m_driver->Db().Find(id);
        return record != nullptr && !record->failed ? record->recipeHash : 0;
    }

    CookBadge EditorCookService::BadgeFor(foundation::content::Instance& instance)
    {
        if (!IsReady() || m_builders == nullptr)
        {
            return CookBadge::NoBuilder;
        }
        if (m_builders->FindByTypeName(instance.TypeName()) == nullptr)
        {
            return CookBadge::NoBuilder;
        }
        if (IsCooking())
        {
            return CookBadge::Missing;
        } // db is the worker's during a cook
        const CookRecord* record = m_driver->Db().Find(instance.Id());
        if (record != nullptr && record->failed)
        {
            return CookBadge::Failed;
        }
        if (record != nullptr && record->skipped)
        {
            return CookBadge::Skipped;
        }
        const bool productExists = m_project->CookedDb().GetInstance(instance.Id()) != nullptr;
        return (record != nullptr && productExists) ? CookBadge::Cooked : CookBadge::Missing;
    }

    void EditorCookService::Post(String message)
    {
        ScopedLock lock(m_queueMutex);
        m_queue.PushBack(Move(message));
    }

    void EditorCookService::JoinWorker()
    {
        if (m_worker)
        {
            m_worker->Join();
            m_worker.Reset();
        }
    }

    void EditorCookService::AppendCount(String& out, usize value)
    {
        utf8char digits[24];
        i32 n = 0;
        usize v = value;
        do
        {
            digits[n++] = static_cast<utf8char>('0' + v % 10);
            v /= 10;
        } while (v > 0 && n < 24);
        while (n > 0)
        {
            out.PushBack(digits[--n]);
        }
    }

    String EditorCookService::FormatPlanned(usize dirty, usize orphans)
    {
        String s(u8"cooking ");
        AppendCount(s, dirty);
        s.Append(u8" asset(s)");
        if (orphans > 0)
        {
            s.Append(u8", sweeping ");
            AppendCount(s, orphans);
            s.Append(u8" orphan(s)");
        }
        return s;
    }
}
