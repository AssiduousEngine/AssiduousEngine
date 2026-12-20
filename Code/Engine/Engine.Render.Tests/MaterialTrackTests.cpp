// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Property tracks on an entity's mesh material: the `material` source finds a property by the name
// its material declares, writes it for that mesh alone, and clears it when the material's own
// value comes back.

#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.scene;
import foundation.materials;
import foundation.propertyanimation;
import engine.render;

using namespace foundation::core;
using namespace engine::render;
namespace scene = foundation::scene;
namespace materials = foundation::materials;
namespace propanim = foundation::propertyanimation;

namespace
{
    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-5f; }

    struct Stage
    {
        scene::Scene scene{DefaultAllocator(), u8"material-tracks"};
        MeshComponentManager* meshes = scene.AddSystem<MeshComponentManager>();
        RefPtr<materials::Material> material = materials::MaterialBuilder(u8"shield")
                                                   .Shader(u8"forward")
                                                   .Float(u8"Roughness", 0.5f)
                                                   .Float2(u8"UvOffset", Float2{0.1f, 0.2f})
                                                   .Color(u8"BaseColor", Float4{1.0f, 1.0f, 1.0f, 1.0f})
                                                   .ColorHdr(u8"EmissiveColor", Float4{0.0f, 0.5f, 1.0f, 2.0f})
                                                   .Texture(u8"Albedo")
                                                   .Build();
        scene::EntityHandle entity;

        Stage()
        {
            RegisterRenderPropertyTargets();
            entity = scene.CreateEntity(u8"dome");
            meshes->Add(entity).SetMaterial(material);
        }

        [[nodiscard]] propanim::TrackTarget Bind(StringView target, StringView path, propanim::TrackValueKind kind)
        {
            propanim::PropertyTrack track;
            track.source = String(kMaterialTargetSource);
            track.target = String(target);
            track.propertyPath = String(path);
            track.kind = kind;
            return propanim::ResolveTrackTarget(scene, track);
        }

        [[nodiscard]] bool Overridden(StringView name, Float4& value) const
        {
            return meshes->Get(entity)->FindMaterialProperty(0, name, value);
        }
    };
}

TEST_CASE("material tracks: a write sets the mesh's own value, and the material's own clears it")
{
    Stage stage;
    const propanim::TrackTarget roughness = stage.Bind(u8"0", u8"Roughness", propanim::TrackValueKind::Float);
    REQUIRE(roughness.IsResolved());
    CHECK(Near(propanim::ReadTrackTarget(stage.scene, roughness, stage.entity).Get<f32>(), 0.5f));

    CHECK(propanim::WriteTrackTarget(stage.scene, roughness, stage.entity, Variant::From(0.25f)));
    Float4 set{};
    REQUIRE(stage.Overridden(u8"Roughness", set));
    CHECK(Near(set.x, 0.25f));
    CHECK(Near(propanim::ReadTrackTarget(stage.scene, roughness, stage.entity).Get<f32>(), 0.25f));

    // The shared material stays as authored.
    Float4 own{};
    REQUIRE(stage.material->FindUniformDefault(u8"Roughness", own) != nullptr);
    CHECK(Near(own.x, 0.5f));

    // Its own value back (a restoring finish) leaves no override.
    CHECK(propanim::WriteTrackTarget(stage.scene, roughness, stage.entity, Variant::From(0.5f)));
    CHECK_FALSE(stage.Overridden(u8"Roughness", set));
}

TEST_CASE("material tracks: a property's kind comes from its declaration")
{
    Stage stage;

    // A Float2 animates as a Float3 in x and y.
    const propanim::TrackTarget offset = stage.Bind(u8"0", u8"UvOffset", propanim::TrackValueKind::Float3);
    const Variant read = propanim::ReadTrackTarget(stage.scene, offset, stage.entity);
    REQUIRE(read.Is<Float3>());
    CHECK(Near(read.Get<Float3>().x, 0.1f));
    CHECK(Near(read.Get<Float3>().y, 0.2f));
    CHECK(propanim::WriteTrackTarget(stage.scene, offset, stage.entity, Variant::From(Float3{0.5f, 0.0f, 0.0f})));
    Float4 moved{};
    REQUIRE(stage.Overridden(u8"UvOffset", moved));
    CHECK(Near(moved.x, 0.5f));

    // An HDR colour animates as a colour, its intensity in alpha.
    const propanim::TrackTarget glow = stage.Bind(u8"0", u8"EmissiveColor", propanim::TrackValueKind::Color);
    CHECK(Near(propanim::ReadTrackTarget(stage.scene, glow, stage.entity).Get<Color>().a, 2.0f));

    // A value of another kind writes nothing.
    const propanim::TrackTarget wrong = stage.Bind(u8"0", u8"Roughness", propanim::TrackValueKind::Color);
    CHECK_FALSE(propanim::WriteTrackTarget(stage.scene, wrong, stage.entity, Variant::From(Color{1.0f, 0.0f, 0.0f, 1.0f})));
    Float4 none{};
    CHECK_FALSE(stage.Overridden(u8"Roughness", none));
}

