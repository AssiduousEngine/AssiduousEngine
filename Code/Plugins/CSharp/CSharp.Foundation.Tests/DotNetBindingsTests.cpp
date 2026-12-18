// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The generated C# bindings: what the generator writes for the engine's value types, and the probe
// (built with them) calling Float3's reflected methods through the bridge on CoreCLR.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"
#include <cstdio>
#include <string>

import foundation.core;
import csharp.foundation;
import foundation.script.facades; // Random, which the probe calls

using namespace foundation::core;
using namespace csharp;

namespace
{
    String ProbePath(StringView file) { return PathJoin(StringView(reinterpret_cast<const utf8char*>(PROBE_DIR)), file); }
}

TEST_CASE("dotnet bindings: value types are found and written with their measured layout and methods")
{
    RegisterCoreTypes();
    const Array<const TypeInfo*> types = BindableValueTypes();
    bool hasFloat3 = false;
    for (const TypeInfo* type : types)
        hasFloat3 = hasFloat3 || type->id == TypeOf<Float3>().id;
    REQUIRE(hasFloat3);
    const String source = GenerateCSharpBindings(Span<const TypeInfo* const>{types.Data(), types.Size()});
    CHECK(source.AsView().Contains(u8"[StructLayout(LayoutKind.Explicit, Size = 12)]\npublic unsafe partial struct Float3"));
    CHECK(source.AsView().Contains(u8"[FieldOffset(4)] public float y;"));
    CHECK(source.AsView().Contains(u8"public static float Dot("));
    CHECK(source.AsView().Contains(u8"public static Float3 Cross(Float3 a, Float3 b)"));
    CHECK(source.AsView().Contains(u8"if (Float3.EngineType != 0 && sizeof(Float3) != Bridge.TypeSize(Float3.EngineType)) return \"Float3 size\";"));
}

TEST_CASE("dotnet bindings: C# calls Float3's reflected methods through the generated bindings")
{
    RegisterCoreTypes();
    foundation::script::RegisterScriptFacadeReflection();
    DotNetHost host;
    const Status started = host.Start(ProbePath(u8"Probe.runtimeconfig.json").AsView());
    INFO(std::string(reinterpret_cast<const char*>(host.Failure().Data()), host.Failure().Size()));
    REQUIRE(started.IsOk());
    auto* run = reinterpret_cast<int (*)(const DotNetEngineFunctions*)>(
        host.EntryPoint(ProbePath(u8"Probe.dll").AsView(), u8"Probe.UsesBindings, Probe", u8"Run"));
    INFO(std::string(reinterpret_cast<const char*>(host.Failure().Data()), host.Failure().Size()));
    REQUIRE(run != nullptr);
    // 32000 for Dot (32), then Cross (-3, 6, -3) as 700 + 60 + 7. -1: the table's layout refused;
    // -2: a struct's layout differs; -3: a call failed; -6 to -8: a list of text, of numbers or none
    // did not come back as it went.
    const int got = run(&EngineFunctions(DefaultAllocator()));
    u64 length = 0;
    const utf8char* why = EngineFunctions(DefaultAllocator()).lastError(&length);
    INFO(std::string(reinterpret_cast<const char*>(why), static_cast<usize>(length)));
    CHECK(got == 32767);
}

// An engine value type held whole (no fields of its own in C#, CurveKey here) is written with
// fields that cover its bytes, so every compiler copies them: one with only a declared size lost an
// Entity's bytes in the web's ahead-of-time build.
TEST_CASE("dotnet bindings: an opaque value type has fields covering its bytes")
{
    RegisterCoreTypes();
    const Array<const TypeInfo*> types = GlobalTypeRegistry().All();
    const String source = GenerateCSharpBindings(Span<const TypeInfo* const>{types.Data(), types.Size()});
    const StringView key = u8"[StructLayout(LayoutKind.Sequential, Size = 20)]\npublic unsafe partial struct CurveKey\n{\n";
    const usize at = source.AsView().Find(key);
    REQUIRE(at != StringView::kNotFound);
    const StringView body = source.AsView().SubStr(at + key.Size(), 300);
    CHECK(body.Contains(u8"\n    uint m_held0;\n    uint m_held1;\n    uint m_held2;\n    uint m_held3;\n    uint m_held4;\n"));
}

