// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// angelscript.pipeline tests: the AngelScript cook. A compile-check in a
// cooker-owned AngelScript VM (resolved by language), the shared handler scan, the starter
// template, and the [metadata] property harvest (typed member field and `[default, "desc"]`).

#include <doctest/doctest.h>

#include <cstring>

#include "Core/Prelude.h"

import foundation.core;
import foundation.script;
import foundation.script.resource;
import angelscript.foundation; // CreateScriptManager and AngelScriptBytecodeVersion (player path)
import foundation.script.facades;      // RegisterScriptFacadeReflection (match the cook's surface)
import script.pipeline;
import angelscript.pipeline;
import engine.composition;            // RegisterAllScriptFacades (the complete engine facade surface)
import engine.physics;                // RegisterPhysicsScriptFacade (the physics plugin's surface)
import engine.audio;                  // RegisterAudioScriptFacade (the audio plugin's surface)

using namespace foundation::core;
using namespace pipeline;
using namespace foundation::script;

namespace
{
    [[nodiscard]] IScriptLanguageCook* AngelScriptCook()
    {
        angelscript::RegisterAngelScriptScriptCook(); // registers the AS backend and cook (idempotent)
        return ScriptLanguageCookRegistry::Get().FindByLanguage(u8"angelscript");
    }
}

TEST_CASE("as.cook: registered + resolvable by language; supplies a starter template")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    CHECK_FALSE(cook->NewAssetTemplate(foundation::script::BehaviorKind::Entity, {}).IsEmpty());
}

TEST_CASE("as.cook: the scene and run behavior starters cook to a class named after the asset, of their kind")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    const String behavior = cook->NewAssetTemplate(foundation::script::BehaviorKind::Entity, {});
    const String level = cook->NewAssetTemplate(foundation::script::BehaviorKind::Scene, u8"Arena");
    const String game = cook->NewAssetTemplate(foundation::script::BehaviorKind::Run, u8"Heist");
    CHECK_FALSE(level.IsEmpty());
    CHECK_FALSE(game.IsEmpty());
    CHECK(level != behavior);
    CHECK(game != behavior);
    CHECK(level != game);

    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        REQUIRE(cook->Cook(level, u8"Arena.as", sink, out));
        CHECK(out.className == u8"Arena");
        CHECK(out.kind == BehaviorKind::Scene);
    }
    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        REQUIRE(cook->Cook(game, u8"Heist.as", sink, out));
        CHECK(out.className == u8"Heist");
        CHECK(out.kind == BehaviorKind::Run);
    }
}

TEST_CASE("as.cook: an AngelScript behavior compile-checks, scans its on<Upper>(...) "
          "handlers, and a field WITHOUT metadata is NOT a property")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    CookScriptErrorSink sink;
    BehaviorClassSource out;
    const bool ok = cook->Cook(u8"class Bouncer : EntityBehavior\n"
                               u8"{\n"
                               u8"    private Entity self;\n"
                               u8"    Bouncer(Entity e) { self = e; }\n"
                               u8"    void onStart() {}\n"
                               u8"    void onUpdate(double dt) {}\n"
                               u8"    void onHeal(double amount) {}\n"
                               u8"}\n",
                               u8"bouncer.as", sink, out);
    REQUIRE(ok);
    CHECK(out.language == u8"angelscript");
    CHECK(out.className == u8"Bouncer");
    auto scanned = [&out](StringView name)
    {
        for (const String& h : out.handlers)
        {
            if (h.AsView() == name)
            {
                return true;
            }
        }
        return false;
    };
    CHECK(scanned(u8"onStart"));
    CHECK(scanned(u8"onUpdate"));
    CHECK(scanned(u8"onHeal"));
    CHECK(out.handlers.Size() == 3u);
    CHECK(out.properties.IsEmpty()); // no metadata anywhere, so no inspector properties
}

namespace
{
    // Finds a harvested property by name (order-independent assertions).
    [[nodiscard]] const BehaviorProperty* FindProp(const BehaviorClassSource& out, StringView name)
    {
        for (const BehaviorProperty& p : out.properties)
        {
            if (p.name.AsView() == name)
            {
                return &p;
            }
        }
        return nullptr;
    }
    bool Near(f64 a, f64 b) { return (a < b ? b - a : a - b) < 1e-5; }
}

