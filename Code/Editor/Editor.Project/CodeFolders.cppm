// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Project - :code_folders partition.
//
// CodeFolders: the project's code folders as the editor shows them (the Assets panel's Code and
// Plugins nodes), a CodeTree kept in step with the disk. Code/ follows the cook's sweep of the
// sources mount, which walks the code folder already (TakeSourceChanges, from the cook's
// OnSourcesSwept); Plugins/, which no other sweep reaches, has a watch of its own here, swept on the
// watch lane about once a second. What the walks pass by (a language's build output, hidden
// folders) is read from the registered languages on the main thread and handed to the work.
//
// The owner finishes the pool's work before it lets this go: a walk or a sweep in flight holds it.

module;
#include "Core/Prelude.h"

export module editor.project:code_folders;

import foundation.core;
import foundation.vfs;
import :code_tree;

using namespace foundation::core;

export namespace editor
{
    class CodeFolders
    {
    public:
        CodeFolders(StringView projectDirectory, IAllocator& allocator);

        /// Loads the tree and baselines the Plugins watch on `lane` (a walk of both folders); the
        /// tree shows once that ends. Then Update sweeps on the same lane.
        void Start(TaskPool& tasks, TaskLane lane);

        /// Once a frame: the Plugins watch swept off the frame about once a second.
        void Update();

        /// What the cook's sweep of the sources found (paths in the sources mount): its Code/ paths
        /// are applied to the tree.
        void TakeSourceChanges(Span<const String> changed);

        /// The tree; null until Start's walk has ended.
        [[nodiscard]] const CodeTree* Tree() const noexcept { return m_loaded ? m_tree.Get() : nullptr; }

        /// How often the Plugins watch is swept.
        static constexpr f64 kSweepSeconds = 1.0;

    private:
        void SkipNoCode();

        struct Sweep final : RefCounted
        {
            Array<String> changed;
        };

        IAllocator* m_allocator;
        UniquePtr<CodeTree> m_tree;
        UniquePtr<foundation::vfs::NativeFileSystem> m_project; // the project's folder, for the Plugins watch
        TaskPool* m_tasks = nullptr;
        TaskLane m_lane = TaskLane::Shared;
        RefPtr<TaskHandle> m_work; // the walk or a sweep in flight, until its completion
        bool m_loaded = false;
        f64 m_lastSweep = 0.0;
    };
}
