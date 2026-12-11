// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::VFS - :layered_filesystem partition
//
// LayeredFileSystem: one mount made of a base and named layers over it, read as one tree. A
// plugin package's Data/ is laid over the engine's data root this way, so a file the package
// holds is read at the same path it had under the data root, and no caller knows where it is.
//
// Nothing shadows anything: a layer that holds a file the base or another layer already holds is
// refused when it is added, naming both, so which one answers never depends on order. A write
// goes to the place that holds the path, and a new file to the base. The change source watches
// the base and every layer, those added after a Track included.

module;
#include "Core/Prelude.h"

export module foundation.vfs:layered_filesystem;

import foundation.core;
import :ifilesystem;

using namespace foundation::core;

export namespace foundation::vfs
{
    class LayeredFileSystem;

    // The change source of a LayeredFileSystem: each tracked folder is tracked in the base and in
    // every layer that can be watched, and a poll asks each of them.
    class LayeredChangeSource final : public IChangeSource
    {
    public:
        LayeredChangeSource(LayeredFileSystem& owner, IAllocator& allocator) : m_owner(&owner), m_roots(allocator) {}

        void Track(StringView locator) override;
        void Untrack(StringView locator) override;
        [[nodiscard]] bool Poll(Array<String>& outChanged) override;

        // A layer was added: it starts watching what is already tracked.
        void LayerAdded(IFileSystem& layer)
        {
            if (IChangeSource* source = SourceOf(layer))
                for (const String& root : m_roots)
                    source->Track(root.AsView());
        }

    private:
        [[nodiscard]] static IChangeSource* SourceOf(IFileSystem& fs)
        {
            IWatchableFileSystem* watchable = fs.AsWatchable();
            return watchable != nullptr ? watchable->ChangeSource() : nullptr;
        }

        LayeredFileSystem* m_owner;
        Array<String> m_roots;
    };