TEST_CASE("as.cook: harvests [metadata] member fields of every supported type into "
          "BehaviorProperty (name, type, default, description, asset type)")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    CookScriptErrorSink sink;
    BehaviorClassSource out;
    const bool ok = cook->Cook(u8"class Kitchen : EntityBehavior\n"
                               u8"{\n"
                               u8"    [4.0, \"units per second\"] float   speed;\n"
                               u8"    [7, \"hit points\"]         int     hp;\n"
                               u8"    [true]                     bool    active;\n"
                               u8"    [\"hello\", \"greeting\"]     string  greeting;\n"
                               u8"    [(1, 0.5, 0.25, 1), \"tint\"] Color  tint;\n"
                               u8"    [(0, 1, 0)]                Float3 dir;\n"
                               u8"    [null, \"the target\"]       Entity target;\n"
                               u8"    [\"asset:AudioClip\", \"sfx\"] Guid   clip;\n"
                               u8"    float                      noMeta;\n"
                               u8"    void onUpdate(double dt) {}\n"
                               u8"}\n",
                               u8"kitchen.as", sink, out);
    REQUIRE(ok);
    CHECK(out.className == u8"Kitchen");
    CHECK(out.properties.Size() == 8u); // noMeta is not a property
    CHECK(FindProp(out, u8"noMeta") == nullptr);

    const BehaviorProperty* speed = FindProp(out, u8"speed");
    REQUIRE(speed != nullptr);
    CHECK(speed->type == BehaviorPropertyType::Float);
    CHECK(speed->hash == BehaviorPropertyNameHash(u8"speed"));
    CHECK(Near(speed->defaultValue.number, 4.0));
    CHECK(speed->description == u8"units per second");

    const BehaviorProperty* hp = FindProp(out, u8"hp");
    REQUIRE(hp != nullptr);
    CHECK(hp->type == BehaviorPropertyType::Int);
    CHECK(Near(hp->defaultValue.number, 7.0));
    CHECK(hp->description == u8"hit points");

    const BehaviorProperty* active = FindProp(out, u8"active");
    REQUIRE(active != nullptr);
    CHECK(active->type == BehaviorPropertyType::Bool);
    CHECK(active->defaultValue.boolean == true);
    CHECK(active->description.IsEmpty());

    const BehaviorProperty* greeting = FindProp(out, u8"greeting");
    REQUIRE(greeting != nullptr);
    CHECK(greeting->type == BehaviorPropertyType::String);
    CHECK(greeting->defaultValue.text == u8"hello");
    CHECK(greeting->description == u8"greeting");

    const BehaviorProperty* tint = FindProp(out, u8"tint");
    REQUIRE(tint != nullptr);
    CHECK(tint->type == BehaviorPropertyType::Color);
    CHECK(Near(tint->defaultValue.color.r, 1.0));
    CHECK(Near(tint->defaultValue.color.g, 0.5));
    CHECK(Near(tint->defaultValue.color.b, 0.25));
    CHECK(Near(tint->defaultValue.color.a, 1.0));
    CHECK(tint->description == u8"tint");

    const BehaviorProperty* dir = FindProp(out, u8"dir");
    REQUIRE(dir != nullptr);
    CHECK(dir->type == BehaviorPropertyType::Vec3);
    CHECK(Near(dir->defaultValue.vector.x, 0.0));
    CHECK(Near(dir->defaultValue.vector.y, 1.0));
    CHECK(Near(dir->defaultValue.vector.z, 0.0));

    const BehaviorProperty* target = FindProp(out, u8"target");
    REQUIRE(target != nullptr);
    CHECK(target->type == BehaviorPropertyType::Entity);
    CHECK(target->defaultValue.guid.IsNil()); // null default
    CHECK(target->description == u8"the target");

    const BehaviorProperty* clip = FindProp(out, u8"clip");
    REQUIRE(clip != nullptr);
    CHECK(clip->type == BehaviorPropertyType::Asset);
    CHECK(clip->assetType == u8"AudioClip");
    CHECK(clip->description == u8"sfx");
}

TEST_CASE("as.cook: a metadata'd field of an unsupported type FAILS the cook")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    CookScriptErrorSink sink;
    BehaviorClassSource out;
    // A Guid without the asset:<TypeName> tag is not a resolvable property type.
    CHECK_FALSE(cook->Cook(u8"class Bad : EntityBehavior { [42] Guid mystery; void onUpdate(double dt) {} }\n",
                           u8"bad.as", sink, out));
    // The reason reaches the sink, so script_validate (and the asset cook) can say why.
    REQUIRE(sink.errors.Size() == 1u);
    CHECK(sink.errors[0].message.AsView().ContainsIgnoreCase(u8"'mystery' has unsupported type"));
}

