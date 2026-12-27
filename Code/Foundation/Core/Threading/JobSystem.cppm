// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Core - :job_system partition
//
// A stackless work-stealing job system: a fixed (pre-sized) worker pool with per-worker
// deques, ParallelFor fan-out, and counter-based dependencies (Submit / SubmitAfter /
// Wait). No fibers: the renderer's parallelism is broad data-parallel fan-out plus a few
// dependent stages, and fibers don't translate to WASM (Asyncify-only).
//
// The key property is caller participation: a thread that Waits (on a Counter, a
// ParallelFor, or all jobs) runs jobs itself while there are any. When none is left to run and
// the rest is running on other threads, it sleeps until a job is scheduled or what it waits on
// is done, rather than spinning: a spinning waiter holds a core the workers it waits on need.
// The web build has no workers, so its caller runs everything and never sleeps. A worker count
// of 0 is the same single-threaded fallback anywhere.
//
// For WASM the worker pool is also pre-sized at construction, so no thread spawns mid-run.

module;
#include "Core/Prelude.h"
#include <atomic>
#include <type_traits>

export module foundation.core:job_system;

import :base;
import :allocator;
import :unique_ptr;
import :array;
import :system;
import :thread;
import :mutex;
import :condition_variable;
import :scoped_lock;
import :string;
import :format;

export namespace foundation::core
{
    class Counter;
    class JobSystem;

    // Called around every job any JobSystem runs, and every task a TaskPool runs, on the thread
    // running it: how a profiler shows a worker's work without Core knowing the profiler. A job
    // has `begin`, a task `beginTask` with its name; each answers whether it opened anything, and
    // `end` runs only when it did. Installed once by whoever wants them (the profiler); a null set,
    // or a null begin, calls nothing.
    struct JobHooks
    {
        bool (*begin)() = nullptr;
        void (*end)() = nullptr;
        bool (*beginTask)(StringView name) = nullptr;
    };

    // Defined in JobSystemImpl.cpp, so there is one per process across shared libraries.
    // `hooks` must outlive every JobSystem (static storage).
    void SetJobHooks(const JobHooks* hooks) noexcept;
    [[nodiscard]] const JobHooks* CurrentJobHooks() noexcept;

    namespace detail
    {
        // A type-erased unit of work. `data` is a heap-allocated callable; `signal` (if
        // set) is decremented when the job completes (driving dependencies and waits).
        struct JobItem
        {
            void (*invoke)(void*) = nullptr;
            void (*destroy)(void*, IAllocator&) = nullptr; // frees data from the pool's allocator
            void* data = nullptr;
            Counter* signal = nullptr;
        };
    }

    // A completion counter: jobs signal it (decrement on completion) and may depend on it
    // (run only once it reaches 0). Caller-owned: keep it alive until it reaches 0 and all
    // waits/continuations on it are done (typically a stack local in the frame loop). Not
    // copyable/movable (a stable address is referenced by in-flight jobs).
    class Counter
    {
    public:
        Counter() = default;
        explicit Counter(i32 initial) noexcept : m_count(initial) {}
        Counter(const Counter&) = delete;
        Counter& operator=(const Counter&) = delete;

        [[nodiscard]] i32 Value() const noexcept { return m_count.load(std::memory_order_acquire); }

    private:
        friend class JobSystem;
        std::atomic<i32> m_count{0};
        // A Wait asleep on this counter, linked from the waiting thread's stack: the counter
        // wakes its pool when it reaches 0, whichever pool ran its last job.
        struct Waiter
        {
            JobSystem* pool = nullptr;
            Waiter* next = nullptr;
        };

        Mutex m_lock;                           // guards m_continuations and m_waiters
        Array<detail::JobItem> m_continuations; // jobs to schedule when m_count hits 0
        Waiter* m_waiters = nullptr;
    };