TEST_CASE("material tracks: what the material lacks reads empty and writes nothing")
{
    Stage stage;
    const scene::EntityHandle bare = stage.scene.CreateEntity(u8"bare");

    const propanim::TrackTarget missing = stage.Bind(u8"0", u8"Nothing", propanim::TrackValueKind::Float);
    CHECK(propanim::ReadTrackTarget(stage.scene, missing, stage.entity).IsEmpty());
    CHECK_FALSE(propanim::WriteTrackTarget(stage.scene, missing, stage.entity, Variant::From(1.0f)));

    CHECK(propanim::ReadTrackTarget(stage.scene, stage.Bind(u8"0", u8"Albedo", propanim::TrackValueKind::Float), stage.entity)
              .IsEmpty());
    CHECK(propanim::ReadTrackTarget(stage.scene, stage.Bind(u8"3", u8"Roughness", propanim::TrackValueKind::Float), stage.entity)
              .IsEmpty());

    const propanim::TrackTarget roughness = stage.Bind(u8"0", u8"Roughness", propanim::TrackValueKind::Float);
    CHECK(propanim::ReadTrackTarget(stage.scene, roughness, bare).IsEmpty());
    CHECK_FALSE(propanim::WriteTrackTarget(stage.scene, roughness, bare, Variant::From(1.0f)));

    CHECK(stage.Bind(u8"first", u8"Roughness", propanim::TrackValueKind::Float).status == propanim::TrackTargetStatus::UnknownTarget);
    CHECK(stage.Bind(u8"0", u8"", propanim::TrackValueKind::Float).status == propanim::TrackTargetStatus::UnknownProperty);
}

TEST_CASE("material tracks: a track plays the material along its keys")
{
    Stage stage;
    propanim::PropertyTrack track;
    track.source = String(kMaterialTargetSource);
    track.target = String(u8"0");
    track.propertyPath = String(u8"Roughness");
    track.kind = propanim::TrackValueKind::Float;
    track.channels[0].AddKey(CurveKey{0.0f, 0.0f});
    track.channels[0].AddKey(CurveKey{1.0f, 1.0f});
    const propanim::TrackTarget target = propanim::ResolveTrackTarget(stage.scene, track);
    REQUIRE(target.IsResolved());

    CHECK(propanim::WriteTrackTarget(stage.scene, target, stage.entity,
                                     track.SampleMerged(0.25f, propanim::ReadTrackTarget(stage.scene, target, stage.entity))));
    Float4 quarter{};
    REQUIRE(stage.Overridden(u8"Roughness", quarter));
    CHECK(Near(quarter.x, 0.25f));
}

TEST_CASE("material tracks: the editors are offered each slot's animatable properties")
{
    Stage stage;
    const propanim::PropertyTargetSource* source = propanim::FindPropertyTargetSource(kMaterialTargetSource);
    REQUIRE(source != nullptr);
    Array<propanim::PropertyTargetInfo> targets;
    source->Targets(stage.scene, stage.entity, targets);
    REQUIRE(targets.Size() == 1);
    CHECK(targets[0].name == String(u8"0"));

    auto kindOf = [&](StringView path) -> i32
    {
        for (const propanim::PropertyTargetProperty& property : targets[0].properties)
        {
            if (property.path == path)
                return static_cast<i32>(property.kind);
        }
        return -1;
    };
    CHECK(kindOf(u8"Roughness") == static_cast<i32>(propanim::TrackValueKind::Float));
    CHECK(kindOf(u8"UvOffset") == static_cast<i32>(propanim::TrackValueKind::Float3));
    CHECK(kindOf(u8"BaseColor") == static_cast<i32>(propanim::TrackValueKind::Color));
    CHECK(kindOf(u8"EmissiveColor") == static_cast<i32>(propanim::TrackValueKind::Color));
    CHECK(kindOf(u8"Albedo") == -1); // a texture is not animated
}