TEST_CASE("as.cook: a `replicated` word marks a property; a stray word or a replicated reference fails")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        REQUIRE(cook->Cook(u8"class Guest : EntityBehavior {\n"
                           u8"  [0, \"What the guest is doing\", replicated] int activity;\n"
                           u8"  [1.5, replicated] float pace;\n"
                           u8"  [true, \"Local only\"] bool chatty;\n"
                           u8"  void onUpdate(double dt) {} }\n",
                           u8"Guest.as", sink, out));
        REQUIRE(out.properties.Size() == 3u);
        for (const BehaviorProperty& p : out.properties)
        {
            if (p.name == u8"activity")
            {
                CHECK(p.replicated);
                CHECK(p.description == u8"What the guest is doing");
            }
            else if (p.name == u8"pace")
            {
                CHECK(p.replicated);
                CHECK(p.defaultValue.number == doctest::Approx(1.5));
            }
            else
            {
                CHECK_FALSE(p.replicated);
            }
        }
    }
    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        CHECK_FALSE(cook->Cook(u8"class Guest : EntityBehavior { [0, replicate] int activity; void onUpdate(double dt) {} }\n",
                               u8"Guest.as", sink, out));
        REQUIRE(sink.errors.Size() == 1u);
        CHECK(sink.errors[0].message.AsView().ContainsIgnoreCase(u8"unknown word 'replicate'"));
    }
    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        CHECK_FALSE(cook->Cook(u8"class Guest : EntityBehavior { [null, replicated] Entity partner; void onUpdate(double dt) {} }\n",
                               u8"Guest.as", sink, out));
        REQUIRE(sink.errors.Size() == 1u);
        CHECK(sink.errors[0].message.AsView().ContainsIgnoreCase(u8"cannot be replicated"));
    }
}

// A plain type (Guid, Color, Entity) is a value in script: its property is a value member. One still
// declared as a handle is a script written before the change, and the error says so.
TEST_CASE("as.cook: a plain property is a value member; one declared as a handle fails, naming the change")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        CHECK(cook->Cook(u8"class Good : EntityBehavior { [\"asset:Mesh\"] Guid mesh; [(1,1,1,1)] Color tint; [null] Entity target;\n"
                         u8"  void onUpdate(double dt){} }\n",
                         u8"good.as", sink, out));
        CHECK(out.properties.Size() == 3u);
    }
    CookScriptErrorSink sink;
    BehaviorClassSource out;
    CHECK_FALSE(cook->Cook(u8"class Old : EntityBehavior { [(1,1,1,1)] Color@ tint; void onUpdate(double dt){} }\n",
                           u8"old.as", sink, out));
    REQUIRE_FALSE(sink.errors.IsEmpty());
    CHECK(sink.errors[0].message.AsView().ContainsIgnoreCase(u8"not 'Color@ tint'"));
}

TEST_CASE("as.cook: the starter template itself compiles clean")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    CookScriptErrorSink sink;
    BehaviorClassSource out;
    CHECK(cook->Cook(cook->NewAssetTemplate(foundation::script::BehaviorKind::Entity, {}), u8"NewBehavior.as", sink, out));
    CHECK(out.className == u8"NewBehavior");
    CHECK(out.kind == BehaviorKind::Entity);
}

TEST_CASE("as.cook: a compile error FAILS the cook (the last good record is untouched)")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    CookScriptErrorSink sink;
    BehaviorClassSource out;
    CHECK_FALSE(cook->Cook(u8"class Broken { void foo( }\n", u8"broken.as", sink, out));
}

TEST_CASE("as.cook: the New-Asset starter template compiles clean (its example calls resolve)")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    CookScriptErrorSink sink;
    BehaviorClassSource out;
    const bool ok = cook->Cook(cook->NewAssetTemplate(foundation::script::BehaviorKind::Entity, {}), u8"NewBehavior.as", sink, out);
    REQUIRE(ok); // the starter has to compile: it teaches the API by example
    CHECK(out.className == u8"NewBehavior");
}

