// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Backend - the backend registry.

module;
#include "Core/Prelude.h"

module foundation.audio.backend;

import foundation.core;

using namespace foundation::core;

namespace foundation::audio
{
    AudioBackends& AudioBackends::Get()
    {
        static AudioBackends instance;
        return instance;
    }

    void AudioBackends::Register(UniquePtr<IAudioBackend> backend)
    {
        if (!backend)
            return;
        const String id(backend->Id());
        for (UniquePtr<IAudioBackend>& existing : m_backends)
            if (existing->Id() == id.AsView())
            {
                existing = Move(backend);
                return;
            }
        m_backends.PushBack(Move(backend));
        if (m_active.IsEmpty())
            m_active = id;
    }

    bool AudioBackends::Unregister(StringView id)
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

    IAudioBackend* AudioBackends::Find(StringView id) const
    {
        for (const UniquePtr<IAudioBackend>& backend : m_backends)
            if (backend->Id() == id)
                return backend.Get();
        return nullptr;
    }

    bool AudioBackends::SetActive(StringView id)
    {
        if (Find(id) == nullptr)
            return false;
        m_active = String(id);
        return true;
    }

    IAudioBackend* AudioBackends::Active() const
    {
        return Find(m_active.AsView());
    }
}
