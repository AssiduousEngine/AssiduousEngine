// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Project - :code_tree partition.
//
// The project's code folders as they are on disk, a tree each: Code/, its scripts and their
// project files, and Plugins/, its own plugin packages (its game's native code, project-local
// plugins), when it has that folder. What the editor's walks of Code/ pass by is not listed (a
// language's build output, any name starting with a dot), so the tree and the sweeps agree.
//
// Load walks the folders and is a worker's job; after it the tree is the main thread's, kept in
// step by Apply with the files a sweep found changed, rather than walked again. A sweep sees files,
// so a folder shows once a file is in it, and goes when it is gone from disk.

module;
#include "Core/Prelude.h"

export module editor.project:code_tree;

import foundation.core;

using namespace foundation::core;

export namespace editor
{
    /// A folder or a file under one of the project's code folders.
    struct CodeEntry
    {
        explicit CodeEntry(IAllocator& allocator) : name(allocator), path(allocator), children(allocator) {}

        String name;
        String path;                          // within the project, forward slashes: Code/Enemies/Boss.luau
        bool isFolder = false;
        CodeEntry* parent = nullptr;          // null for a code folder itself
        Array<UniquePtr<CodeEntry>> children; // folders first, then files, each by name
    };

    class CodeTree
    {
    public:
        CodeTree(StringView projectDirectory, IAllocator& allocator);

        /// The code folders, in the order they are shown: Code, Plugins.
        [[nodiscard]] static Span<const StringView> Folders() noexcept;

        /// Walks the folders, passing by what `buildOutput` names (CodeBuildOutputFolders). A
        /// worker's call, before the tree is handed to the main thread.
        void Load(Span<const String> buildOutput);

        /// The folder's tree (one of Folders); null when the project has no such folder.
        [[nodiscard]] const CodeEntry* Root(StringView folder) const;

        /// The entry at `path` (within the project); null when the tree has none.
        [[nodiscard]] const CodeEntry* Find(StringView path) const;

        /// The files a sweep found added, changed or removed (paths within the project): each one
        /// there now is listed, with the folders it is in, and each one gone is taken out, with any
        /// folder around it that is gone from disk too. A path outside the code folders, or in a
        /// folder passed by, changes nothing. True when the tree changed.
        bool Apply(Span<const String> changed, Span<const String> buildOutput);

        /// Counts the changes: a view builds again when it moves.
        [[nodiscard]] u64 Version() const noexcept { return m_version; }

        /// Whether a name under a code folder is listed: a folder IsSkippedCodeFolder does not pass
        /// by, a file that is not hidden.
        [[nodiscard]] static bool IsListed(StringView name, bool isFolder, Span<const String> buildOutput);

    private:
        [[nodiscard]] CodeEntry* Child(CodeEntry& folder, StringView name) const;
        void Walk(CodeEntry& folder, Span<const String> buildOutput);
        bool ApplyOne(StringView path, Span<const String> buildOutput);
        bool Add(usize root, Span<const StringView> segments);
        bool Remove(usize root, Span<const StringView> segments);
        [[nodiscard]] UniquePtr<CodeEntry> Make(StringView name, StringView path, bool isFolder, CodeEntry* parent) const;
        [[nodiscard]] String OnDisk(StringView path) const;

        IAllocator* m_allocator;
        String m_projectDirectory;
        UniquePtr<CodeEntry> m_roots[2];
        u64 m_version = 0;
    };
}