TEST_CASE("as.cook: the cook stores loadable bytecode in the pack (the player path)")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    // A module-level function so the reloaded module is callable without instantiating a class.
    CookScriptErrorSink sink;
    BehaviorClassSource out;
    REQUIRE(cook->Cook(u8"double twice(double v) { return v * 2.0; }\n", u8"Twice.as", sink, out));
    REQUIRE_FALSE(out.bytecode.IsEmpty());
    CHECK_FALSE(out.source.IsEmpty());

    // Player path: a fresh AngelScript VM (the same reflected registration, the shared registry)
    // reconstructs the blob from the stored bytes and LoadByteCodes it, no recompile.
    RefPtr<IScriptManager> manager = angelscript::CreateScriptManager(DefaultAllocator());
    RegisterCoreTypes();
    RegisterScriptFacadeReflection();
    RegisterReflectedTypes(*manager);
    RefPtr<IScriptBlob> blob = manager->CreateBlob();
    REQUIRE(blob.Get() != nullptr);
    {
        MemoryStream stream;
        (void)stream.Write(out.bytecode.Data(), out.bytecode.Size());
        (void)stream.Seek(0, SeekOrigin::Begin);
        BinarySerializer reader(stream, SerializeMode::Read);
        blob->Serialize(reader);
    }
    RefPtr<IScriptContext> scriptContext = manager->CreateContext();
    REQUIRE(scriptContext->LoadBlob(*blob).IsOk());
    Variant args[] = {Variant::From<f64>(21.0)};
    CHECK(scriptContext->Call(u8"twice", Span<Variant>{args, 1}).Value().Get<f64>() ==
          doctest::Approx(42.0));
}

// The cook compiles a script against whatever sits in the global type registry
// (RegisterReflectedTypes copies it into the cook's fresh compile manager). The cook's own
// registration installs only the foundation facades (Log, Time, Entity, Scene), so a script that
// calls an engine-level facade (run::, gui::, physics::, ...) fails to cook with "No matching
// symbol" unless the host has completed the registry. The cooking tools do that by calling
// engine::RegisterAllScriptFacades() once at startup, before any cook runs (metadata only, no
// device, GPU or world, idempotent). This test repeats that startup step: with the full surface
// registered, a Game class driving run:: and gui:: cooks clean.
TEST_CASE("as.cook: with the full engine surface registered, a Game using run:: / gui:: cooks clean")
{
    engine::RegisterAllScriptFacades(); // the tools' one-time startup registration
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    CookScriptErrorSink sink;
    BehaviorClassSource out;
    const bool ok = cook->Cook(u8"class Game : RunBehavior\n"
                               u8"{\n"
                               u8"    void onStart()\n"
                               u8"    {\n"
                               u8"        run::loadScene(Guid(1, 2));\n"
                               u8"        Node@ root = gui::root();\n"
                               u8"    }\n"
                               u8"    void onUpdate(float dt) {}\n"
                               u8"    void onStop() {}\n"
                               u8"}\n",
                               u8"Game.as", sink, out);
    REQUIRE(ok); // an engine-level facade resolves only because the global registry is complete
    CHECK(out.className == u8"Game");
}

