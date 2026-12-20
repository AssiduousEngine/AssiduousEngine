// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// TransientComponent: an entity that goes away once nothing under it plays any more, or after its
// time; only while the scene simulates.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import foundation.scene.resource;

using namespace foundation::core;
using namespace foundation::scene;

namespace
{
    // Stands in for a system with playing components (particles, audio): the entities it names
    // play until they are taken out.
    class Player final : public SceneSystem, public IScenePlayback
    {
    public:
        [[nodiscard]] IScenePlayback* AsPlayback() noexcept override { return this; }
        [[nodiscard]] bool IsPlaying(EntityHandle entity) override
        {
            for (const EntityHandle e : playing)
            {
                if (e == entity)
                {
                    return true;
                }
            }
            return false;
        }
        void Stop(EntityHandle entity)
        {
            for (usize i = 0; i < playing.Size(); ++i)
            {
                if (playing[i] == entity)
                {
                    playing.RemoveAt(i);
                    return;
                }
            }
        }

        Array<EntityHandle> playing;
    };

    struct Running
    {
        Scene scene{DefaultAllocator(), u8"transient"};
        Player* player = scene.AddSystem<Player>();
        TransientComponentManager* transients = scene.AddSystem<TransientComponentManager>();

        Running() { scene.SetSimulationEnabled(true); }
    };
}

TEST_CASE("transient: it stays while something under it plays, and goes with its children once nothing does")
{
    Running r;
    const EntityHandle root = r.scene.CreateEntity(u8"hit");
    const EntityHandle sparks = r.scene.CreateEntity(u8"sparks");
    const EntityHandle smoke = r.scene.CreateEntity(u8"smoke");
    r.scene.SetParent(sparks, root);
    r.scene.SetParent(smoke, root);
    (void)r.transients->Add(root);
    r.player->playing.PushBack(sparks);
    r.player->playing.PushBack(smoke);

    r.scene.Update(0.016f);
    CHECK(r.scene.IsValid(root));

    r.player->Stop(sparks);
    r.scene.Update(0.016f);
    CHECK(r.scene.IsValid(root)); // the smoke still plays

    r.player->Stop(smoke);
    r.scene.Update(0.016f);
    CHECK_FALSE(r.scene.IsValid(root));
    CHECK_FALSE(r.scene.IsValid(smoke));
}

TEST_CASE("transient: with a time it lasts that long, whatever plays under it")
{
    Running r;
    const EntityHandle root = r.scene.CreateEntity(u8"glow");
    r.transients->Add(root).seconds = 0.5f;
    r.player->playing.PushBack(root);

    r.scene.Update(0.25f);
    CHECK(r.scene.IsValid(root));
    r.scene.Update(0.25f);
    CHECK_FALSE(r.scene.IsValid(root));
}

TEST_CASE("transient: an editor's scene keeps what was placed")
{
    Running r;
    r.scene.SetSimulationEnabled(false);
    const EntityHandle root = r.scene.CreateEntity(u8"placed");
    (void)r.transients->Add(root);

    r.scene.Update(0.016f);
    CHECK(r.scene.IsValid(root));
}
