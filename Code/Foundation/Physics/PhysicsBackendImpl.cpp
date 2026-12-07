// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Physics - the backend registry.

module;
#include "Core/Prelude.h"

module foundation.physics;

import foundation.core;

using namespace foundation::core;

namespace foundation::physics
{
    PhysicsBackends& PhysicsBackends::Get()
    {
        static PhysicsBackends instance;
        return instance;
    }

    void PhysicsBackends::Register(UniquePtr<IPhysicsBackend> backend)
    {
        if (!backend)
            return;
        const String id(backend->Id());
        for (UniquePtr<IPhysicsBackend>& existing : m_backends)
            if (existing->Id() == id.AsView())
            {
                existing = Move(backend);
                return;
            }
        m_backends.PushBack(Move(backend));
        if (m_active.IsEmpty())
            m_active = id;
    }

    bool PhysicsBackends::Unregister(StringView id)
    {
        for (usize i = 0; i < m_backends.Size(); ++i)
            if (m_backends[i]->Id() == id)
            {
                m_backends.RemoveAt(i);
                if (m_active.AsView() == id)
                    m_active = m_backends.IsEmpty() ? String() : String(m_backends[0]->Id());
                return true;
            }
        return false;
    }

    IPhysicsBackend* PhysicsBackends::Find(StringView id) const
    {
        for (const UniquePtr<IPhysicsBackend>& backend : m_backends)
            if (backend->Id() == id)
                return backend.Get();
        return nullptr;
    }

    bool PhysicsBackends::SetActive(StringView id)
    {
        if (Find(id) == nullptr)
            return false;
        m_active = String(id);
        return true;
    }

    IPhysicsBackend* PhysicsBackends::Active() const
    {
        return Find(m_active.AsView());
    }
}