// The PaperKid driving-slice behaviors (Sources/Bike.as, Sources/FollowCamera.as) cook against the
// full engine surface: Bike drives a CharacterComponent from the Input axis and the reflected
// Quaternion/Math ops; FollowCamera targets another entity through an [null] Entity picker property
// and aims with atan2/asin. Kept faithful to the sample scripts so a facade/spelling regression that
// would break the game at live-validation is caught here at build time.
TEST_CASE("as.cook: the PaperKid Bike behavior cooks with tunable properties")
{
    engine::RegisterAllScriptFacades();
    engine::physics::RegisterPhysicsScriptFacade(); // CharacterComponent: the physics plugin's, as PaperKid enables it
    engine::audio::RegisterAudioScriptFacade();     // Audio: the audio plugin's, as PaperKid enables it
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    CookScriptErrorSink sink;
    BehaviorClassSource out;
    const bool ok = cook->Cook(
        u8"class Bike : EntityBehavior\n"
        u8"{\n"
        u8"    private Entity self;\n"
        u8"    [9.0, \"Top forward speed (m/s)\"]           float maxSpeed;\n"
        u8"    [3.5, \"Top reverse speed (m/s)\"]           float reverseSpeed;\n"
        u8"    [14.0, \"Throttle ramp (m/s^2)\"]            float acceleration;\n"
        u8"    [22.0, \"Active brake / reverse ramp (m/s^2)\"] float braking;\n"
        u8"    [8.0, \"Roll-down when coasting (m/s^2)\"]   float coastDeceleration;\n"
        u8"    [130.0, \"Yaw rate at full speed (deg/s)\"]  float turnSpeedDegrees;\n"
        u8"    [0.25, \"Steering authority floor (0..1)\"]  float minSteerFraction;\n"
        u8"    private float m_heading = 0.0f;\n"
        u8"    private float m_speed = 0.0f;\n"
        u8"    Bike(Entity entity) { self = entity; }\n"
        u8"    void onUpdate(double dt)\n"
        u8"    {\n"
        u8"        float d = float(dt);\n"
        u8"        if (d <= 0.0f) { return; }\n"
        u8"        float throttle = Input::valueY(\"Move\");\n"
        u8"        float steer = Input::valueX(\"Move\");\n"
        u8"        if (throttle > 0.0f) { m_speed += throttle * acceleration * d; }\n"
        u8"        if (m_speed > maxSpeed) { m_speed = maxSpeed; }\n"
        u8"        if (m_speed < -reverseSpeed) { m_speed = -reverseSpeed; }\n"
        u8"        float speedFraction = Math::Abs(m_speed) / maxSpeed;\n"
        u8"        if (speedFraction < minSteerFraction) { speedFraction = minSteerFraction; }\n"
        u8"        m_heading += steer * Math::DegreesToRadians(turnSpeedDegrees) * speedFraction * d;\n"
        u8"        Quaternion facing = Quaternion::FromAxisAngle(Float3(0.0f, 1.0f, 0.0f), m_heading);\n"
        u8"        Float3 forward = Quaternion::RotateVector(facing, Float3(0.0f, 0.0f, 1.0f));\n"
        u8"        CharacterComponent::of(self).move(forward.x * m_speed, forward.z * m_speed);\n"
        u8"        self.setRotationEuler(0.0f, Math::RadiansToDegrees(m_heading), 0.0f);\n"
        u8"    }\n"
        u8"}\n",
        u8"Bike.as", sink, out);
    REQUIRE(ok);
    CHECK(out.className == u8"Bike");
    CHECK(out.properties.Size() == 7u); // self/m_heading/m_speed carry no metadata

    const BehaviorProperty* maxSpeed = FindProp(out, u8"maxSpeed");
    REQUIRE(maxSpeed != nullptr);
    CHECK(maxSpeed->type == BehaviorPropertyType::Float);
    CHECK(Near(maxSpeed->defaultValue.number, 9.0));
    CHECK(FindProp(out, u8"turnSpeedDegrees") != nullptr);
    CHECK(FindProp(out, u8"m_heading") == nullptr);
}

TEST_CASE("as.cook: the PaperKid FollowCamera behavior cooks with an Entity target picker")
{
    engine::RegisterAllScriptFacades();
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);

    CookScriptErrorSink sink;
    BehaviorClassSource out;
    const bool ok = cook->Cook(
        u8"class FollowCamera : EntityBehavior\n"
        u8"{\n"
        u8"    private Entity self;\n"
        u8"    [null, \"The entity to follow (the bike)\"] Entity target;\n"
        u8"    [7.0, \"Distance behind the target (m)\"]   float distance;\n"
        u8"    [3.5, \"Height above the target (m)\"]      float height;\n"
        u8"    [1.0, \"Aim this far above the target (m)\"] float lookHeight;\n"
        u8"    [4.0, \"Position spring rate\"]             float positionSmoothing;\n"
        u8"    FollowCamera(Entity entity) { self = entity; }\n"
        u8"    void onUpdate(double dt)\n"
        u8"    {\n"
        u8"        float d = float(dt);\n"
        u8"        if (d <= 0.0f || !target.isValid()) { return; }\n"
        u8"        Float3 targetPos = target.worldPosition();\n"
        u8"        Float3 camPos = self.position();\n"
        u8"        Float3 desired = Float3(targetPos.x, targetPos.y + height, targetPos.z - distance);\n"
        u8"        Float3 newPos = Float3::Lerp(camPos, desired, positionSmoothing * d);\n"
        u8"        self.setPosition(newPos.x, newPos.y, newPos.z);\n"
        u8"        Float3 dir = Float3::Sub(Float3(targetPos.x, targetPos.y + lookHeight, targetPos.z), newPos);\n"
        u8"        float len = Float3::Length(dir);\n"
        u8"        if (len < 0.0001f) { return; }\n"
        u8"        float yaw = Math::RadiansToDegrees(Math::Atan2(dir.x, dir.z));\n"
        u8"        float pitch = Math::RadiansToDegrees(-Math::Asin(dir.y / len));\n"
        u8"        self.setRotationEuler(pitch, yaw, 0.0f);\n"
        u8"    }\n"
        u8"}\n",
        u8"FollowCamera.as", sink, out);
    REQUIRE(ok);
    CHECK(out.className == u8"FollowCamera");
    CHECK(out.properties.Size() == 5u);

    const BehaviorProperty* target = FindProp(out, u8"target");
    REQUIRE(target != nullptr);
    CHECK(target->type == BehaviorPropertyType::Entity);
    CHECK(target->defaultValue.guid.IsNil());
    CHECK(FindProp(out, u8"positionSmoothing") != nullptr);
}