    class LayeredFileSystem final : public IFileSystem,
                                    public IEnumerableFileSystem,
                                    public IWritableFileSystem,
                                    public IStatFileSystem,
                                    public IWatchableFileSystem
    {
    public:
        // `baseName` is how a refusal names the base ("the data root").
        LayeredFileSystem(UniquePtr<IFileSystem> base, StringView baseName, IAllocator& allocator)
            : m_base(foundation::core::Move(base)), m_baseName(baseName, allocator), m_layers(allocator), m_allocator(&allocator)
        {
        }

        // Lays `layer` over the mount under `name`. Refused (AlreadyExists) when a file it holds is
        // also held by the base or another layer, with `refusal` saying which path and where; and
        // (InvalidArgument) when a layer of that name is already laid or the layer cannot be listed.
        // A refused layer is not added.
        [[nodiscard]] Status AddLayer(StringView name, UniquePtr<IFileSystem> layer, String* refusal = nullptr)
        {
            if (!layer || layer->AsEnumerable() == nullptr || FindLayer(name) != nullptr)
            {
                if (refusal != nullptr)
                    *refusal = Format(u8"'{}' cannot be laid over {}: {}", name, m_baseName,
                                      !layer || layer->AsEnumerable() == nullptr ? StringView(u8"it cannot be listed")
                                                                                  : StringView(u8"a layer of that name is there"));
                return Status{ErrorCode::InvalidArgument};
            }
            String clash;
            CheckClashes(name, *layer, u8"", clash);
            if (!clash.IsEmpty())
            {
                if (refusal != nullptr)
                    *refusal = foundation::core::Move(clash);
                return Status{ErrorCode::AlreadyExists};
            }
            m_layers.PushBack(Layer{String(name, *m_allocator), foundation::core::Move(layer)});
            if (m_changeSource)
                m_changeSource->LayerAdded(*m_layers.Back().fs);
            return Status{};
        }

        // Takes the layer `name` away; its files are no longer in the mount. False when none is laid.
        bool RemoveLayer(StringView name)
        {
            for (usize i = 0; i < m_layers.Size(); ++i)
            {
                if (m_layers[i].name.AsView() == name)
                {
                    m_layers.RemoveAt(i);
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] bool HasLayer(StringView name) const noexcept { return FindLayer(name) != nullptr; }
        [[nodiscard]] usize LayerCount() const noexcept { return m_layers.Size(); }
        [[nodiscard]] StringView LayerName(usize index) const noexcept { return m_layers[index].name.AsView(); }
        [[nodiscard]] IFileSystem& Base() noexcept { return *m_base; }
        [[nodiscard]] IAllocator& Allocator() const noexcept { return *m_allocator; }

        // Calls `visit` with the base, then each layer in the order they were laid.
        template <typename F>
        void ForEachMount(F&& visit)
        {
            visit(*m_base);
            for (Layer& layer : m_layers)
                visit(*layer.fs);
        }

        // --- IFileSystem ---
        [[nodiscard]] UniquePtr<IStream> Open(StringView path, FileMode mode) override
        {
            IFileSystem* holder = Holder(path);
            return (holder != nullptr ? *holder : *m_base).Open(path, mode);
        }

        [[nodiscard]] bool Exists(StringView path) override { return Holder(path) != nullptr; }

        [[nodiscard]] IEnumerableFileSystem* AsEnumerable() noexcept override { return this; }
        [[nodiscard]] IWritableFileSystem* AsWritable() noexcept override { return m_base->AsWritable() != nullptr ? this : nullptr; }
        [[nodiscard]] IStatFileSystem* AsStat() noexcept override { return this; }
        [[nodiscard]] IWatchableFileSystem* AsWatchable() noexcept override { return this; }

        // --- IEnumerableFileSystem: the folder's entries in every mount, a folder named once ---
        [[nodiscard]] Status Enumerate(StringView folder, Array<DirEntry>& out) override
        {
            bool found = false;
            const usize first = out.Size();
            ForEachMount(
                [&](IFileSystem& fs)
                {
                    IEnumerableFileSystem* enumerable = fs.AsEnumerable();
                    Array<DirEntry> entries(*m_allocator);
                    if (enumerable == nullptr || !enumerable->Enumerate(folder, entries).IsOk())
                        return;
                    found = true;
                    for (DirEntry& entry : entries)
                    {
                        bool known = false;
                        for (usize i = first; i < out.Size() && !known; ++i)
                            known = out[i].name == entry.name;
                        if (!known)
                            out.PushBack(foundation::core::Move(entry));
                    }
                });
            return found ? Status{} : Status{ErrorCode::NotFound};
        }

        // --- IStatFileSystem ---
        [[nodiscard]] bool Stat(StringView path, FileStatInfo& out) override
        {
            IFileSystem* holder = Holder(path);
            IStatFileSystem* stat = holder != nullptr ? holder->AsStat() : nullptr;
            return stat != nullptr && stat->Stat(path, out);
        }

        // --- IWritableFileSystem: to the mount that holds the path, a new one to the base ---
        [[nodiscard]] Status Save(StringView path, Span<const byte> data) override
        {
            IWritableFileSystem* writable = WritableFor(path);
            return writable != nullptr ? writable->Save(path, data) : Status{ErrorCode::NotSupported};
        }

        [[nodiscard]] Status Delete(StringView path) override
        {
            IWritableFileSystem* writable = WritableFor(path);
            return writable != nullptr ? writable->Delete(path) : Status{ErrorCode::NotSupported};
        }

        [[nodiscard]] Status CreateDirectory(StringView path) override
        {
            IWritableFileSystem* writable = WritableFor(path);
            return writable != nullptr ? writable->CreateDirectory(path) : Status{ErrorCode::NotSupported};
        }

        // Within one mount: the one that holds `from`.
        [[nodiscard]] Status Move(StringView from, StringView to) override
        {
            IWritableFileSystem* writable = WritableFor(from);
            return writable != nullptr ? writable->Move(from, to) : Status{ErrorCode::NotSupported};
        }

        [[nodiscard]] Status DeleteDirectory(StringView path) override
        {
            IWritableFileSystem* writable = WritableFor(path);
            return writable != nullptr ? writable->DeleteDirectory(path) : Status{ErrorCode::NotSupported};
        }

        // --- IWatchableFileSystem ---
        [[nodiscard]] IChangeSource* ChangeSource() override
        {
            if (!m_changeSource)
                m_changeSource = MakeUnique<LayeredChangeSource>(*m_allocator, *this, *m_allocator);
            return m_changeSource.Get();
        }

    private:
        struct Layer
        {
            String name;
            UniquePtr<IFileSystem> fs;
        };

        [[nodiscard]] const Layer* FindLayer(StringView name) const noexcept
        {
            for (const Layer& layer : m_layers)
                if (layer.name.AsView() == name)
                    return &layer;
            return nullptr;
        }

        // The mount that holds `path`: the base, else the layer that has it; null when none does.
        [[nodiscard]] IFileSystem* Holder(StringView path)
        {
            if (m_base->Exists(path))
                return m_base.Get();
            for (Layer& layer : m_layers)
                if (layer.fs->Exists(path))
                    return layer.fs.Get();
            return nullptr;
        }

        [[nodiscard]] IWritableFileSystem* WritableFor(StringView path)
        {
            IFileSystem* holder = Holder(path);
            return (holder != nullptr ? *holder : *m_base).AsWritable();
        }

        // Walks `layer` under `folder`; the first file the base or a laid layer also holds is
        // described in `clash`.
        void CheckClashes(StringView name, IFileSystem& layer, StringView folder, String& clash)
        {
            Array<DirEntry> entries(*m_allocator);
            if (!layer.AsEnumerable()->Enumerate(folder, entries).IsOk())
                return;
            for (const DirEntry& entry : entries)
            {
                if (!clash.IsEmpty())
                    return;
                const String path = folder.IsEmpty() ? String(entry.name.AsView(), *m_allocator)
                                                     : Format(u8"{}/{}", folder, entry.name);
                if (entry.isDirectory)
                {
                    CheckClashes(name, layer, path.AsView(), clash);
                    continue;
                }
                if (m_base->Exists(path.AsView()))
                {
                    clash = Format(u8"'{}' is in both {} and {}", path, name, m_baseName);
                    return;
                }
                for (Layer& other : m_layers)
                {
                    if (other.fs->Exists(path.AsView()))
                    {
                        clash = Format(u8"'{}' is in both {} and {}", path, name, other.name);
                        return;
                    }
                }
            }
        }

        UniquePtr<IFileSystem> m_base;
        String m_baseName;
        Array<Layer> m_layers;
        IAllocator* m_allocator;
        UniquePtr<LayeredChangeSource> m_changeSource; // lazy (most mounts never watch)
    };

    inline void LayeredChangeSource::Track(StringView locator)
    {
        for (const String& root : m_roots)
            if (root.AsView() == locator)
                return;
        m_roots.PushBack(String(locator));
        m_owner->ForEachMount([&](IFileSystem& fs) { if (IChangeSource* source = SourceOf(fs)) source->Track(locator); });
    }

    inline void LayeredChangeSource::Untrack(StringView locator)
    {
        for (usize i = 0; i < m_roots.Size(); ++i)
        {
            if (m_roots[i].AsView() == locator)
            {
                m_roots.RemoveAt(i);
                break;
            }
        }
        m_owner->ForEachMount([&](IFileSystem& fs) { if (IChangeSource* source = SourceOf(fs)) source->Untrack(locator); });
    }

    inline bool LayeredChangeSource::Poll(Array<String>& outChanged)
    {
        bool any = false;
        m_owner->ForEachMount([&](IFileSystem& fs) { if (IChangeSource* source = SourceOf(fs)) any = source->Poll(outChanged) || any; });
        return any;
    }
}
