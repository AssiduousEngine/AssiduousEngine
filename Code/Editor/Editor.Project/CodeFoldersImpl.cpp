// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Project - CodeFolders' walk, its Plugins watch and what the cook's sweep found
// (CodeFolders.cppm).

module;
#include "Core/Prelude.h"

module editor.project;

import foundation.core;
import foundation.vfs;
import engine.project; // kProjectCodeDir, kProjectPluginsDir
import :code_folders;
import :code_tree;
import :code_tooling; // CodeBuildOutputFolders, IsSkippedCodeFolder

using namespace foundation::core;

namespace editor
{
    CodeFolders::CodeFolders(StringView projectDirectory, IAllocator& allocator)
        : m_allocator(&allocator),
          m_tree(MakeUnique<CodeTree>(allocator, projectDirectory, allocator)),
          m_project(MakeUnique<foundation::vfs::NativeFileSystem>(allocator, projectDirectory, allocator))
    {
    }

    void CodeFolders::Start(TaskPool& tasks, TaskLane lane)
    {
        m_tasks = &tasks;
        m_lane = lane;
        m_loaded = false;
        SkipNoCode();
        CodeTree* tree = m_tree.Get();
        foundation::vfs::IChangeSource* watch = m_project->ChangeSource();
        CodeFolders* self = this;
        m_work = tasks.Submit(
            u8"Code folders",
            [tree, watch, buildOutput = CodeBuildOutputFolders()](TaskContext&)
            {
                tree->Load(Span<const String>{buildOutput.Data(), buildOutput.Size()});
                watch->Track(engine::project::kProjectPluginsDir);
                return Status{};
            },
            [self](Status)
            {
                self->m_work.Reset();
                self->m_loaded = true;
                self->m_lastSweep = TicksToSeconds(GetTicks());
            },
            lane);
    }

    void CodeFolders::Update()
    {
        if (m_tasks == nullptr || !m_loaded || m_work.Get() != nullptr)
            return;
        const f64 now = TicksToSeconds(GetTicks());
        if (now - m_lastSweep < kSweepSeconds)
            return;
        m_lastSweep = now;
        SkipNoCode();
        RefPtr<Sweep> sweep = MakeRef<Sweep>(*m_allocator);
        foundation::vfs::IChangeSource* watch = m_project->ChangeSource(); // only this sweep touches it while it runs
        CodeFolders* self = this;
        m_work = m_tasks->Submit(
            u8"Plugins sweep",
            [watch, sweep](TaskContext&)
            {
                (void)watch->Poll(sweep->changed);
                return Status{};
            },
            [self, sweep](Status)
            {
                self->m_work.Reset();
                const Array<String> buildOutput = CodeBuildOutputFolders();
                (void)self->m_tree->Apply(Span<const String>{sweep->changed.Data(), sweep->changed.Size()},
                                          Span<const String>{buildOutput.Data(), buildOutput.Size()});
            },
            m_lane);
    }

    void CodeFolders::TakeSourceChanges(Span<const String> changed)
    {
        if (!m_loaded)
            return; // the walk in flight reads the folder as it is
        Array<String> code(*m_allocator);
        for (const String& path : changed)
        {
            StringView rest;
            if (foundation::vfs::AfterFolder(path.AsView(), engine::project::kProjectCodeDir, rest) && !rest.IsEmpty())
                code.PushBack(path);
        }
        if (code.IsEmpty())
            return;
        const Array<String> buildOutput = CodeBuildOutputFolders();
        (void)m_tree->Apply(Span<const String>{code.Data(), code.Size()}, Span<const String>{buildOutput.Data(), buildOutput.Size()});
    }

    // The Plugins watch passes by what the tree does not list, the languages read here, on the main
    // thread.
    void CodeFolders::SkipNoCode()
    {
        m_project->SetChangeSkip(
            [buildOutput = CodeBuildOutputFolders()](StringView folder)
            { return IsSkippedCodeFolder(PathFilename(folder), Span<const String>{buildOutput.Data(), buildOutput.Size()}); });
    }
}
