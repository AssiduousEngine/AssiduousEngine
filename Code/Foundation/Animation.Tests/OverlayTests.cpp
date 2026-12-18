// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// PoseOverlay on the players: a one-shot blends in over the clip's pose, plays once whatever its
// own looping, blends out and says it ended; it plays its loops, or until stopped; a stop blends it
// out; a crossfade eases from the old clip's pose into the new; a graph's pose takes one too.

#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;
import foundation.animation;

using namespace foundation::core;
using namespace foundation::animation;

namespace
{
    void OneBone(Skeleton& s)
    {
        s.Bones()[0].index = 0;
        s.Bones()[0].parentIndex = -1;
        s.FindRootBones();
        s.BuildChildIndices();
        s.ComputeInverseBindPoses();
    }

    // A clip that holds the bone at height `y` for `seconds`.
    void Holding(AnimationClip& clip, f32 y)
    {
        clip.GetOrCreatePositionTrack(0)->AddKeyframe(0.0f, Float3{0, y, 0});
        clip.GetOrCreatePositionTrack(0)->AddKeyframe(clip.duration, Float3{0, y, 0});
    }

    // The bone's height as the player last showed it.
    f32 Height(AnimationPlayer& player)
    {
        (void)player.GetSkinningMatrices(); // evaluates
        return player.GetFinalPoses()[0].position.y;
    }

    // Runs the player `seconds` in 1/100 s steps; how many one-shots ended meanwhile.
    i32 Run(AnimationPlayer& player, f32 seconds)
    {
        i32 ended = 0;
        for (f32 t = 0.0f; t < seconds - 1.0e-4f; t += 0.01f)
        {
            player.Update(0.01f);
            ended += player.ConsumeOneShotEnded() ? 1 : 0;
        }
        return ended;
    }
}

TEST_CASE("overlay: a one-shot blends in over the clip, plays once though it loops, blends out and ends")
{
    Skeleton skeleton{1};
    OneBone(skeleton);
    AnimationClip stand{u8"Stand", 1.0f, true};
    Holding(stand, 0.0f);
    AnimationClip hop{u8"Hop", 1.0f, true}; // a looping clip: the one-shot still plays it once
    Holding(hop, 1.0f);
    AnimationPlayer player{skeleton};
    player.Play(&stand);
    player.Overlay().PlayOneShot(hop, OneShotSettings{1.0f, 0.2f, 0.2f, 0});
    CHECK(player.Overlay().IsPlayingOneShot());

    CHECK(Run(player, 0.1f) == 0);
    CHECK(Height(player) == doctest::Approx(0.5f).epsilon(0.06)); // halfway in
    CHECK(Run(player, 0.4f) == 0);
    CHECK(Height(player) == doctest::Approx(1.0f)); // in full
    CHECK(Run(player, 0.4f) == 0);
    CHECK(Height(player) < 0.6f); // on its way out
    CHECK(Run(player, 0.2f) == 1); // ended once
    CHECK_FALSE(player.Overlay().IsPlayingOneShot());
    CHECK(Height(player) == doctest::Approx(0.0f)); // the clip's own pose again
    CHECK(player.State() == PlaybackState::Playing); // the clip played on underneath
    CHECK(Run(player, 1.0f) == 0);
}

TEST_CASE("overlay: a one-shot plays its loops, or until stopped, and a stop blends it out")
{
    Skeleton skeleton{1};
    OneBone(skeleton);
    AnimationClip stand{u8"Stand", 1.0f, true};
    Holding(stand, 0.0f);
    AnimationClip wave{u8"Wave", 0.5f, false};
    Holding(wave, 1.0f);
    AnimationPlayer player{skeleton};
    player.Play(&stand);

    // Once more after the first: two plays, a second in all.
    player.Overlay().PlayOneShot(wave, OneShotSettings{1.0f, 0.0f, 0.0f, 1});
    CHECK(Run(player, 0.9f) == 0);
    CHECK(Height(player) == doctest::Approx(1.0f));
    CHECK(Run(player, 0.2f) == 1);

    // Until stopped: still playing long after its length; a stop takes it out over 0.2 s.
    player.Overlay().PlayOneShot(wave, OneShotSettings{1.0f, 0.0f, 0.0f, -1});
    CHECK(Run(player, 3.0f) == 0);
    CHECK(player.Overlay().IsPlayingOneShot());
    player.Overlay().StopOneShot(0.2f);
    CHECK(Run(player, 0.1f) == 0);
    CHECK(Height(player) == doctest::Approx(0.5f).epsilon(0.06));
    CHECK(Run(player, 0.15f) == 1);
    CHECK(Height(player) == doctest::Approx(0.0f));

    // A stop with no blend ends it at once.
    player.Overlay().PlayOneShot(wave, OneShotSettings{1.0f, 0.0f, 0.0f, -1});
    CHECK(Run(player, 0.1f) == 0);
    player.Overlay().StopOneShot(0.0f);
    CHECK(Run(player, 0.01f) == 1);
}

