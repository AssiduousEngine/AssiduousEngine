// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Pipeline::Scene - the scene contributors' registry, defined once for every library.

module;
#include "Core/Prelude.h"

module scene.pipeline;

import foundation.core;

using namespace foundation::core;

namespace pipeline
{
    ModelSceneContributors& ModelSceneContributors::Get()
    {
        static ModelSceneContributors instance;
        return instance;
    }

    void ModelSceneContributors::Register(UniquePtr<IModelSceneContributor> contributor)
    {
        if (!contributor)
            return;
        for (UniquePtr<IModelSceneContributor>& existing : m_contributors)
            if (existing->Id() == contributor->Id())
            {
                existing = Move(contributor);
                return;
            }
        m_contributors.PushBack(Move(contributor));
    }

    bool ModelSceneContributors::Unregister(StringView id)
    {
        for (usize i = 0; i < m_contributors.Size(); ++i)
            if (m_contributors[i]->Id() == id)
            {
                m_contributors.RemoveAt(i);
                return true;
            }
        return false;
    }

    IModelSceneContributor* ModelSceneContributors::Find(StringView id) const
    {
        for (const UniquePtr<IModelSceneContributor>& contributor : m_contributors)
            if (contributor->Id() == id)
                return contributor.Get();
        return nullptr;
    }
}