    class JobSystem
    {
    public:
        // The allocator (required; the owner decides) backs the worker deques and the
        // per-job closure boxes. workerCount == 0 picks (logical cores - 1). A pool of 0
        // workers is valid: every Wait/ParallelFor then runs inline on the calling thread
        // (single-threaded fallback).
        explicit JobSystem(IAllocator& allocator, u32 workerCount = 0)
            : m_allocator(&allocator), m_deques(allocator), m_external(allocator),
              m_workers(allocator)
        {
            u32 count = workerCount;
            if (count == 0)
            {
                const u32 cores = LogicalCoreCount();
                count = (cores > 1) ? (cores - 1) : 0; // no spare core: inline fallback
            }
            m_workerCount = count;
            for (u32 i = 0; i < count; ++i)
            {
                m_deques.PushBack(MakeUnique<Deque>(*m_allocator));
            }
            for (u32 i = 0; i < count; ++i)
            {
                m_workers.PushBack(Thread([this, i]() { WorkerLoop(i); }));
            }
        }

        JobSystem(const JobSystem&) = delete;
        JobSystem& operator=(const JobSystem&) = delete;

        ~JobSystem()
        {
            {
                ScopedLock lock(m_idleMutex);
                m_stop = true;
            }
            m_jobAvailable.NotifyAll();
            for (Thread& worker : m_workers)
            {
                worker.Join();
            }
        }

        [[nodiscard]] u32 WorkerCount() const noexcept { return m_workerCount; }

        // The number of distinct slots a body may run on: one per worker plus one for any
        // non-worker (external / caller-participating) thread. Size per-worker scratch (e.g.
        // the renderer's per-worker frame arenas) by this and index with CurrentSlot().
        [[nodiscard]] u32 SlotCount() const noexcept { return m_workerCount + 1; }

        // How many times a thread waiting on this pool (Wait, WaitForAll, ParallelFor) went to
        // sleep because the rest of its work was running elsewhere.
        [[nodiscard]] u64 WaitSleepCount() const noexcept
        {
            return m_waitSleeps.load(std::memory_order_relaxed);
        }

        // The slot of the calling thread: [0, WorkerCount()) for a worker, or WorkerCount()
        // for any non-worker thread. Stable for the duration of a job/body invocation, so it
        // can index per-worker scratch without locking.
        [[nodiscard]] u32 CurrentSlot() const noexcept
        {
            const i32 self = CallerWorkerIndex();
            return (self >= 0) ? static_cast<u32>(self) : m_workerCount;
        }

        // ---- submission ----

        // Run `fn` sometime on the pool. Optionally decrement `signal` when it completes.
        template <typename Fn>
        void Submit(Fn&& fn, Counter* signal = nullptr)
        {
            Schedule(MakeJob(static_cast<Fn&&>(fn), signal));
        }

        // Run `fn` only after `dep` reaches 0 (a dependency edge). If `dep` is already 0 it
        // runs immediately. Optionally signals `signal` on completion. `dep` must outlive
        // this call until it reaches 0.
        template <typename Fn>
        void SubmitAfter(Counter& dep, Fn&& fn, Counter* signal = nullptr)
        {
            detail::JobItem job = MakeJob(static_cast<Fn&&>(fn), signal);
            bool runNow = false;
            {
                ScopedLock lock(dep.m_lock);
                if (dep.m_count.load(std::memory_order_acquire) == 0)
                {
                    runNow = true;
                }
                else
                {
                    dep.m_continuations.PushBack(job);
                }
            }
            if (runNow)
            {
                Schedule(job);
            }
        }

        // Runs fn(u32 i) for i in [0, count), in parallel across the pool, blocking (with
        // caller participation) until all are done. `grainSize` items per chunk; 0 = auto.
        template <typename Fn>
        void ParallelFor(u32 count, Fn&& fn, u32 grainSize = 0)
        {
            if (count == 0)
            {
                return;
            }

            const u32 workers = (m_workerCount > 0) ? m_workerCount : 1;
            u32 grain = grainSize;
            if (grain == 0)
            {
                // ~4 chunks per worker for load balancing; at least 1 item per chunk.
                grain = (count + (4u * workers) - 1u) / (4u * workers);
                if (grain == 0)
                {
                    grain = 1;
                }
            }
            const u32 chunks = (count + grain - 1u) / grain;

            Counter done{static_cast<i32>(chunks)};
            for (u32 c = 0; c < chunks; ++c)
            {
                const u32 begin = c * grain;
                const u32 end = (begin + grain < count) ? (begin + grain) : count;
                // `fn` outlives this call (we Wait below), so chunk jobs reference it.
                Schedule(MakeJob(
                    [&fn, begin, end]()
                    {
                        for (u32 i = begin; i < end; ++i)
                        {
                            fn(i);
                        }
                    },
                    &done));
            }
            Wait(done);
        }