// Every pure function C#'s bindings compute in C# (ValueMath) gives what the engine's gives, on the
// same inputs; and every method marked pure has an entry here, so a new one is not left unchecked.
// The order is the probe's (Probe.cs, PureValues).
TEST_CASE("dotnet bindings: the pure functions C# computes itself match the engine's")
{
    RegisterCoreTypes();
    usize pureMethods = 0;
    for (const TypeInfo* type : GlobalTypeRegistry().All())
        for (u32 m = 0; m < type->methodCount; ++m)
            pureMethods += type->methods[m].pure ? 1u : 0u;

    Array<f32> expected;
    usize entries = 0;
    const auto put = [&expected](f32 value) { expected.PushBack(value); };
    const auto v2 = [&put](Float2 v) { put(v.x); put(v.y); };
    const auto v3 = [&put](Float3 v) { put(v.x); put(v.y); put(v.z); };
    const auto v4 = [&put](Float4 v) { put(v.x); put(v.y); put(v.z); put(v.w); };
    const auto c4 = [&put](Color c) { put(c.r); put(c.g); put(c.b); put(c.a); };
    const auto b1 = [&put](bool b) { put(b ? 1.0f : 0.0f); };
    const Float2 a2{1.5f, -2.0f}, b2{-4.0f, 0.5f};
    const Float3 a{1.5f, -2.0f, 3.25f}, b{-4.0f, 0.5f, 2.0f};
    const Float4 a4{1.5f, -2.0f, 3.25f, 0.5f}, b4{-4.0f, 0.5f, 2.0f, -1.0f};
    const Color ca{0.25f, 0.5f, 0.75f, 1.0f}, cb{0.5f, 0.25f, 0.125f, 0.5f};
    const f32 s = 0.75f, x = 0.6f, y = -1.25f;

    v2(a2 + b2); v2(a2 - b2); v2(a2 * b2); v2(a2 * s); v2(a2 / s); v2(-a2); b1(a2 == b2); entries += 7;
    put(Dot(a, b)); v3(Cross(a, b)); put(Length(a)); put(LengthSquared(a)); put(Distance(a, b)); v3(Normalized(a));
    v3(Lerp(a, b, s)); v3(a + b); v3(a - b); v3(a * b); v3(a * s); v3(a / b); v3(a / s); v3(-a); b1(a == a); entries += 15;
    v3(a4.XYZ()); v4(a4 + b4); v4(a4 - b4); v4(a4 * s); v4(-a4); b1(a4 == b4); entries += 6;
    c4(ca + cb); c4(ca * s); b1(ca == ca); entries += 3;
    v3(Ray{a, b}.PointAt(s)); entries += 1;
    put(Abs(y)); put(Sqrt(s)); put(Sin(x)); put(Cos(x)); put(Tan(x)); put(Asin(x)); put(Acos(x)); put(Atan2(y, x));
    put(Floor(y)); put(Ceil(y)); put(Round(2.5f)); put(Pow(s, x)); put(Log(s)); put(Exp(x)); put(DegreesToRadians(45.0f));
    put(RadiansToDegrees(x)); put(Lerp(x, y, s)); put(Min(x, y)); put(Max(x, y)); put(Clamp(y, -1.0f, 1.0f)); entries += 20;
    put(static_cast<f32>(Min(7, -3))); put(static_cast<f32>(Max(7, -3))); put(static_cast<f32>(Clamp(12, 1, 10))); entries += 3;
    CHECK(entries == pureMethods); // a pure method with no entry here is not checked

    DotNetHost host;
    REQUIRE(host.Start(ProbePath(u8"Probe.runtimeconfig.json").AsView()).IsOk());
    auto* run = reinterpret_cast<int (*)(f32*, int)>(host.EntryPoint(ProbePath(u8"Probe.dll").AsView(), u8"Probe.PureValues, Probe", u8"Run"));
    REQUIRE(run != nullptr);
    Array<f32> got;
    got.Resize(expected.Size());
    REQUIRE(run(got.Data(), static_cast<int>(got.Size())) == static_cast<int>(expected.Size()));
    for (usize i = 0; i < expected.Size(); ++i)
    {
        INFO("value " << i);
        CHECK(got[i] == doctest::Approx(expected[i]).epsilon(1e-6));
    }
}

