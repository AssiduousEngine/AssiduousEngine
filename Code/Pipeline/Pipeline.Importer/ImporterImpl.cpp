// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Importer - implementation unit.
//
// File import: an OS file (drag-dropped onto the editor) becomes a source, its raw bytes copied
// into the project's Sources/ tree, and a typed Asset instance in the content DB whose import
// settings point at it. Cooking then takes the source to its product like any other asset (the
// imported file's content is part of the recipe hash).
//
// IFileImporter implementations live with their asset modules (texture, image, ...) and are
// registered by the executable; routing is by lowercase extension. Several importers may claim
// one extension: FindFor returns the first match, and FindAllFor returns them all so the editor
// can offer a chooser.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module pipeline.importer;

import foundation.core;
import foundation.content;

using namespace foundation::core;

namespace pipeline
{
    RefPtr<Object> IFileImporter::PrepareOnWorker(StringView /*sourcePath*/, IAllocator&)
    {
        return {};
    }

    ImportResourceKinds& ImportResourceKinds::Get()
    {
        static ImportResourceKinds instance;
        return instance;
    }

    ImportResourceKind ImportResourceKinds::Register(StringView id, StringView label, StringView name)
    {
        for (usize i = 0; i < m_kinds.Size(); ++i)
            if (m_kinds[i].id.AsView() == id)
            {
                m_kinds[i].label = String(label);
                m_kinds[i].name = String(name);
                m_live[i] = true;
                return m_kinds[i].kind;
            }
        ImportResourceKindInfo info;
        info.kind = static_cast<ImportResourceKind>(static_cast<u32>(ImportResourceKind::kFirstRegistered) + m_kinds.Size());
        info.id = String(id);
        info.label = String(label);
        info.name = String(name);
        m_kinds.PushBack(Move(info));
        m_live.PushBack(true);
        return m_kinds[m_kinds.Size() - 1].kind;
    }

    bool ImportResourceKinds::Unregister(StringView id)
    {
        for (usize i = 0; i < m_kinds.Size(); ++i)
            if (m_kinds[i].id.AsView() == id && m_live[i])
            {
                m_live[i] = false;
                return true;
            }
        return false;
    }

    bool ImportResourceKinds::Find(StringView id, ImportResourceKind& out) const
    {
        for (usize i = 0; i < m_kinds.Size(); ++i)
            if (m_kinds[i].id.AsView() == id && m_live[i])
            {
                out = m_kinds[i].kind;
                return true;
            }
        return false;
    }

    const ImportResourceKindInfo* ImportResourceKinds::Info(ImportResourceKind kind) const
    {
        for (usize i = 0; i < m_kinds.Size(); ++i)
            if (m_kinds[i].kind == kind)
                return m_live[i] ? &m_kinds[i] : nullptr;
        return nullptr;
    }

    Array<ImportResourceKind> ImportResourceKinds::Registered() const
    {
        Array<ImportResourceKind> kinds;
        for (usize i = 0; i < m_kinds.Size(); ++i)
            if (m_live[i])
                kinds.PushBack(m_kinds[i].kind);
        return kinds;
    }
    u64 ImporterRegistry::Register(UniquePtr<IFileImporter> importer)
    {
        if (!importer)
        {
            return 0;
        }
        m_importers.PushBack(Move(importer));
        m_keys.PushBack(m_nextKey);
        return m_nextKey++;
    }

    bool ImporterRegistry::Unregister(u64 key)
    {
        for (usize i = 0; i < m_keys.Size(); ++i)
        {
            if (m_keys[i] == key)
            {
                m_importers.RemoveAt(i);
                m_keys.RemoveAt(i);
                return true;
            }
        }
        return false;
    }

    IFileImporter* ImporterRegistry::FindFor(StringView extension) const
    {
        for (const UniquePtr<IFileImporter>& importer : m_importers)
        {
            if (importer->Accepts(extension))
            {
                return importer.Get();
            }
        }
        return nullptr;
    }

    Array<IFileImporter*> ImporterRegistry::FindAllFor(StringView extension) const
    {
        Array<IFileImporter*> matches;
        for (const UniquePtr<IFileImporter>& importer : m_importers)
        {
            if (importer->Accepts(extension))
            {
                matches.PushBack(importer.Get());
            }
        }
        return matches;
    }
}