        // ---- waiting (caller participates) ----

        // Runs jobs until `counter` reaches 0. The calling thread is a worker for the duration.
        void Wait(Counter& counter)
        {
            Counter::Waiter self{this, nullptr};
            bool linked = false;
            while (counter.Value() != 0)
            {
                const u64 generation = m_generation.load(std::memory_order_seq_cst);
                if (RunOneJob())
                {
                    continue;
                }

                {
                    ScopedLock lock(counter.m_lock);
                    if (counter.m_count.load(std::memory_order_acquire) == 0)
                    {
                        break;
                    }
                    if (!linked)
                    {
                        self.next = counter.m_waiters;
                        counter.m_waiters = &self;
                        linked = true;
                    }
                }
                SleepWaiter(generation);
            }
            if (linked)
            {
                // Reaching 0 unlinks every waiter; this one only when it left before that.
                ScopedLock lock(counter.m_lock);
                for (Counter::Waiter** link = &counter.m_waiters; *link != nullptr;
                     link = &(*link)->next)
                {
                    if (*link == &self)
                    {
                        *link = self.next;
                        break;
                    }
                }
            }
            // Lifetime fence: the thread that drove the count to 0 decremented it while holding
            // m_lock (see RunJob) and may still be inside that critical section. Acquiring the
            // lock here blocks until it has released it, so a caller that destroys `counter`
            // right after Wait returns (e.g. ParallelFor's stack `done`) can't free it out from
            // under that signaling thread.
            {
                ScopedLock lock(counter.m_lock);
            }
        }

        // Runs jobs until every submitted job has completed.
        void WaitForAll()
        {
            while (m_pending.load(std::memory_order_acquire) != 0)
            {
                const u64 generation = m_generation.load(std::memory_order_seq_cst);
                if (RunOneJob())
                {
                    continue;
                }
                if (m_pending.load(std::memory_order_acquire) == 0)
                {
                    return;
                }
                SleepWaiter(generation);
            }
        }

    private:
        struct Deque
        {
            Mutex mutex;
            Array<detail::JobItem> items;
        };

        // Build a heap-allocated, type-erased job from a callable.
        template <typename Fn>
        [[nodiscard]] detail::JobItem MakeJob(Fn&& fn, Counter* signal)
        {
            using Stored = std::decay_t<Fn>;
            Stored* held = m_allocator->New<Stored>(static_cast<Fn&&>(fn));
            return detail::JobItem{[](void* p) { (*static_cast<Stored*>(p))(); },
                                   [](void* p, IAllocator& allocator)
                                   { allocator.Delete(static_cast<Stored*>(p)); },
                                   held, signal};
        }

        // Push a job onto a deque (the submitter's own if it is a worker, else round-robin)
        // and wake a sleeping worker.
        void Schedule(const detail::JobItem& job)
        {
            m_pending.fetch_add(1, std::memory_order_relaxed);

            if (m_workerCount == 0)
            {
                // No workers: park on deque 0's stand-in (a single shared list). A Wait on
                // the calling thread will drain it. Use the external list.
                {
                    ScopedLock lock(m_externalMutex);
                    m_external.PushBack(job);
                }
                WakeWaiters();
                return;
            }

            const i32 self = CallerWorkerIndex();
            u32 target;
            if (self >= 0)
            {
                target = static_cast<u32>(self);
            }
            else
            {
                target = m_nextExternal.fetch_add(1, std::memory_order_relaxed) % m_workerCount;
            }

            {
                ScopedLock lock(m_deques[target]->mutex);
                m_deques[target]->items.PushBack(job);
            }
            // Fence against the wait/sleep decision (see WorkerLoop): acquiring m_idleMutex
            // here closes the lost-wakeup window.
            {
                ScopedLock lock(m_idleMutex);
            }
            m_jobAvailable.NotifyOne();
            WakeWaiters();
        }

        // Wakes every waiting caller of this pool to look again (a job was scheduled, a counter
        // it waits on reached 0, or every job ended). The generation is raised before the
        // sleepers are read, and a sleeper is counted before it reads the generation, both
        // sequentially consistent: either this sees the sleeper or the sleeper sees the change.
        void WakeWaiters()
        {
            m_generation.fetch_add(1, std::memory_order_seq_cst);
            if (m_sleepingWaiters.load(std::memory_order_seq_cst) == 0)
            {
                return;
            }
            {
                ScopedLock lock(m_idleMutex); // the sleeper is inside its Wait, not before it
            }
            m_progress.NotifyAll();
        }

