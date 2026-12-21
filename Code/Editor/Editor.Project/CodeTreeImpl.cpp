// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Project - CodeTree's walk and its updates from a sweep (CodeTree.cppm).

module;
#include "Core/Prelude.h"

module editor.project;

import foundation.core;
import engine.project; // kProjectCodeDir, kProjectPluginsDir
import :code_tree;
import :code_tooling; // IsSkippedCodeFolder

using namespace foundation::core;

namespace editor
{
    namespace
    {
        constexpr StringView kCodeFolders[] = {engine::project::kProjectCodeDir, engine::project::kProjectPluginsDir};

        [[nodiscard]] utf8char Lower(utf8char c) noexcept
        {
            return (c >= utf8char('A') && c <= utf8char('Z')) ? utf8char(c - utf8char('A') + utf8char('a')) : c;
        }

        // Folders before files, then by name as a reader sorts them, case only breaking a tie.
        [[nodiscard]] bool Before(const CodeEntry& a, const CodeEntry& b) noexcept
        {
            if (a.isFolder != b.isFolder)
                return a.isFolder;
            const StringView x = a.name.AsView();
            const StringView y = b.name.AsView();
            const usize shared = x.Size() < y.Size() ? x.Size() : y.Size();
            for (usize i = 0; i < shared; ++i)
                if (Lower(x[i]) != Lower(y[i]))
                    return Lower(x[i]) < Lower(y[i]);
            if (x.Size() != y.Size())
                return x.Size() < y.Size();
            for (usize i = 0; i < shared; ++i)
                if (x[i] != y[i])
                    return x[i] < y[i];
            return false;
        }

        // The parts of a path, split at either slash, empty ones dropped.
        [[nodiscard]] Array<StringView> Segments(StringView path)
        {
            Array<StringView> parts;
            usize start = 0;
            for (usize i = 0; i <= path.Size(); ++i)
            {
                if (i < path.Size() && path[i] != utf8char('/') && path[i] != utf8char('\\'))
                    continue;
                if (i > start)
                    parts.PushBack(path.SubStr(start, i - start));
                start = i + 1;
            }
            return parts;
        }

        void Insert(CodeEntry& folder, UniquePtr<CodeEntry> child)
        {
            usize at = 0;
            while (at < folder.children.Size() && Before(*folder.children[at], *child))
                ++at;
            folder.children.Insert(at, Move(child));
        }
    }

    CodeTree::CodeTree(StringView projectDirectory, IAllocator& allocator)
        : m_allocator(&allocator), m_projectDirectory(projectDirectory, allocator)
    {
    }

    Span<const StringView> CodeTree::Folders() noexcept
    {
        return Span<const StringView>{kCodeFolders, 2};
    }

    bool CodeTree::IsListed(StringView name, bool isFolder, Span<const String> buildOutput)
    {
        if (isFolder)
            return !IsSkippedCodeFolder(name, buildOutput);
        return name.IsEmpty() || name[0] != utf8char('.');
    }

    void CodeTree::Load(Span<const String> buildOutput)
    {
        for (usize i = 0; i < 2; ++i)
        {
            m_roots[i].Reset();
            if (DirectoryExists(OnDisk(kCodeFolders[i]).AsView()))
            {
                m_roots[i] = Make(kCodeFolders[i], kCodeFolders[i], true, nullptr);
                Walk(*m_roots[i], buildOutput);
            }
        }
        ++m_version;
    }

    const CodeEntry* CodeTree::Root(StringView folder) const
    {
        for (usize i = 0; i < 2; ++i)
            if (kCodeFolders[i] == folder)
                return m_roots[i].Get();
        return nullptr;
    }

    const CodeEntry* CodeTree::Find(StringView path) const
    {
        const Array<StringView> segments = Segments(path);
        if (segments.IsEmpty())
            return nullptr;
        const CodeEntry* entry = Root(segments[0]);
        for (usize i = 1; i < segments.Size() && entry != nullptr; ++i)
        {
            const CodeEntry* next = nullptr;
            for (const UniquePtr<CodeEntry>& child : entry->children)
                if (child->name.AsView() == segments[i])
                    next = child.Get();
            entry = next;
        }
        return entry;
    }

    bool CodeTree::Apply(Span<const String> changed, Span<const String> buildOutput)
    {
        bool any = false;
        for (const String& path : changed)
            any = ApplyOne(path.AsView(), buildOutput) || any;
        if (any)
            ++m_version;
        return any;
    }