// A method marked pure runs in C# with no crossing; one not marked (a quaternion's product) still
// calls the engine; and the operators a value type implements are C#'s operators.
TEST_CASE("dotnet bindings: pure methods are computed in C#, operators are C#'s")
{
    RegisterCoreTypes();
    const Array<const TypeInfo*> all = GlobalTypeRegistry().All();
    const String source = GenerateCSharpBindings(Span<const TypeInfo* const>{all.Data(), all.Size()});
    CHECK(source.AsView().Contains(u8"public static Float3 Cross(Float3 a, Float3 b) => ValueMath.Float3Cross(a, b);"));
    CHECK(source.AsView().Contains(u8"public Float3 XYZ() => ValueMath.Float4XYZ(this);"));
    CHECK(source.AsView().Contains(u8"public static Float3 operator +(Float3 a, Float3 b) => Add(a, b);"));
    CHECK(source.AsView().Contains(u8"public static Float3 operator -(Float3 v) => Neg(v);"));
    CHECK_FALSE(source.AsView().Contains(u8"operator ==("));
    // Quaternion's product is not marked pure: it still goes through the bridge.
    const usize quaternion = source.AsView().Find(StringView(u8"partial struct Quaternion"));
    REQUIRE(quaternion != StringView::kNotFound);
    const StringView after = source.AsView().SubStr(quaternion, source.Size() - quaternion);
    CHECK(after.SubStr(0, after.Find(StringView(u8"\n}\n"))).Contains(u8"Bridge.Invoke("));
}

namespace
{
    enum class Shade : i32
    {
        Light,
        Dark,
    };

    struct Shelf
    {
        static i32 Rank(Shade shade) { return static_cast<i32>(shade); }
        static Array<String> Titles() { return {}; }
        static i32 Count(Array<f32> weights) { return static_cast<i32>(weights.Size()); }
        static i32 Nested(Array<Array<i32>> grid) { return static_cast<i32>(grid.Size()); }
        static i32 Twice(i32 a) { return a * 2; }
    };
}
// Reflected, never registered with the global registry: a member reaches it.
REFLECT_ENUM(Shade, "rtti::tests::dotnetbindings")
{
    builder.Value("Light", Shade::Light).Value("Dark", Shade::Dark);
}
REFLECT_VALUE(Shelf, "rtti::tests::dotnetbindings")
{
    builder.Method<&Shelf::Rank>("Rank", {"shade"});
    builder.Method<&Shelf::Titles>("Titles").Method<&Shelf::Count>("Count", {"weights"}).Method<&Shelf::Nested>("Nested", {"grid"});
    // Twice registered twice: the second has the first's C# signature.
    builder.Method<&Shelf::Twice>("Twice").Method<&Shelf::Twice>("Twice");
}

namespace
{
    class Lamp : public Object
    {
        RTTI_OBJECT(Lamp, Object)
    public:
        f32 brightness = 1.0f;
        i32 Toggle() { return 1; }
        i32 Dim() { return 2; }
        static i32 Count() { return 0; }
    };

    class DeskLamp : public Lamp
    {
        RTTI_OBJECT(DeskLamp, Lamp)
    public:
        i32 Toggle() { return 3; }
        i32 Tilt() { return 4; }
    };
}
REFLECT_MEMBERS(Lamp, "rtti::tests::dotnetbindings")
{
    builder.Property<&Lamp::brightness>("brightness");
    builder.Method<&Lamp::Toggle>("Toggle").Method<&Lamp::Dim>("Dim").Method<&Lamp::Count>("Count");
}
REFLECT_MEMBERS(DeskLamp, "rtti::tests::dotnetbindings")
{
    builder.Method<&DeskLamp::Toggle>("Toggle").Method<&DeskLamp::Tilt>("Tilt");
}