        // Sleeps until the generation moves on from `generation`, read before the caller last
        // looked for work.
        void SleepWaiter(u64 generation)
        {
            ScopedLock lock(m_idleMutex);
            m_sleepingWaiters.fetch_add(1, std::memory_order_seq_cst);
            m_waitSleeps.fetch_add(1, std::memory_order_relaxed);
            while (m_generation.load(std::memory_order_seq_cst) == generation)
            {
                m_progress.Wait(m_idleMutex);
            }
            m_sleepingWaiters.fetch_sub(1, std::memory_order_seq_cst);
        }

        // Try to run one job (own deque LIFO, else steal FIFO from others / external).
        // Returns false if no job was found.
        bool RunOneJob()
        {
            detail::JobItem job{};
            if (!TryGetJob(job))
            {
                return false;
            }
            RunJob(job);
            return true;
        }

        bool TryGetJob(detail::JobItem& out)
        {
            const i32 self = CallerWorkerIndex();

            // 1) own deque (LIFO: cache-friendly)
            if (self >= 0)
            {
                Deque& d = *m_deques[static_cast<u32>(self)];
                ScopedLock lock(d.mutex);
                if (!d.items.IsEmpty())
                {
                    out = d.items.Back();
                    d.items.PopBack();
                    return true;
                }
            }

            // 2) steal from other worker deques (FIFO: take the oldest, least contended)
            for (u32 k = 0; k < m_workerCount; ++k)
            {
                if (self >= 0 && k == static_cast<u32>(self))
                {
                    continue;
                }
                Deque& d = *m_deques[k];
                ScopedLock lock(d.mutex);
                if (!d.items.IsEmpty())
                {
                    out = d.items.Front();
                    d.items.RemoveAt(0);
                    return true;
                }
            }

            // 3) external list (jobs submitted by non-workers, and the 0-worker fallback)
            {
                ScopedLock lock(m_externalMutex);
                if (!m_external.IsEmpty())
                {
                    out = m_external.Front();
                    m_external.RemoveAt(0);
                    return true;
                }
            }
            return false;
        }

        void RunJob(const detail::JobItem& job)
        {
            const JobHooks* hooks = CurrentJobHooks();
            const bool began = hooks != nullptr && hooks->begin != nullptr && hooks->begin();
            job.invoke(job.data);
            job.destroy(job.data, *m_allocator);
            if (began && hooks->end != nullptr)
            {
                hooks->end();
            }

            // Handle the completion signal (and schedule its dependents) before dropping
            // this job from m_pending: a continuation is added to m_pending before its
            // predecessor leaves, so m_pending never momentarily hits 0 while a dependent is
            // still pending (which would let WaitForAll return early).
            if (Counter* signal = job.signal; signal != nullptr)
            {
                // Decrement inside the lock: this holds m_lock across the count's 1->0
                // transition, which (paired with the fence in Wait) stops a released waiter
                // from destroying the Counter while we are still touching it. Once we leave
                // this scope with the count at 0, `signal` may be freed; never touch it again.
                bool last = false;
                Array<detail::JobItem> ready;
                {
                    ScopedLock lock(signal->m_lock);
                    if (signal->m_count.fetch_sub(1, std::memory_order_acq_rel) == 1)
                    {
                        last = true;
                        ready = Move(signal->m_continuations);
                        // Woken under the lock: a waiter's link lives on its stack, and it
                        // cannot return (its unlink and the fence take this lock) until here.
                        for (Counter::Waiter* waiter = signal->m_waiters; waiter != nullptr;
                             waiter = waiter->next)
                        {
                            waiter->pool->WakeWaiters();
                        }
                        signal->m_waiters = nullptr;
                    }
                }
                if (last)
                {
                    for (const detail::JobItem& cont : ready)
                    {
                        Schedule(cont);
                    }
                }
            }

            if (m_pending.fetch_sub(1, std::memory_order_acq_rel) == 1)
            {
                WakeWaiters(); // a WaitForAll
            }
        }