TEST_CASE("overlay: a one-shot fires its clip's events each play, and none once stopping")
{
    Skeleton skeleton{1};
    OneBone(skeleton);
    AnimationClip stand{u8"Stand", 1.0f, true};
    Holding(stand, 0.0f);
    stand.AddEvent(0.7f, u8"Step");
    AnimationClip slash{u8"Slash", 0.5f, false};
    Holding(slash, 1.0f);
    slash.AddEvent(0.0f, u8"Swing");
    slash.AddEvent(0.25f, u8"Hit");
    AnimationPlayer player{skeleton};
    Array<String> heard;
    player.SetEventHandler([&heard](StringView name, f32) { heard.PushBack(String(name)); });
    player.Play(&stand);
    player.Update(0.01f);

    // Twice: the second play's swing fires as it starts, the first play's never (it is the
    // starting time, as a clip's).
    player.Overlay().PlayOneShot(slash, OneShotSettings{1.0f, 0.0f, 0.0f, 1});
    (void)Run(player, 1.2f);
    REQUIRE(heard.Size() == 4);
    CHECK(heard[0].AsView() == StringView(u8"Hit"));
    CHECK(heard[1].AsView() == StringView(u8"Swing"));
    CHECK(heard[2].AsView() == StringView(u8"Step"));
    CHECK(heard[3].AsView() == StringView(u8"Hit"));

    // Stopped before its hit: no hit.
    heard.Clear();
    player.Overlay().PlayOneShot(slash, OneShotSettings{1.0f, 0.0f, 0.0f, 0});
    (void)Run(player, 0.1f);
    player.Overlay().StopOneShot(0.3f);
    (void)Run(player, 0.4f);
    for (const String& name : heard)
    {
        CHECK(name.AsView() != StringView(u8"Hit"));
    }
}

TEST_CASE("overlay: a crossfade eases from the old clip's pose into the new one")
{
    Skeleton skeleton{1};
    OneBone(skeleton);
    AnimationClip high{u8"High", 1.0f, true};
    Holding(high, 1.0f);
    AnimationClip low{u8"Low", 1.0f, true};
    Holding(low, 0.0f);
    AnimationPlayer player{skeleton};
    player.Play(&high);
    (void)Run(player, 0.1f);
    CHECK(Height(player) == doctest::Approx(1.0f));

    player.CrossFadeTo(&low, 0.5f);
    CHECK(Run(player, 0.25f) == 0); // a fade is no one-shot: nothing ends
    CHECK(Height(player) == doctest::Approx(0.5f).epsilon(0.06));
    (void)Run(player, 0.3f);
    CHECK(Height(player) == doctest::Approx(0.0f));
    CHECK(player.CurrentClip() == &low);

    // No fade time: a plain switch.
    player.CrossFadeTo(&high, 0.0f);
    (void)Run(player, 0.01f);
    CHECK(Height(player) == doctest::Approx(1.0f));
}

TEST_CASE("overlay: a graph's pose takes a one-shot the same way")
{
    Skeleton skeleton{1};
    OneBone(skeleton);
    AnimationClip hop{u8"Hop", 1.0f, false};
    Holding(hop, 1.0f);
    AnimationGraph graph; // no layers: its pose is the bind pose
    AnimationGraphPlayer player{graph, skeleton};
    player.Overlay().PlayOneShot(hop, OneShotSettings{1.0f, 0.0f, 0.0f, 0});
    player.Update(0.5f);
    CHECK(player.GetLocalPoses()[0].position.y == doctest::Approx(1.0f));
    CHECK_FALSE(player.ConsumeOneShotEnded());
    player.Update(0.6f);
    CHECK(player.ConsumeOneShotEnded());
    CHECK(player.GetLocalPoses()[0].position.y == doctest::Approx(0.0f));
}

TEST_CASE("overlay: a driven one-shot shows the time and weight its driver sets, and Update leaves it")
{
    Skeleton skeleton{1};
    OneBone(skeleton);
    AnimationClip stand{u8"Stand", 1.0f, true};
    Holding(stand, 0.0f);
    AnimationClip rise{u8"Rise", 1.0f, false}; // the bone climbs from 0 to 2 over the second
    rise.GetOrCreatePositionTrack(0)->AddKeyframe(0.0f, Float3{0, 0, 0});
    rise.GetOrCreatePositionTrack(0)->AddKeyframe(1.0f, Float3{0, 2, 0});
    AnimationPlayer player{skeleton};
    player.Play(&stand);

    player.Overlay().DriveOneShot(rise, 0.5f, 1.0f);
    CHECK(player.Overlay().IsDriven());
    CHECK(Run(player, 0.3f) == 0);
    CHECK(Height(player) == doctest::Approx(1.0f)); // still at 0.5 s: Update did not move it
    player.Overlay().DriveOneShot(rise, 0.25f, 0.5f); // a seek back, half shown
    (void)Run(player, 0.01f);
    CHECK(Height(player) == doctest::Approx(0.25f));

    // A stop blends it out from there on its own, and it ends.
    player.Overlay().DriveOneShot(rise, 0.5f, 1.0f);
    player.Overlay().StopOneShot(0.2f);
    CHECK_FALSE(player.Overlay().IsDriven());
    CHECK(Run(player, 0.3f) == 1);
    CHECK_FALSE(player.Overlay().IsPlayingOneShot());
    CHECK(Height(player) == doctest::Approx(0.0f));
}
