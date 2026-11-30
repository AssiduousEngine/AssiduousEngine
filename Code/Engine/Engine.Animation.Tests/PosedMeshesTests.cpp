// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The meshes an animator manager poses, recorded afresh each frame: their version moves when one
// starts or stops being posed, and stays when the same meshes are posed again (whoever poses them).

#include <doctest/doctest.h>
#include <initializer_list>
#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import engine.animation;

using namespace foundation::core;
namespace scene = foundation::scene;
using engine::animation::PosedMeshes;

TEST_CASE("posed meshes: the version moves when a mesh starts or stops being posed, and only then")
{
    const scene::EntityHandle mesh{3, 1};
    const scene::EntityHandle other{7, 1};
    const scene::EntityHandle reused{3, 2}; // mesh's index, taken by another entity
    const scene::EntityHandle animator{1, 1};
    const scene::EntityHandle second{2, 1};
    PosedMeshes posed;
    const auto frame = [&](std::initializer_list<scene::EntityHandle> meshes, scene::EntityHandle by = {1, 1})
    {
        posed.Begin();
        for (const scene::EntityHandle m : meshes)
            posed.Record(m, by);
        posed.End();
        return posed.Version();
    };

    const u64 none = frame({});
    const u64 one = frame({mesh});
    CHECK(one != none); // starts being posed
    CHECK(frame({mesh}) == one); // the same again
    CHECK(frame({mesh}, second) == one); // by another animator: still posed
    posed.Begin();
    posed.Record(mesh, animator);
    posed.Record(mesh, second); // two animators naming it in one frame
    posed.End();
    CHECK(posed.Version() == one);

    const u64 two = frame({mesh, other});
    CHECK(two != one); // another starts
    const u64 back = frame({mesh});
    CHECK(back != two); // and stops
    const u64 taken = frame({reused});
    CHECK(taken != back); // the index posed is another entity's now
    CHECK(frame({}) != taken); // nothing posed
}