TEST_CASE("as.cook: the fingerprint carries the AngelScript library version and the binding's")
{
    // Bytecode cooked before plain types became values loaded and failed ("The bytecode is
    // invalid"): the fingerprint followed the library alone, so nothing recooked it.
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    CHECK(angelscript::AngelScriptBytecodeVersion() != 0u);
    CHECK(angelscript::AngelScriptBindingVersion() != 0u);
    CHECK(cook->CookVersion() == angelscript::AngelScriptBytecodeVersion() +
                                     angelscript::AngelScriptBindingVersion());
    CHECK(ScriptLanguageCookRegistry::Get().CombinedCookVersion() >=
          angelscript::AngelScriptBytecodeVersion());
}

namespace
{
    // The id of the registered type scripts call by `scriptName` (the run facade: `run`).
    [[nodiscard]] TypeId ScriptTypeIdNamed(const char* scriptName)
    {
        for (const TypeInfo* type : GlobalTypeRegistry().All())
        {
            if (std::strcmp(ScriptTypeName(*type), scriptName) == 0)
            {
                return type->id;
            }
        }
        return 0;
    }

    // Cooked bytecode into a manager registered with every type but `hidden`, as a player on a
    // platform without a plugin registers its surface.
    [[nodiscard]] Status LoadCookedWithout(const BehaviorClassSource& cooked, Span<const TypeId> hidden)
    {
        RefPtr<IScriptManager> manager = angelscript::CreateScriptManager(DefaultAllocator());
        RegisterCoreTypes();
        RegisterScriptFacadeReflection();
        RegisterReflectedTypes(*manager, GlobalTypeRegistry(), hidden);
        RefPtr<IScriptBlob> blob = manager->CreateBlob();
        if (blob.Get() == nullptr)
        {
            return Status{ErrorCode::Internal};
        }
        MemoryStream stream;
        (void)stream.Write(cooked.bytecode.Data(), cooked.bytecode.Size());
        (void)stream.Seek(0, SeekOrigin::Begin);
        BinarySerializer reader(stream, SerializeMode::Read);
        blob->Serialize(reader);
        RefPtr<IScriptContext> scriptContext = manager->CreateContext();
        return scriptContext->LoadBlob(*blob);
    }

    constexpr const char8_t* kUsesRun = u8"class Game : RunBehavior\n"
                                        u8"{\n"
                                        u8"    void onStart() { run::loadScene(Guid(1, 2)); }\n"
                                        u8"    void onUpdate(float dt) {}\n"
                                        u8"    void onStop() {}\n"
                                        u8"}\n";
}

// A check against a surface without some types (a platform without the plugin that registers
// them) fails a script that uses one and passes one that does not; the full surface passes both.
TEST_CASE("as.cook: a check without a type fails the script that uses it, and only that one")
{
    engine::RegisterAllScriptFacades();
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    const TypeId run = ScriptTypeIdNamed("run");
    REQUIRE(run != 0);
    const TypeId hidden[] = {run};

    String className;
    CookScriptErrorSink full;
    CHECK(cook->Check(kUsesRun, u8"Game.as", full, className, Span<const TypeId>{}));
    CookScriptErrorSink without;
    CHECK_FALSE(cook->Check(kUsesRun, u8"Game.as", without, className, Span<const TypeId>(hidden, 1)));
    CHECK_FALSE(without.errors.IsEmpty());
    CookScriptErrorSink unrelated;
    CHECK(cook->Check(u8"double twice(double v) { return v * 2.0; }\n", u8"Twice.as", unrelated, className,
                      Span<const TypeId>(hidden, 1)));
}

