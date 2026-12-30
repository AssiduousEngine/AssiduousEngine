// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Resource-reference layer: ParticleEffectComponent's effectAsset resource::Ref round-trips
// through scene serialization by Guid, resolves through the ResourceManager's proxy handles,
// and the manager clones the cooked effect into a live instance on the next tick.

#include <atomic> // gcc modules: pull in std::atomic's always_inline bodies before any import
                  // (this import mix otherwise fails with "function body not available")
#include <doctest/doctest.h>

#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;
import foundation.materials;
import foundation.vfs;
import foundation.content;
import foundation.resource;
import particles.foundation;
import particles.engine;
import engine.render; // CameraComponentManager (the primary camera the manager reads)
import foundation.scene;
import foundation.scene.resource;
import foundation.sequence; // a sequence plays a part's effect
import foundation.render; // ExtractedScene (what the manager extracts into)
import foundation.geometry; // Primitives (a mesh for mesh particles)
import foundation.script.facades; // script::Entity (what scene.particles takes)
import foundation.xml;
import foundation.xml.serialization; // an older component record, read from its text

using namespace foundation::core;
using namespace particles;
namespace scene = foundation::scene;
namespace resource = foundation::resource;

namespace
{
    void RemoveTree(StringView root)
    {
        foundation::vfs::NativeFileSystem fs(root, foundation::core::DefaultAllocator());
        Array<foundation::vfs::DirEntry> entries;
        if (fs.AsEnumerable()->Enumerate(u8"", entries).IsOk())
        {
            for (const auto& e : entries)
            {
                if (!e.isDirectory)
                {
                    (void)fs.AsWritable()->Delete(e.name.AsView());
                }
            }
        }
        (void)RemoveDirectory(root);
    }
}