    CodeEntry* CodeTree::Child(CodeEntry& folder, StringView name) const
    {
        for (UniquePtr<CodeEntry>& child : folder.children)
            if (child->name.AsView() == name)
                return child.Get();
        return nullptr;
    }

    void CodeTree::Walk(CodeEntry& folder, Span<const String> buildOutput)
    {
        struct Found
        {
            Array<String> names;
            Array<bool> folders;
        } found;
        (void)ListDirectory(OnDisk(folder.path.AsView()).AsView(),
                            [](void* context, StringView name, bool isDirectory)
                            {
                                Found& into = *static_cast<Found*>(context);
                                into.names.PushBack(String(name));
                                into.folders.PushBack(isDirectory);
                            },
                            &found);
        for (usize i = 0; i < found.names.Size(); ++i)
        {
            const StringView name = found.names[i].AsView();
            if (!IsListed(name, found.folders[i], buildOutput))
                continue;
            UniquePtr<CodeEntry> child = Make(name, Format(u8"{}/{}", folder.path, name).AsView(), found.folders[i], &folder);
            if (child->isFolder)
                Walk(*child, buildOutput);
            Insert(folder, Move(child));
        }
    }

    bool CodeTree::ApplyOne(StringView path, Span<const String> buildOutput)
    {
        const Array<StringView> segments = Segments(path);
        usize root = 2;
        for (usize i = 0; i < 2 && segments.Size() >= 2; ++i)
            if (segments[0] == kCodeFolders[i])
                root = i;
        if (root == 2)
            return false;
        for (usize i = 1; i < segments.Size(); ++i)
            if (!IsListed(segments[i], i + 1 < segments.Size(), buildOutput))
                return false;
        const Span<const StringView> parts{segments.Data(), segments.Size()};
        String joined = String(segments[0]);
        for (usize i = 1; i < segments.Size(); ++i)
            joined = Format(u8"{}/{}", joined, segments[i]);
        return FileExists(OnDisk(joined.AsView()).AsView()) ? Add(root, parts) : Remove(root, parts);
    }

    bool CodeTree::Add(usize root, Span<const StringView> segments)
    {
        bool added = false;
        if (!m_roots[root])
        {
            m_roots[root] = Make(segments[0], segments[0], true, nullptr);
            added = true;
        }
        CodeEntry* entry = m_roots[root].Get();
        for (usize i = 1; i < segments.Size(); ++i)
        {
            CodeEntry* child = Child(*entry, segments[i]);
            if (child == nullptr)
            {
                UniquePtr<CodeEntry> made =
                    Make(segments[i], Format(u8"{}/{}", entry->path, segments[i]).AsView(), i + 1 < segments.Size(), entry);
                child = made.Get();
                Insert(*entry, Move(made));
                added = true;
            }
            entry = child;
        }
        return added;
    }

    bool CodeTree::Remove(usize root, Span<const StringView> segments)
    {
        CodeEntry* entry = m_roots[root].Get();
        for (usize i = 1; i < segments.Size() && entry != nullptr; ++i)
            entry = Child(*entry, segments[i]);
        if (entry == nullptr || entry->isFolder)
            return false;
        // The file, then each folder around it that went with it.
        while (entry->parent != nullptr)
        {
            CodeEntry* parent = entry->parent;
            for (usize i = 0; i < parent->children.Size(); ++i)
            {
                if (parent->children[i].Get() == entry)
                {
                    parent->children.RemoveAt(i);
                    break;
                }
            }
            if (DirectoryExists(OnDisk(parent->path.AsView()).AsView()))
                return true;
            entry = parent;
        }
        m_roots[root].Reset();
        return true;
    }

    UniquePtr<CodeEntry> CodeTree::Make(StringView name, StringView path, bool isFolder, CodeEntry* parent) const
    {
        UniquePtr<CodeEntry> entry = MakeUnique<CodeEntry>(*m_allocator, *m_allocator);
        entry->name = String(name, *m_allocator);
        entry->path = String(path, *m_allocator);
        entry->isFolder = isFolder;
        entry->parent = parent;
        return entry;
    }

    String CodeTree::OnDisk(StringView path) const
    {
        return PathJoin(m_projectDirectory.AsView(), path);
    }
}