// Bytecode cooked against the full surface loads where a type it does not use is absent, so the
// host's cook serves a platform without a plugin the script does not call; one that calls it does
// not load there.
TEST_CASE("as.cook: host-cooked bytecode loads without a type it does not use, and not without one it does")
{
    engine::RegisterAllScriptFacades();
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    const TypeId run = ScriptTypeIdNamed("run");
    REQUIRE(run != 0);
    const TypeId hidden[] = {run};

    CookScriptErrorSink sink;
    BehaviorClassSource unrelated;
    REQUIRE(cook->Cook(u8"double twice(double v) { return v * 2.0; }\n", u8"Twice.as", sink, unrelated));
    CHECK(LoadCookedWithout(unrelated, Span<const TypeId>(hidden, 1)).IsOk());

    BehaviorClassSource usesRun;
    REQUIRE(cook->Cook(kUsesRun, u8"Game.as", sink, usesRun));
    CHECK(LoadCookedWithout(usesRun, Span<const TypeId>{}).IsOk());
    CHECK_FALSE(LoadCookedWithout(usesRun, Span<const TypeId>(hidden, 1)).IsOk());
}

TEST_CASE("as.cook: checks share one manager, each script in a module of its own")
{
    // Every check registered the engine's whole API into a new manager: about half a second, for a
    // compile of a few milliseconds.
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    String className;
    CookScriptErrorSink first;
    REQUIRE(cook->Check(u8"class Alpha { int x; }\n", u8"Alpha.as", first, className, Span<const TypeId>{}));
    const u32 builds = cook->CheckManagerBuildCount();
    CHECK(builds >= 1u);

    // The next checks make no manager, and see nothing of the scripts checked before them.
    CookScriptErrorSink second;
    CHECK_FALSE(cook->Check(u8"class Beta { Alpha@ a; }\n", u8"Beta.as", second, className, Span<const TypeId>{}));
    CHECK_FALSE(second.errors.IsEmpty());
    CookScriptErrorSink third;
    CHECK(cook->Check(u8"class Alpha { float y; }\n", u8"Alpha.as", third, className, Span<const TypeId>{}));
    CHECK(third.errors.IsEmpty());
    CHECK(cook->CheckManagerBuildCount() == builds);
}

TEST_CASE("as.cook: a compiler warning is reported as a warning, and the check still passes")
{
    // The compiler's warnings were dropped: only its errors reached the problems list.
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    const char8_t* hiding = u8"class Shade { int f() { int a = 1; { int a = 2; return a; } } }\n";
    String className;
    CookScriptErrorSink sink;
    CHECK(cook->Check(hiding, u8"Shade.as", sink, className, Span<const TypeId>{}));
    REQUIRE(sink.errors.Size() == 1u);
    CHECK(sink.errors[0].kind == ScriptErrorKind::Warning);
    CHECK(sink.errors[0].line == 1);
}

TEST_CASE("as.cook: a class records the kind it derives from; one deriving from none records None")
{
    IScriptLanguageCook* cook = AngelScriptCook();
    REQUIRE(cook != nullptr);
    struct Case
    {
        const char8_t* source;
        const char8_t* asset;
        BehaviorKind kind;
    };
    const Case cases[] = {
        {u8"class Game : RunBehavior { void onStart() {} }", u8"Game.as", BehaviorKind::Run},
        {u8"class Arena : SceneBehavior { void onUpdate(float dt) {} }", u8"Arena.as", BehaviorKind::Scene},
        {u8"interface Hurtable { void hurt(); }\n"
         u8"class Mover : EntityBehavior, Hurtable { void hurt() {} void onUpdate(float dt) {} }",
         u8"Mover.as", BehaviorKind::Entity},
        {u8"class Helper { int twice(int x) { return x * 2; } }", u8"Helper.as", BehaviorKind::None},
    };
    for (const Case& c : cases)
    {
        CookScriptErrorSink sink;
        BehaviorClassSource out;
        REQUIRE(cook->Cook(StringView(c.source), StringView(c.asset), sink, out));
        CHECK(out.kind == c.kind);
    }
}