TEST_CASE("resource-ref: scene round-trip resolves the effect ref and the manager attaches it")
{
    const StringView dir = u8"scratch_pfxref_test_db";
    RemoveTree(dir);
    (void)CreateDirectory(dir);
    foundation::vfs::NativeFileSystem mount(dir, foundation::core::DefaultAllocator());

    particles::RegisterParticleEffectResource();

    // Cook an effect with one 64-particle system into the content DB.
    foundation::content::ContentDatabase cookedDb(foundation::core::DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
    Guid effectId;
    {
        particles::ParticleEffectResource resource;
        particles::ParticleSystem& sys = resource.Effect().AddSystem(64);
        sys.emitter.isEmitting = true;
        foundation::content::Instance* inst = cookedDb.RootGroup()->CreateInstance(
            u8"Puff", particles::ParticleEffectResource::StaticType());
        REQUIRE(inst != nullptr);
        REQUIRE(inst->WriteObject(resource).IsOk());
        effectId = inst->Id();
    }

    resource::ResourceManager resources(DefaultAllocator(), cookedDb);
    particles::ParticleEffectFactory factory;
    resources.AddFactory(&factory);

    // Author a scene whose ParticleEffectComponent references the effect by guid only.
    MemoryStream blob;
    {
        scene::Scene scene{DefaultAllocator()};
        scene.AddSystem<particles::ParticleEffectComponentManager>();
        const scene::EntityHandle e = scene.CreateEntity(u8"Emitter");
        particles::ParticleEffectComponent& c =
            scene.GetSystem<particles::ParticleEffectComponentManager>()->Add(e);
        c.effectAsset.SetId(effectId);
        c.lightRange = 7.0f;

        BinarySerializer ar(blob, SerializeMode::Write);
        scene::SerializeScene(ar, scene);
        REQUIRE(ar.IsOk());
    }

    scene::Scene loaded{DefaultAllocator()};
    loaded.AddSystem<particles::ParticleEffectComponentManager>();
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    {
        BinarySerializer ar(blob, SerializeMode::Read);
        scene::SerializeScene(ar, loaded);
        REQUIRE(ar.IsOk());
    }

    auto* mgr = loaded.GetSystem<particles::ParticleEffectComponentManager>();
    REQUIRE(mgr != nullptr);
    REQUIRE(mgr->ComponentCount() == 1u);
    const particles::ParticleEffectComponent* c = nullptr;
    mgr->ForEach([&](const particles::ParticleEffectComponent& pc, scene::EntityHandle) { c = &pc; });
    REQUIRE(c != nullptr);
    CHECK(c->effectAsset.id == effectId);
    CHECK(c->effectAsset.Get() == nullptr);
    CHECK(c->lightRange == doctest::Approx(7.0f));

    scene::ResolveSceneResources(loaded, resources);
    particles::ParticleEffectResource* live = c->effectAsset.Get();
    REQUIRE(live != nullptr);
    CHECK(live->Effect().SystemCount() == 1);

    // The manager attaches (clones and instantiates) on the next tick: the component gets its own
    // effect clone, not the shared cooked template.
    CHECK(c->instance.Get() == nullptr);
    loaded.Update(1.0f / 60.0f);
    REQUIRE(c->instance.Get() != nullptr);
    REQUIRE(c->ownedEffect.Get() != nullptr);
    CHECK(c->ownedEffect.Get() != &live->Effect());
    CHECK(c->ownedEffect->SystemCount() == 1);
    CHECK(c->attachedResource == live);

    RemoveTree(dir);
}

TEST_CASE("resource-ref: SetEffect(proxy) still attaches immediately (sample path)")
{
    const StringView dir = u8"scratch_pfxref_test_db2";
    RemoveTree(dir);
    (void)CreateDirectory(dir);
    foundation::vfs::NativeFileSystem mount(dir, foundation::core::DefaultAllocator());

    particles::RegisterParticleEffectResource();
    foundation::content::ContentDatabase cookedDb(foundation::core::DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
    Guid effectId;
    {
        particles::ParticleEffectResource resource;
        (void)resource.Effect().AddSystem(16);
        foundation::content::Instance* inst = cookedDb.RootGroup()->CreateInstance(
            u8"Spark", particles::ParticleEffectResource::StaticType());
        REQUIRE(inst != nullptr);
        REQUIRE(inst->WriteObject(resource).IsOk());
        effectId = inst->Id();
    }
    resource::ResourceManager resources(DefaultAllocator(), cookedDb);
    particles::ParticleEffectFactory factory;
    resources.AddFactory(&factory);

    particles::ParticleEffectComponent c;
    c.SetEffect(resources.Bind<particles::ParticleEffectResource>(effectId));
    REQUIRE(c.instance.Get() != nullptr);
    REQUIRE(c.effectAsset.Get() != nullptr);
    CHECK(c.attachedResource == c.effectAsset.Get());

    RemoveTree(dir);
}

TEST_CASE("particles: entity-active - starts-inactive never attaches/emits; toggle freezes the sim")
{
    particles::RegisterParticleEffectResource();

    scene::Scene sceneObj{DefaultAllocator()};
    sceneObj.AddSystem<particles::ParticleEffectComponentManager>();
    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Emitter");
    particles::ParticleEffectComponent& c =
        sceneObj.GetSystem<particles::ParticleEffectComponentManager>()->Add(e);

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(64);
    sys.emitter.isEmitting = true;
    sys.emitter.spawnRate = 100.0f;
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime =
        particles::RangeFloat{10.0f, 10.0f}; // long-lived so alive counts are stable
    c.effectAsset = res.Get();

    // Starts inactive: the manager never attaches, nothing emits.
    sceneObj.SetActive(e, false);
    sceneObj.Update(0.1f);
    sceneObj.Update(0.1f);
    CHECK(c.instance.Get() == nullptr);

    // Activation: attaches and simulates.
    sceneObj.SetActive(e, true);
    sceneObj.Update(0.1f); // attach tick
    REQUIRE(c.instance.Get() != nullptr);
    sceneObj.Update(0.2f);
    const i32 alive = c.instance->Effect().GetSystem(0)->AliveCount();
    CHECK(alive > 0);

    // Deactivate: live particles freeze (no simulation, no emission, no decay).
    sceneObj.SetActive(e, false);
    sceneObj.Update(0.5f);
    CHECK(c.instance->Effect().GetSystem(0)->AliveCount() == alive);
}

namespace
{
    // An effect that emits steadily, its particles long lived so alive counts only grow.
    RefPtr<particles::ParticleEffectResource> SteadyEffect()
    {
        RefPtr<particles::ParticleEffectResource> res =
            MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
        particles::ParticleSystem& sys = res->Effect().AddSystem(64);
        sys.emitter.isEmitting = true;
        sys.emitter.spawnRate = 100.0f;
        sys.AddInitializer<particles::LifetimeInitializer>().lifetime =
            particles::RangeFloat{10.0f, 10.0f};
        return res;
    }

    i32 Alive(const particles::ParticleEffectComponent& c)
    {
        return c.instance->Effect().GetSystem(0)->AliveCount();
    }

    foundation::script::Entity ScriptEntity(scene::Scene& level, scene::EntityHandle e)
    {
        return foundation::script::Entity{&level, e.index, e.generation};
    }
}

TEST_CASE("particles: an effect that does not auto play waits for play")
{
    particles::RegisterParticleEffectResource();
    scene::Scene level{DefaultAllocator()};
    auto* manager = level.AddSystem<particles::ParticleEffectComponentManager>();
    const scene::EntityHandle e = level.CreateEntity(u8"Charge");
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.autoPlay = false;
    RefPtr<particles::ParticleEffectResource> res = SteadyEffect();
    c.effectAsset = res.Get();

    level.Update(0.1f);
    level.Update(0.1f);
    REQUIRE(c.instance.Get() != nullptr);
    CHECK(Alive(c) == 0);

    particles::SceneParticlesFacade particlesOf{&level};
    CHECK(!particlesOf.isPlaying(ScriptEntity(level, e)));
    particlesOf.play(ScriptEntity(level, e));
    level.Update(0.1f);
    CHECK(Alive(c) > 0);
}

TEST_CASE("particles: play and stop before the effect attaches hold when it does, and again")
{
    particles::RegisterParticleEffectResource();
    scene::Scene level{DefaultAllocator()};
    auto* manager = level.AddSystem<particles::ParticleEffectComponentManager>();
    const scene::EntityHandle stopped = level.CreateEntity(u8"Stopped");
    const scene::EntityHandle played = level.CreateEntity(u8"Played");
    RefPtr<particles::ParticleEffectResource> first = SteadyEffect();
    RefPtr<particles::ParticleEffectResource> second = SteadyEffect();
    RefPtr<particles::ParticleEffectResource> reloaded = SteadyEffect();
    manager->Add(stopped).effectAsset = first.Get();
    particles::ParticleEffectComponent& idle = manager->Add(played);
    idle.autoPlay = false;
    idle.effectAsset = second.Get();

    particles::SceneParticlesFacade particlesOf{&level};
    particlesOf.stop(ScriptEntity(level, stopped));
    particlesOf.play(ScriptEntity(level, played));
    level.Update(0.1f);
    CHECK(Alive(*manager->Get(stopped)) == 0);
    CHECK(Alive(*manager->Get(played)) > 0);

    // A reload swaps the effect: the stopped one stays stopped.
    manager->Edit(stopped)->effectAsset = reloaded.Get();
    level.Update(0.1f);
    CHECK(Alive(*manager->Get(stopped)) == 0);
}

// Before autoPlay the component was never versioned: every scene and prefab saved then holds its
// records at version 0, and they must still load.
TEST_CASE("particles: an unversioned effect record reads as playing")
{
    particles::RegisterParticleComponentReflection();
    const TypeInfo& type = TypeOf<particles::ParticleEffectComponent>();
    CHECK(type.dataVersion == 4u);
    CHECK(type.readsLegacyData);
    CHECK(type.minReadDataVersion == 0u);
    foundation::xml::XmlDocument doc(DefaultAllocator());
    REQUIRE(doc.Parse(u8"<root><string name=\"effect\">00000000-0000-0000-0000-000000000000</string>"
                      u8"<string name=\"mesh\">00000000-0000-0000-0000-000000000000</string>"
                      u8"<string name=\"material\">00000000-0000-0000-0000-000000000000</string>"
                      u8"<f32 name=\"meshScale\">1</f32><f32 name=\"lightIntensity\">4</f32>"
                      u8"<f32 name=\"lightRange\">7</f32><bool name=\"visible\">true</bool></root>") ==
            foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(doc);
    const SerializedDataVersion chain[] = {{type.id, 0}};
    reader.PushVersionScope(chain, 1);
    particles::ParticleEffectComponent c; // a fresh component, as a load reads into
    particles::Serialize(reader, c);
    reader.PopVersionScope();
    CHECK(reader.IsOk()); // no autoPlay field asked of an older record
    CHECK(c.lightRange == doctest::Approx(7.0f));
    CHECK(c.autoPlay);
    CHECK(c.sizeScale == doctest::Approx(1.0f)); // an older record draws the effect's own sizes
}

TEST_CASE("particles: a placement's size scale is read from its record")
{
    particles::RegisterParticleComponentReflection();
    const TypeInfo& type = TypeOf<particles::ParticleEffectComponent>();
    foundation::xml::XmlDocument doc(DefaultAllocator());
    REQUIRE(doc.Parse(u8"<root><string name=\"effect\">00000000-0000-0000-0000-000000000000</string>"
                      u8"<string name=\"mesh\">00000000-0000-0000-0000-000000000000</string>"
                      u8"<string name=\"material\">00000000-0000-0000-0000-000000000000</string>"
                      u8"<f32 name=\"meshScale\">1</f32><f32 name=\"lightIntensity\">4</f32>"
                      u8"<f32 name=\"lightRange\">4</f32><bool name=\"visible\">true</bool>"
                      u8"<bool name=\"autoPlay\">true</bool><f32 name=\"sizeScale\">2.5</f32></root>") ==
            foundation::xml::XmlResult::Ok);
    foundation::xml::XmlSerializer reader(doc);
    const SerializedDataVersion chain[] = {{type.id, 3}};
    reader.PushVersionScope(chain, 1);
    particles::ParticleEffectComponent c;
    particles::Serialize(reader, c);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(c.sizeScale == doctest::Approx(2.5f));
}

TEST_CASE("particles: a placement's size scale scales its billboards")
{
    // One effect on two placements: the one scaled up draws its billboards that much larger,
    // where the particles are unchanged, and its bounds grow with them.
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(8);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    (void)sys.AddInitializer<particles::SizeInitializer>();
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 1;

    const scene::EntityHandle small = sceneObj.CreateEntity(u8"Slime");
    manager->Add(small).effectAsset = res.Get();
    const scene::EntityHandle large = sceneObj.CreateEntity(u8"Golem");
    particles::ParticleEffectComponent& largeComponent = manager->Add(large);
    largeComponent.effectAsset = res.Get();
    largeComponent.sizeScale = 3.0f;
    sceneObj.Update(0.016f);

    const scene::EntityHandle placements[] = {small, large};
    for (const scene::EntityHandle e : placements)
    {
        const particles::ParticleEffectComponent* c = manager->Get(e);
        REQUIRE(c != nullptr);
        REQUIRE(c->instance.Get() != nullptr);
        particles::ParticleSystem* live = c->instance->Effect().GetSystem(0);
        REQUIRE(live->AliveCount() == 1);
        (*live->Streams().Sizes())[0] = Float2{0.5f, 0.25f};
        (*live->Streams().Positions())[0] = Float3{0.0f, 0.0f, 0.0f};
    }

    foundation::render::ExtractedScene snapshot{DefaultAllocator()};
    manager->ExtractRenderData(snapshot);
    REQUIRE(snapshot.Items().Size() == 2u);
    const auto* first = static_cast<const particles::ParticleBillboardRenderData*>(snapshot.Items()[0]);
    const auto* second = static_cast<const particles::ParticleBillboardRenderData*>(snapshot.Items()[1]);
    CHECK(first->instances[0].width == doctest::Approx(0.5f));
    CHECK(first->instances[0].height == doctest::Approx(0.25f));
    CHECK(second->instances[0].width == doctest::Approx(1.5f));
    CHECK(second->instances[0].height == doctest::Approx(0.75f));
    CHECK(second->worldRadius > first->worldRadius);
}

// A system's depth bias rides on each of its billboards to the vertex shader, which tests the
// billboard's depth that much nearer the camera.
TEST_CASE("particles: a system's depth bias reaches its billboards")
{
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(8);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 2;
    sys.depthBias = 0.75f;

    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Hit");
    manager->Add(e).effectAsset = res.Get();
    sceneObj.Update(0.016f);

    foundation::render::ExtractedScene snapshot{DefaultAllocator()};
    manager->ExtractRenderData(snapshot);
    REQUIRE(snapshot.Items().Size() == 1u);
    const auto* data = static_cast<const particles::ParticleBillboardRenderData*>(snapshot.Items()[0]);
    REQUIRE(data->count == 2u);
    CHECK(data->instances[0].depthBias == doctest::Approx(0.75f));
    CHECK(data->instances[1].depthBias == doctest::Approx(0.75f));
}

// A ribbon draws its texture's centre column along its length by default, and stretched over it,
// newest to oldest, in Stretch; across it the texture's top to bottom either way.
TEST_CASE("particles: a trail lays its texture along its length when stretched")
{
    particles::RegisterParticleEffectResource();
    const particles::TrailTextureMode modes[] = {particles::TrailTextureMode::Column,
                                                 particles::TrailTextureMode::Stretch};
    for (const particles::TrailTextureMode mode : modes)
    {
        scene::Scene sceneObj{DefaultAllocator()};
        auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

        RefPtr<particles::ParticleEffectResource> res =
            MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
        particles::ParticleSystem& sys = res->Effect().AddSystem(4);
        sys.renderMode = particles::ParticleRenderMode::Trail;
        sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{10.0f, 10.0f};
        sys.AddInitializer<particles::VelocityInitializer>().baseVelocity = Float3{4.0f, 0.0f, 0.0f};
        sys.emitter.mode = particles::EmissionMode::Burst;
        sys.emitter.burstCount = 1;
        sys.trail.enabled = true;
        sys.trail.textureMode = mode;

        const scene::EntityHandle e = sceneObj.CreateEntity(u8"Bolt");
        sceneObj.SetLocalPosition(e, Float3{0.0f, 0.0f, -10.0f});
        manager->Add(e).effectAsset = res.Get();
        for (i32 step = 0; step < 8; ++step)
        {
            sceneObj.Update(0.05f);
        }

        foundation::render::ExtractedScene snapshot{DefaultAllocator()};
        manager->ExtractRenderData(snapshot);
        REQUIRE(snapshot.Items().Size() == 1u);
        const auto* trail = static_cast<const particles::ParticleTrailRenderData*>(snapshot.Items()[0]);
        REQUIRE(trail->vertexCount > 0u);
        f32 least = 1.0f;
        f32 most = 0.0f;
        for (u32 i = 0; i < trail->vertexCount; ++i)
        {
            const Float2 uv = trail->vertices[i].texCoord;
            least = Min(least, uv.x);
            most = Max(most, uv.x);
            CHECK((uv.y == 0.0f || uv.y == 1.0f));
        }
        if (mode == particles::TrailTextureMode::Column)
        {
            CHECK(least == 0.5f);
            CHECK(most == 0.5f);
        }
        else
        {
            CHECK(least == 0.0f);
            CHECK(most == 1.0f);
        }
    }
}

// A distorting system's billboards and ribbons draw in the Distortion category, carrying its
// distortion settings.
TEST_CASE("particles: a distorting system draws in the Distortion category with its settings")
{
    particles::RegisterParticleEffectResource();
    const particles::ParticleRenderMode modes[] = {particles::ParticleRenderMode::Billboard,
                                                   particles::ParticleRenderMode::Trail};
    for (const particles::ParticleRenderMode mode : modes)
    {
        scene::Scene sceneObj{DefaultAllocator()};
        auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

        RefPtr<particles::ParticleEffectResource> res =
            MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
        particles::ParticleSystem& sys = res->Effect().AddSystem(4);
        sys.renderMode = mode;
        sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{10.0f, 10.0f};
        sys.AddInitializer<particles::VelocityInitializer>().baseVelocity = Float3{4.0f, 0.0f, 0.0f};
        sys.emitter.mode = particles::EmissionMode::Burst;
        sys.emitter.burstCount = 1;
        sys.trail.enabled = true;
        sys.blendMode = particles::ParticleBlendMode::Distortion;
        sys.distortionShape = foundation::materials::DistortionShape::Swirl;
        sys.distortionStrength = 0.4f;
        sys.distortionScroll = Float2{0.5f, 0.0f};
        sys.distortionRadius = 0.3f;
        sys.distortionWidth = 0.2f;

        const scene::EntityHandle e = sceneObj.CreateEntity(u8"Haze");
        sceneObj.SetLocalPosition(e, Float3{0.0f, 0.0f, -10.0f});
        manager->Add(e).effectAsset = res.Get();
        for (i32 step = 0; step < 8; ++step)
        {
            sceneObj.Update(0.05f);
        }

        foundation::render::ExtractedScene snapshot{DefaultAllocator()};
        manager->ExtractRenderData(snapshot);
        REQUIRE(snapshot.Items().Size() == 1u);
        const auto* data = static_cast<const particles::ParticleRenderDataBase*>(snapshot.Items()[0]);
        CHECK(data->category == foundation::render::RenderCategories::Distortion);
        const foundation::materials::Distortion distortion =
            (mode == particles::ParticleRenderMode::Trail)
                ? static_cast<const particles::ParticleTrailRenderData*>(data)->distortion
                : static_cast<const particles::ParticleBillboardRenderData*>(data)->distortion;
        CHECK(distortion.shape == foundation::materials::DistortionShape::Swirl);
        CHECK(distortion.strength == doctest::Approx(0.4f));
        CHECK(distortion.scroll.x == doctest::Approx(0.5f));
        CHECK(distortion.scroll.y == doctest::Approx(0.0f));
        CHECK(distortion.radius == doctest::Approx(0.3f));
        CHECK(distortion.width == doctest::Approx(0.2f));
    }
}

// A placement drawn after tonemap puts its billboards and ribbons among the Post Tonemap sprites
// (the WorldUI category); a distorting system keeps its own pass, and an older record draws before.
TEST_CASE("particles: a post tonemap placement draws its billboards and ribbons in the WorldUI category")
{
    particles::RegisterParticleEffectResource();
    const particles::ParticleRenderMode modes[] = {particles::ParticleRenderMode::Billboard,
                                                   particles::ParticleRenderMode::Trail};
    const particles::ParticleBlendMode blends[] = {particles::ParticleBlendMode::Alpha,
                                                   particles::ParticleBlendMode::Distortion};
    const bool postTonemaps[] = {false, true};
    for (const particles::ParticleRenderMode mode : modes)
        for (const particles::ParticleBlendMode blend : blends)
            for (const bool postTonemap : postTonemaps)
            {
                scene::Scene sceneObj{DefaultAllocator()};
                auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();
                RefPtr<particles::ParticleEffectResource> res =
                    MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
                particles::ParticleSystem& sys = res->Effect().AddSystem(4);
                sys.renderMode = mode;
                sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{10.0f, 10.0f};
                sys.AddInitializer<particles::VelocityInitializer>().baseVelocity = Float3{4.0f, 0.0f, 0.0f};
                sys.emitter.mode = particles::EmissionMode::Burst;
                sys.emitter.burstCount = 1;
                sys.trail.enabled = true;
                sys.blendMode = blend;

                const scene::EntityHandle e = sceneObj.CreateEntity(u8"Spark");
                sceneObj.SetLocalPosition(e, Float3{0.0f, 0.0f, -10.0f});
                particles::ParticleEffectComponent& c = manager->Add(e);
                c.effectAsset = res.Get();
                c.postTonemap = postTonemap;
                for (i32 step = 0; step < 8; ++step)
                {
                    sceneObj.Update(0.05f);
                }

                foundation::render::ExtractedScene snapshot{DefaultAllocator()};
                manager->ExtractRenderData(snapshot);
                REQUIRE(snapshot.Items().Size() == 1u);
                const foundation::render::RenderCategory expected =
                    blend == particles::ParticleBlendMode::Distortion ? foundation::render::RenderCategories::Distortion
                    : postTonemap                                     ? foundation::render::RenderCategories::WorldUI
                                                                      : foundation::render::RenderCategories::Transparent;
                CHECK(snapshot.Items()[0]->category == expected);
            }
}

TEST_CASE("particles: a placement's post tonemap switch is read from its record, off in an older one")
{
    particles::RegisterParticleComponentReflection();
    const TypeInfo& type = TypeOf<particles::ParticleEffectComponent>();
    const auto read = [&](u32 version, const char8_t* tail)
    {
        foundation::xml::XmlDocument doc(DefaultAllocator());
        String text(u8"<root><string name=\"effect\">00000000-0000-0000-0000-000000000000</string>"
                    u8"<string name=\"mesh\">00000000-0000-0000-0000-000000000000</string>"
                    u8"<string name=\"material\">00000000-0000-0000-0000-000000000000</string>"
                    u8"<f32 name=\"meshScale\">1</f32><f32 name=\"lightIntensity\">4</f32>"
                    u8"<f32 name=\"lightRange\">4</f32><bool name=\"visible\">true</bool>"
                    u8"<bool name=\"autoPlay\">true</bool><f32 name=\"sizeScale\">1</f32>");
        text.Append(StringView(tail));
        text.Append(StringView(u8"</root>"));
        REQUIRE(doc.Parse(text.AsView()) == foundation::xml::XmlResult::Ok);
        foundation::xml::XmlSerializer reader(doc);
        const SerializedDataVersion chain[] = {{type.id, version}};
        reader.PushVersionScope(chain, 1);
        particles::ParticleEffectComponent c;
        particles::Serialize(reader, c);
        reader.PopVersionScope();
        CHECK(reader.IsOk());
        return c.postTonemap;
    };
    CHECK(read(4, u8"<bool name=\"postTonemap\">true</bool>"));
    CHECK_FALSE(read(3, u8"")); // no field asked of an older record
}

// A mesh particle's material decides its category as a mesh's does: a distortion material draws in
// the distortion pass.
TEST_CASE("particles: a mesh particle with a distortion material draws in the Distortion category")
{
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(4);
    sys.renderMode = particles::ParticleRenderMode::Mesh;
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 1;

    RefPtr<foundation::geometry::StaticMesh> cube = foundation::geometry::Primitives::Cube(DefaultAllocator());
    RefPtr<foundation::materials::Material> shimmer = MakeRef<foundation::materials::Material>(DefaultAllocator());
    shimmer->pipeline.blendMode = foundation::materials::BlendMode::Distortion;
    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Shimmer");
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.effectAsset = res.Get();
    c.mesh = cube.Get();
    c.material = shimmer.Get();
    sceneObj.Update(0.016f);

    foundation::render::ExtractedScene snapshot{DefaultAllocator()};
    manager->ExtractRenderData(snapshot);
    REQUIRE(snapshot.Items().Size() == 1u);
    CHECK(snapshot.Items()[0]->category == foundation::render::RenderCategories::Distortion);
}

// A mesh particle scales by its size with separate axes: x across and through the mesh, y up it,
// times the mesh scale.
TEST_CASE("particles: a mesh particle takes its height from its size's y")
{
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(4);
    sys.renderMode = particles::ParticleRenderMode::Mesh;
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    (void)sys.AddInitializer<particles::SizeInitializer>();
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 1;

    RefPtr<foundation::geometry::StaticMesh> cube = foundation::geometry::Primitives::Cube(DefaultAllocator());
    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Shards");
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.effectAsset = res.Get();
    c.mesh = cube.Get();
    c.meshScale = 2.0f;
    sceneObj.Update(0.016f);

    REQUIRE(c.instance.Get() != nullptr);
    particles::ParticleSystem* live = c.instance->Effect().GetSystem(0);
    REQUIRE(live->AliveCount() == 1);
    (*live->Streams().Sizes())[0] = Float2{0.25f, 1.0f};
    (*live->Streams().Positions())[0] = Float3::Zero;
    if (particles::CPUStream<f32>* rotations = live->Streams().Rotations())
    {
        (*rotations)[0] = 0.0f;
    }

    foundation::render::ExtractedScene snapshot{DefaultAllocator()};
    manager->ExtractRenderData(snapshot);
    REQUIRE(snapshot.Items().Size() == 1u);
    const auto* data = static_cast<const foundation::render::MultiMeshRenderData*>(snapshot.Items()[0]);
    REQUIRE(data->instanceCount == 1u);
    const Float4x4& world = data->transforms[0];
    auto row = [&](i32 r) { return Length(Float3{world.m[r][0], world.m[r][1], world.m[r][2]}); };
    CHECK(row(0) == doctest::Approx(0.5f));
    CHECK(row(1) == doctest::Approx(2.0f));
    CHECK(row(2) == doctest::Approx(0.5f));
}

TEST_CASE("particles: the manager takes its camera position from the scene's primary camera")
{
    // The alpha sort and the trail ribbons work from this point; it must follow the scene's primary
    // camera rather than stay at the origin.
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* particlesManager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();
    auto* cameras = sceneObj.AddSystem<engine::render::CameraComponentManager>();

    sceneObj.Update(0.1f);
    CHECK(particlesManager->CameraPosition().x == doctest::Approx(0.0f)); // no camera yet: the origin

    // The manager ticks in PostUpdate and the scene refreshes world matrices after that phase, so
    // the camera (like the emitters' own positions) is read one frame late: two ticks.
    const scene::EntityHandle camEntity = sceneObj.CreateEntity(u8"Camera");
    sceneObj.SetLocalPosition(camEntity, Float3{3, 4, 5});
    engine::render::CameraComponent& cam = cameras->Add(camEntity);
    cam.primary = true;
    sceneObj.Update(0.1f);
    sceneObj.Update(0.1f);
    CHECK(particlesManager->CameraPosition().x == doctest::Approx(3.0f));
    CHECK(particlesManager->CameraPosition().y == doctest::Approx(4.0f));
    CHECK(particlesManager->CameraPosition().z == doctest::Approx(5.0f));

    // It follows the camera.
    sceneObj.SetLocalPosition(camEntity, Float3{-1, 0, 2});
    sceneObj.Update(0.1f);
    sceneObj.Update(0.1f);
    CHECK(particlesManager->CameraPosition().x == doctest::Approx(-1.0f));
    CHECK(particlesManager->CameraPosition().z == doctest::Approx(2.0f));

    // An inactive primary is skipped: nothing else to pick, so the last known point stands.
    sceneObj.SetActive(camEntity, false);
    sceneObj.Update(0.1f);
    sceneObj.Update(0.1f);
    CHECK(particlesManager->CameraPosition().x == doctest::Approx(-1.0f));
}

// An effect on an entity made and placed this frame, the way a spawned prefab is, fires its
// one-shot burst where the entity is: the simulation runs once the transforms are final, not
// before, when a new entity's world position still reads the origin.
TEST_CASE("particles: a spawned one-shot bursts where its entity is")
{
    particles::RegisterParticleEffectResource();

    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(32);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 6;

    sceneObj.Update(0.016f); // a scene already running
    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Burst");
    sceneObj.SetLocalPosition(e, Float3{12.0f, 3.0f, -40.0f});
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.effectAsset = res.Get();
    sceneObj.Update(0.016f);

    REQUIRE(c.instance.Get() != nullptr);
    const particles::ParticleSystem* live = c.instance->Effect().GetSystem(0);
    REQUIRE(live->AliveCount() == 6); // the one burst, on the first step
    for (i32 i = 0; i < 6; ++i)
    {
        CHECK(Length((*live->Streams().Positions())[i] - Float3{12.0f, 3.0f, -40.0f}) < 0.1f);
    }
}

// The entity's rotation reaches its effect: a world-space start velocity authored along z leaves
// along x from an entity turned a quarter about y.
TEST_CASE("particles: an effect spawns in its entity's facing")
{
    particles::RegisterParticleEffectResource();

    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(8);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    sys.AddInitializer<particles::VelocityInitializer>().baseVelocity = Float3{0.0f, 0.0f, 2.0f};
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 1;

    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Breath");
    Transform turned = sceneObj.GetLocalTransform(e);
    turned.rotation = Quaternion::FromAxisAngle(Float3::UnitY, 1.5707964f);
    sceneObj.SetLocalTransform(e, turned);
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.effectAsset = res.Get();
    sceneObj.Update(0.016f);

    REQUIRE(c.instance.Get() != nullptr);
    const particles::ParticleSystem* live = c.instance->Effect().GetSystem(0);
    REQUIRE(live->AliveCount() == 1);
    CHECK((*live->Streams().StartVelocities())[0].x == doctest::Approx(2.0f).epsilon(1e-4));
    CHECK(Abs((*live->Streams().StartVelocities())[0].z) < 1e-4f);
}

TEST_CASE("particles: the simulated (sRGB) colour reaches billboards and lights decoded to linear")
{
    // An effect's colours are authored sRGB like every colour; they are simulated as entered and
    // decoded where they leave the simulation for the renderer.
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(8);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    sys.AddInitializer<particles::ColorInitializer>().color =
        particles::RangeColor::Constant(Float4{0.5f, 0.25f, 1.0f, 1.0f});
    sys.renderMode = particles::ParticleRenderMode::Light; // a light per particle, and its glow
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 2;

    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Glow");
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.effectAsset = res.Get();
    sceneObj.Update(0.016f);
    REQUIRE(c.instance.Get() != nullptr);

    foundation::render::ExtractedScene snapshot{DefaultAllocator()};
    manager->ExtractRenderData(snapshot);
    REQUIRE(snapshot.Lights().Size() == 2u);
    CHECK(snapshot.Lights()[0].color.x == doctest::Approx(SrgbToLinear(0.5f)));
    CHECK(snapshot.Lights()[0].color.y == doctest::Approx(SrgbToLinear(0.25f)));
    CHECK(snapshot.Lights()[0].color.z == doctest::Approx(1.0f));

    REQUIRE(snapshot.Items().Size() == 1u); // the billboard batch
    const auto* batch =
        static_cast<const particles::ParticleBillboardRenderData*>(snapshot.Items()[0]);
    REQUIRE(batch->count == 2u);
    CHECK(batch->instances[0].color.x == doctest::Approx(SrgbToLinear(0.5f)));
    CHECK(batch->instances[0].color.w == doctest::Approx(1.0f)); // alpha is not decoded

    // The helper the four upload points share.
    const Float4 l = ParticleColorToLinear(Float4{0.5f, 0.0f, 1.0f, 0.25f});
    CHECK(l.x == doctest::Approx(SrgbToLinear(0.5f)));
    CHECK(l.w == doctest::Approx(0.25f));
}

TEST_CASE("particles: a sorted alpha system's billboards come farthest first, frame after frame")
{
    // More particles than one insertion run, so the sort merges, and two frames, so the second
    // goes through the merge buffer the first one grew.
    particles::RegisterParticleEffectResource();
    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(200);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{5.0f, 5.0f};
    sys.blendMode = particles::ParticleBlendMode::Alpha;
    sys.sortParticles = true;
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 150;

    const scene::EntityHandle e = sceneObj.CreateEntity(u8"Smoke");
    particles::ParticleEffectComponent& c = manager->Add(e);
    c.effectAsset = res.Get();
    sceneObj.Update(0.016f);
    REQUIRE(c.instance.Get() != nullptr);
    particles::ParticleSystem* live = c.instance->Effect().GetSystem(0);
    REQUIRE(live->AliveCount() == 150);

    for (u32 frame = 0; frame < 2; ++frame)
    {
        // Spread them so their distances from the camera (at the origin, there being none) differ.
        u32 seed = 31u + frame;
        for (i32 i = 0; i < 150; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            (*live->Streams().Positions())[i] = Float3{static_cast<f32>(seed >> 24), 0.0f, static_cast<f32>(i % 7)};
        }
        foundation::render::ExtractedScene snapshot{DefaultAllocator()};
        manager->ExtractRenderData(snapshot);
        REQUIRE(snapshot.Items().Size() == 1u);
        const auto* batch =
            static_cast<const particles::ParticleBillboardRenderData*>(snapshot.Items()[0]);
        REQUIRE(batch->count == 150u);
        bool farthestFirst = true;
        for (u32 i = 1; i < batch->count; ++i)
            if (LengthSquared(batch->instances[i].position) > LengthSquared(batch->instances[i - 1].position))
                farthestFirst = false;
        CHECK(farthestFirst);
    }
}

TEST_CASE("particles: a one-shot keeps its transient entity until its last particle dies")
{
    particles::RegisterParticleEffectResource();

    scene::Scene sceneObj{DefaultAllocator()};
    auto* manager = sceneObj.AddSystem<particles::ParticleEffectComponentManager>();
    auto* transients = sceneObj.AddSystem<scene::TransientComponentManager>();
    const scene::EntityHandle root = sceneObj.CreateEntity(u8"Hit");
    const scene::EntityHandle sparks = sceneObj.CreateEntity(u8"Sparks");
    sceneObj.SetParent(sparks, root);
    (void)transients->Add(root);

    RefPtr<particles::ParticleEffectResource> res =
        MakeRef<particles::ParticleEffectResource>(DefaultAllocator());
    particles::ParticleSystem& sys = res->Effect().AddSystem(64);
    sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{0.5f, 0.5f};
    sys.emitter.mode = particles::EmissionMode::Burst;
    sys.emitter.burstCount = 8;
    sys.emitter.duration = 0.5f;
    sys.emitter.looping = false;
    manager->Add(sparks).effectAsset = res.Get();

    scene::IScenePlayback* playback = manager->AsPlayback();
    REQUIRE(playback != nullptr);
    CHECK(playback->IsPlaying(sparks)); // set to play, not attached yet

    sceneObj.Update(0.25f);
    CHECK(sceneObj.IsValid(root));
    sceneObj.Update(0.25f);
    CHECK(sceneObj.IsValid(root)); // the sparks still live
    for (i32 i = 0; i < 8 && sceneObj.IsValid(root); ++i)
    {
        sceneObj.Update(0.25f);
    }
    CHECK_FALSE(sceneObj.IsValid(root));

    const scene::EntityHandle held = sceneObj.CreateEntity(u8"Held");
    particles::ParticleEffectComponent& quiet = manager->Add(held);
    quiet.autoPlay = false;
    quiet.effectAsset = res.Get();
    CHECK_FALSE(playback->IsPlaying(held));
}

// A game fires the same burst many times: PlayAt plays it on an entity of the manager's pool,
// which goes back, inactive, once the burst has played out, and is used again for the next.
TEST_CASE("particles: PlayAt plays an effect on a pooled entity used again once it has played out")
{
    const StringView dir = u8"scratch_pfx_play_at";
    RemoveTree(dir);
    (void)CreateDirectory(dir);
    {
        foundation::vfs::NativeFileSystem mount(dir, foundation::core::DefaultAllocator());
        particles::RegisterParticleEffectResource();
        foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, BinarySerializerFactory(), u8".rasset");
        Guid sparkId;
        {
            particles::ParticleEffectResource spark;
            particles::ParticleSystem& sys = spark.Effect().AddSystem(16);
            sys.emitter.mode = particles::EmissionMode::Burst;
            sys.emitter.burstCount = 8;
            sys.emitter.burstCycles = 1;
            sys.emitter.duration = 0.5f;
            sys.emitter.looping = false;
            sys.AddInitializer<particles::LifetimeInitializer>().lifetime = particles::RangeFloat{0.5f, 0.5f};
            foundation::content::Instance* inst =
                db.RootGroup()->CreateInstance(u8"spark", particles::ParticleEffectResource::StaticType());
            REQUIRE(inst != nullptr);
            REQUIRE(inst->WriteObject(spark).IsOk());
            sparkId = inst->Id();
        }
        resource::ResourceManager resources(DefaultAllocator(), db);
        particles::ParticleEffectFactory factory;
        resources.AddFactory(&factory);

        scene::Scene level{DefaultAllocator()};
        auto* manager = level.AddSystem<particles::ParticleEffectComponentManager>();

        const scene::EntityHandle first = manager->PlayAt(resources, StringView(u8"spark"), Float3{1.0f, 2.0f, 3.0f});
        REQUIRE(first.IsAssigned());
        const scene::EntityHandle second = manager->PlayAt(resources, sparkId, Float3{0.0f, 0.0f, 0.0f});
        REQUIRE(second.IsAssigned());
        CHECK(second != first);
        level.Update(0.1f);
        CHECK(level.GetWorldPosition(first).y == doctest::Approx(2.0f));
        CHECK(manager->IsPlaying(first));
        CHECK(manager->PooledIdleCount(sparkId) == 0u);

        for (int i = 0; i < 8; ++i)
            level.Update(0.25f);
        CHECK(manager->PooledIdleCount(sparkId) == 2u);
        CHECK_FALSE(level.IsActive(first));

        const scene::EntityHandle third = manager->PlayAt(resources, sparkId, Float3{0.0f, 5.0f, 0.0f});
        CHECK((third == first || third == second));
        CHECK(level.IsActive(third));
        CHECK(manager->PooledIdleCount(sparkId) == 1u);
        level.Update(0.1f);
        CHECK(level.GetWorldPosition(third).y == doctest::Approx(5.0f));
        CHECK(manager->IsPlaying(third));

        CHECK_FALSE(manager->PlayAt(resources, StringView(u8"missing"), Float3{}).IsAssigned());
    }
    RemoveTree(dir);
}

TEST_CASE("particles: a particle track starts its part's effect as a section begins and stops it as it ends")
{
    particles::RegisterParticleEffectResource();
    particles::RegisterParticleComponentReflection(); // the track kind with it
    scene::Scene level{DefaultAllocator()};
    auto* manager = level.AddSystem<particles::ParticleEffectComponentManager>();
    const scene::EntityHandle chimney = level.CreateEntity(u8"Chimney");
    particles::ParticleEffectComponent& c = manager->Add(chimney);
    c.autoPlay = false;
    RefPtr<particles::ParticleEffectResource> smoke = SteadyEffect();
    c.effectAsset = smoke.Get();
    level.Update(0.1f);
    REQUIRE(c.instance.Get() != nullptr);
    CHECK(Alive(c) == 0);

    foundation::sequence::Sequence sequence;
    sequence.bindings.PushBack(foundation::sequence::SequenceBinding{String(u8"Chimney")});
    RefPtr<particles::ParticleSequenceTrack> track = MakeRef<particles::ParticleSequenceTrack>(DefaultAllocator());
    track->binding = 0;
    CHECK(track->AddSection(0.5f) == 0);
    sequence.tracks.PushBack(track);
    sequence.duration = 3.0f;

    foundation::sequence::SequencePlay play(DefaultAllocator(), level, sequence);
    REQUIRE(play.Bind(u8"Chimney", chimney));
    play.Play();
    play.Advance(0.25f);
    level.Update(0.1f);
    CHECK(Alive(*manager->Get(chimney)) == 0);

    play.Advance(0.5f);
    level.Update(0.1f);
    CHECK(Alive(*manager->Get(chimney)) > 0);

    // Past the section's end it stops emitting; what is alive finishes out.
    play.Advance(1.0f);
    level.Update(0.1f);
    const i32 left = Alive(*manager->Get(chimney));
    level.Update(0.1f);
    level.Update(0.1f);
    CHECK(Alive(*manager->Get(chimney)) == left);
    CHECK(left > 0);
}