// A C# class derives from none of its bases, so an engine object's class carries what it inherits,
// as the script languages bind it: a ProgressBar's value is its RangeWidget's. The bridge finds an
// inherited member on the type that declares it; an override is written once, the derived type's;
// a base's static stays on the base.
TEST_CASE("dotnet bindings: an engine object's class carries the members it inherits")
{
    RegisterCoreTypes();
    GlobalTypeRegistry().Register(Lamp::StaticType());
    GlobalTypeRegistry().Register(DeskLamp::StaticType());
    const TypeInfo* types[] = {&DeskLamp::StaticType()};
    Array<String> leftOut;
    const String source = GenerateCSharpBindings(Span<const TypeInfo* const>{types, 1}, &leftOut);
    INFO(std::string(reinterpret_cast<const char*>(source.Data()), source.Size()));
    const StringView text = source.AsView();
    const usize start = text.Find(u8"partial class DeskLamp");
    REQUIRE(start != StringView::kNotFound);
    const usize end = text.Find(u8"\n}\n", start);
    const StringView desk = text.SubStr(start, end - start);
    CHECK(desk.Contains(u8"public float brightness"));
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(Lamp::StaticType().id));
    const String lampType = Format(u8"Types.Get(0x{}ul)", StringView(reinterpret_cast<const utf8char*>(hex)));
    CHECK(desk.Contains(Format(u8"Bridge.PropertyAt({}, 0)", lampType).AsView()));
    CHECK(desk.Contains(u8"public int Dim()"));
    CHECK(desk.Contains(Format(u8"Bridge.MethodAt({}, 1)", lampType).AsView()));
    CHECK(desk.Contains(u8"public int Tilt()"));
    CHECK(desk.Contains(u8"Bridge.MethodAt(EngineType, 0)")); // its own Toggle
    usize toggles = 0;
    for (usize at = desk.Find(u8"public int Toggle()"); at != StringView::kNotFound; at = desk.Find(u8"public int Toggle()", at + 1))
        ++toggles;
    CHECK(toggles == 1u);
    CHECK_FALSE(desk.Contains(u8"Count()"));
    CHECK(leftOut.IsEmpty());
}

// A list crosses as a C# array (a result taken and given back, an argument packed for the call); an
// enum a member reaches is bound although nothing registered it; and what C# cannot have is named
// with why rather than missing: a list of lists, and an overload C# cannot tell from another.
TEST_CASE("dotnet bindings: lists are C# arrays, and what is left out is named")
{
    RegisterCoreTypes();
    RegisterArrayType<String>(); // the containers' descriptions, as the facades that use them register
    RegisterArrayType<f32>();
    RegisterArrayType<i32>();
    RegisterArrayType<Array<i32>>();
    RttiRegisterEnum_Shade();
    RttiRegisterValue_Shelf();
    GlobalTypeRegistry().Register(TypeOf<Shelf>());
    REQUIRE(GlobalTypeRegistry().FindById(TypeOf<Shade>().id) == nullptr); // only reached through Shelf
    const TypeInfo* types[] = {&TypeOf<Shelf>()};
    Array<String> leftOut;
    const String source = GenerateCSharpBindings(Span<const TypeInfo* const>{types, 1}, &leftOut);
    INFO(std::string(reinterpret_cast<const char*>(source.Data()), source.Size()));
    CHECK(source.AsView().Contains(u8"public static string[] Titles()"));
    CHECK(source.AsView().Contains(u8"return Bridge.TakeList<string>(result);"));
    CHECK(source.AsView().Contains(u8"public static int Count(float[] weights)"));
    CHECK(source.AsView().Contains(u8"using ListArg l0 = new(weights);"));
    CHECK_FALSE(source.AsView().Contains(u8"Nested("));
    // The enum Shelf's Rank takes, bound beside it, and the bridge finds it by id as C# asks.
    CHECK(source.AsView().Contains(u8"public enum Shade"));
    CHECK(source.AsView().Contains(u8"public static int Rank(Shade shade)"));
    CHECK(EngineFunctions(DefaultAllocator()).typeById(TypeOf<Shade>().id) != nullptr);
    REQUIRE(leftOut.Size() == 2u);
    REQUIRE(leftOut[0].AsView().StartsWith(u8"Shelf.Nested: a parameter ("));
    CHECK(leftOut[0].AsView().EndsWith(u8") has no C# form"));
    CHECK(leftOut[1] == StringView(u8"Shelf.Twice: another overload takes the same C# types"));
}