        void WorkerLoop(u32 index)
        {
            CallerIdentity() = WorkerIdentity{this, static_cast<i32>(index)};
            String name;
            AppendFormat(name, u8"Worker {}", index);
            SetCurrentThreadName(name.AsView());
            for (;;)
            {
                if (RunOneJob())
                {
                    continue;
                }

                // No work found: sleep until notified or stopped (re-check under the lock
                // to close the lost-wakeup window; Schedule fences on m_idleMutex).
                ScopedLock lock(m_idleMutex);
                // Stopping, and nothing left: a job scheduled between the failed run above and
                // the stop is still run (returning on the stop alone left it, the destructor
                // promising a drain).
                if (m_stop && !HasAnyWork())
                {
                    return;
                }
                if (HasAnyWork())
                {
                    continue;
                } // a job arrived between the failed run and the lock
                m_jobAvailable.Wait(m_idleMutex);
                if (m_stop && !HasAnyWork())
                {
                    return;
                }
            }
        }

        [[nodiscard]] bool HasAnyWork()
        {
            for (u32 k = 0; k < m_workerCount; ++k)
            {
                ScopedLock lock(m_deques[k]->mutex);
                if (!m_deques[k]->items.IsEmpty())
                {
                    return true;
                }
            }
            ScopedLock lock(m_externalMutex);
            return !m_external.IsEmpty();
        }

        // Which pool the calling thread works for, and its index there (none: no pool's worker).
        struct WorkerIdentity
        {
            const JobSystem* pool = nullptr;
            i32 index = -1;
        };
        // The calling thread's identity. Defined out of line in JobSystemImpl.cpp: an in-class
        // body is implicitly inline, so each shared library would get its own thread_local copy,
        // and a worker calling an inline JobSystem method instantiated in another library would
        // then read none and corrupt the work-stealing deque indexing.
        static WorkerIdentity& CallerIdentity() noexcept;
        // The calling thread's index in this pool, or -1: a worker of another pool is any other
        // thread here, or its index would reach past this pool's deques.
        [[nodiscard]] i32 CallerWorkerIndex() const noexcept
        {
            const WorkerIdentity& self = CallerIdentity();
            return self.pool == this ? self.index : -1;
        }

        IAllocator* m_allocator;
        u32 m_workerCount = 0;
        Array<UniquePtr<Deque>> m_deques; // one per worker
        Mutex m_externalMutex;
        Array<detail::JobItem> m_external; // non-worker submissions / 0-worker fallback
        Array<Thread> m_workers;
        Mutex m_idleMutex; // guards sleep/wake decision
        ConditionVariable m_jobAvailable;
        ConditionVariable m_progress; // waiting callers (Wait, WaitForAll), not workers
        std::atomic<u64> m_generation{0};
        std::atomic<u32> m_sleepingWaiters{0};
        std::atomic<u64> m_waitSleeps{0};
        std::atomic<i64> m_pending{0};
        std::atomic<u32> m_nextExternal{0};
        bool m_stop = false;
    };

    // ---- process-global JobSystem -----------------------------------------------------------
    //
    // The engine-wide JobSystem, with the same global-accessor shape as DefaultAllocator(). The
    // client Application brackets its lifetime (init before any subsystem starts, shutdown after
    // every subsystem and GPU teardown), so it outlives all users. Code that wants to parallelize must tolerate its absence (HasGlobalJobSystem()) and
    // fall back to serial: in unit tests / headless tools that never start an Application it is
    // never initialized. The JobSystem class itself stays instance-constructible (tests build
    // their own); this is just a managed global instance.

    // All four are defined in JobSystemImpl.cpp, not inline, so the pointer they manage
    // exists exactly once in the process. Inline definitions would give each shared
    // library its own g_globalJobs: the app initializes copy A, a consumer in another
    // library sees copy B as null and silently falls back to serial.

    // Create the global JobSystem (no-op if already created). workerCount 0 means cores - 1.
    void InitGlobalJobSystem(u32 workerCount = 0);

    // Destroy the global JobSystem (joins its workers; no-op if absent).
    void ShutdownGlobalJobSystem();

    [[nodiscard]] bool HasGlobalJobSystem() noexcept;
    [[nodiscard]] JobSystem& GlobalJobs() noexcept;
}
