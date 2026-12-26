// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A sprite animator playing its sprite's atlas clips through a running scene.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import foundation.sprites;
import foundation.sprites.resource;
import engine.render;

using namespace foundation::core;
using namespace engine::render;
namespace scene = foundation::scene;
namespace sprites = foundation::sprites;

namespace
{
    // Each event heard as its name and its string arguments, spaced.
    class Heard final : public scene::IEntityEventSink
    {
    public:
        Array<String> events;

        void OnEntityEvent(scene::Scene&, const scene::EntityEvent& event) override
        {
            String line(event.name);
            for (const Variant& arg : event.args)
            {
                line.Append(u8" ");
                if (arg.Is<String>())
                    line.Append(arg.Get<String>().AsView());
            }
            events.PushBack(Move(line));
        }

        [[nodiscard]] String Joined() const
        {
            String all;
            for (const String& line : events)
            {
                if (!all.IsEmpty())
                    all.Append(u8"; ");
                all.Append(line.AsView());
            }
            return all;
        }
    };

    sprites::SpriteFrame Frame(StringView name, i32 x)
    {
        return sprites::SpriteFrame{String(name), x, 0, 8, 8, Float2{0.0f, 0.0f}, 8, 8, false};
    }

    RefPtr<sprites::SpriteAtlas> Atlas()
    {
        sprites::SpriteAtlasSource source;
        source.frames.PushBack(Frame(u8"w0", 0));
        source.frames.PushBack(Frame(u8"w1", 8));
        source.frames.PushBack(Frame(u8"w2", 16));
        source.frames.PushBack(Frame(u8"w3", 24));
        source.frames.PushBack(Frame(u8"idle", 32));
        sprites::SpriteClip attack;
        attack.name = String(u8"attack");
        const StringView walk[] = {u8"w0", u8"w1", u8"w2", u8"w3"};
        for (const StringView name : walk)
            attack.frames.PushBack(String(name));
        attack.secondsPerFrame = 0.25f;
        attack.loop = false;
        attack.events.PushBack(sprites::SpriteClipEvent{0, String(u8"swing")});
        attack.events.PushBack(sprites::SpriteClipEvent{2, String(u8"hit")});
        source.clips.PushBack(Move(attack));
        sprites::SpriteClip idle;
        idle.name = String(u8"idle");
        idle.frames.PushBack(String(u8"idle"));
        idle.secondsPerFrame = 0.5f;
        source.clips.PushBack(Move(idle));
        RefPtr<sprites::SpriteAtlas> atlas = MakeRef<sprites::SpriteAtlas>(DefaultAllocator());
        atlas->Adopt(source);
        return atlas;
    }

    StringView FrameOf(const SpriteComponentManager& manager, scene::EntityHandle entity)
    {
        return manager.Get(entity)->frame.AsView();
    }
}

TEST_CASE("sprite animator: plays its clip on the sprite, raising its events and its end")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* spriteManager = scene.AddSystem<SpriteComponentManager>();
    auto* animators = scene.AddSystem<SpriteAnimatorComponentManager>();
    Heard heard;
    scene.AddEntityEventSink(heard);

    const scene::EntityHandle hero = scene.CreateEntity(u8"Hero");
    spriteManager->Add(hero).atlas = Atlas();
    animators->Add(hero).clip = String(u8"attack");

    // Still: nothing plays, the sprite keeps what it was given.
    scene.SetSimulationEnabled(false);
    scene.Update(0.1f);
    CHECK(FrameOf(*spriteManager, hero).IsEmpty());
    CHECK_FALSE(animators->IsPlaying(hero));

    scene.SetSimulationEnabled(true);
    scene.Update(0.1f);
    CHECK(animators->IsPlaying(hero));
    CHECK(animators->PlayingClip(hero) == StringView(u8"attack"));
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"w0"));
    CHECK(heard.Joined() == StringView(u8"spriteEvent swing attack"));

    scene.Update(0.5f);
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"w0")); // the frame the tick began on
    CHECK(heard.Joined() == StringView(u8"spriteEvent swing attack; spriteEvent hit attack"));

    heard.events.Clear();
    scene.Update(0.5f);
    CHECK(animators->HasEnded(hero));
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"w3"));
    CHECK(heard.Joined() == StringView(u8"spriteFinished attack"));

    // Ended, it holds.
    heard.events.Clear();
    scene.Update(0.5f);
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"w3"));
    CHECK(heard.events.IsEmpty());

    // Another clip by name, looping.
    animators->Play(hero, u8"idle");
    scene.Update(2.0f);
    scene.Update(2.0f);
    CHECK(animators->IsPlaying(hero));
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"idle"));

    animators->Stop(hero);
    CHECK(animators->StateOf(hero) == SpriteAnimatorState::Idle);

    // A clip the atlas does not have stops the animator.
    animators->Play(hero, u8"dance");
    scene.Update(0.1f);
    CHECK_FALSE(animators->IsPlaying(hero));
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"idle"));
    scene.RemoveEntityEventSink(heard);
}

TEST_CASE("sprite animator: one not to play on start waits for Play")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* spriteManager = scene.AddSystem<SpriteComponentManager>();
    auto* animators = scene.AddSystem<SpriteAnimatorComponentManager>();
    const scene::EntityHandle hero = scene.CreateEntity(u8"Hero");
    spriteManager->Add(hero).atlas = Atlas();
    SpriteAnimatorComponent& animator = animators->Add(hero);
    animator.clip = String(u8"attack");
    animator.playOnStart = false;
    animator.speed = 2.0f;

    scene.Update(0.1f);
    CHECK_FALSE(animators->IsPlaying(hero));

    animators->Play(hero);
    scene.Update(0.3f);
    scene.Update(0.1f);

    // Twice as fast: 0.6 seconds of clip in, the third frame.
    CHECK(FrameOf(*spriteManager, hero) == StringView(u8"w2"));
}
