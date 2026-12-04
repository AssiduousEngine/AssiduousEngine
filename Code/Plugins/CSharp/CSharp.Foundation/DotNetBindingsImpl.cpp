// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// CSharp.Foundation - the C# bindings generator (see DotNetBindings.cppm).

module;
#include "Core/Prelude.h"

module csharp.foundation;

import foundation.core;
import foundation.script;

using namespace foundation::core;

using namespace foundation::script; // the script core it builds on

namespace csharp
{
    namespace
    {
        StringView NameOf(const char* text) { return StringView(reinterpret_cast<const utf8char*>(text)); }

        // A type id as the hex digits of a C# ulong literal.
        String HexOf(u64 value)
        {
            constexpr utf8char kDigits[] = u8"0123456789abcdef";
            String text;
            for (i32 shift = 60; shift >= 0; shift -= 4)
                text.PushBack(kDigits[(value >> shift) & 0xFu]);
            return text;
        }

        // The C# spelling of a scalar type; empty when `type` is not one.
        StringView ScalarName(const TypeInfo& type)
        {
            struct Scalar
            {
                const TypeInfo* type;
                StringView name;
            };
            const Scalar scalars[] = {
                {&TypeOf<f32>(), u8"float"}, {&TypeOf<f64>(), u8"double"}, {&TypeOf<i8>(), u8"sbyte"},
                {&TypeOf<u8>(), u8"byte"},   {&TypeOf<i16>(), u8"short"},  {&TypeOf<u16>(), u8"ushort"},
                {&TypeOf<i32>(), u8"int"},   {&TypeOf<u32>(), u8"uint"},   {&TypeOf<i64>(), u8"long"},
                {&TypeOf<u64>(), u8"ulong"}, {&TypeOf<bool>(), u8"bool"},
            };
            for (const Scalar& scalar : scalars)
                if (scalar.type->id == type.id)
                    return scalar.name;
            return StringView{};
        }

        bool IsText(const TypeInfo& type) { return type.id == TypeOf<String>().id || type.id == TypeOf<StringView>().id; }

        // C#'s reserved words a script name may be spelled as (`@` makes them identifiers).
        bool IsKeyword(StringView name)
        {
            const StringView keywords[] = {
                u8"abstract", u8"as",       u8"base",     u8"bool",      u8"break",     u8"byte",     u8"case",     u8"catch",
                u8"char",     u8"checked",  u8"class",    u8"const",     u8"continue",  u8"decimal",  u8"default",  u8"delegate",
                u8"do",       u8"double",   u8"else",     u8"enum",      u8"event",     u8"explicit", u8"extern",   u8"false",
                u8"finally",  u8"fixed",    u8"float",    u8"for",       u8"foreach",   u8"goto",     u8"if",       u8"implicit",
                u8"in",       u8"int",      u8"interface", u8"internal", u8"is",        u8"lock",     u8"long",     u8"namespace",
                u8"new",      u8"null",     u8"object",   u8"operator",  u8"out",       u8"override", u8"params",   u8"private",
                u8"protected", u8"public",  u8"readonly", u8"ref",       u8"return",    u8"sbyte",    u8"sealed",   u8"short",
                u8"sizeof",   u8"stackalloc", u8"static", u8"string",    u8"struct",    u8"switch",   u8"this",     u8"throw",
                u8"true",     u8"try",      u8"typeof",   u8"uint",      u8"ulong",     u8"unchecked", u8"unsafe",  u8"ushort",
                u8"using",    u8"virtual",  u8"void",     u8"volatile",  u8"while",     u8"value",    u8"args",     u8"self",
                u8"result",   u8"copy",     u8"returned"};
            for (const StringView k : keywords)
                if (k == name)
                    return true;
            return false;
        }

        String Identifier(StringView name) { return IsKeyword(name) ? Format(u8"@{}", name) : String(name); }

        bool IsIdentifier(StringView name)
        {
            if (name.IsEmpty())
                return false;
            for (usize i = 0; i < name.Size(); ++i)
            {
                const utf8char c = name[i];
                const bool letter = (c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z') || c == u8'_';
                const bool digit = c >= u8'0' && c <= u8'9';
                if (!letter && !(digit && i > 0))
                    return false;
            }
            return true;
        }

        enum class Shape : u8
        {
            None,   // C# has no form for it here
            Void,
            Scalar,
            Struct, // a value struct, fields measured
            Opaque, // a value C# holds as bytes it does not look into
            Enum,
            Text,
            Class, // a handle to the engine's value
            Component, // a scene component, held as a value: its entity (the engine finds it again)
            Any,   // a script value of any type (Variant): C# object, its form chosen at the call
            Handler, // a script delegate the engine calls back (IScriptDelegate): C# ScriptHandler
            List,    // an engine container of numbers, text, values or classes: a C# array
            Reference, // a resource reference (Ref<T>): read as the Guid of what it names
        };

        struct Bound
        {
            const TypeInfo* type = nullptr;
            Shape shape = Shape::None;
            String name;        // the C# spelling
            Array<u32> offsets; // Struct: each field's offset
        };

        // Where each field of `type` sits: measured on zeroed storage through the reflected field
        // addresses (a trivially copied value needs no construction to be addressed).
        bool MeasureFields(const TypeInfo& type, Array<u32>& offsets)
        {
            offsets.Clear();
            Array<u8> storage;
            storage.Resize(type.size + type.align + 1);
            u8* base = storage.Data();
            const usize alignment = type.align > 0 ? type.align : 1;
            const usize misalign = reinterpret_cast<usize>(base) % alignment;
            if (misalign != 0)
                base += alignment - misalign;
            const Instance instance(base, &type);
            for (u32 i = 0; i < type.propertyCount; ++i)
            {
                const PropertyInfo& property = type.properties[i];
                if (property.address == nullptr || property.type == nullptr)
                    return false;
                const u8* at = static_cast<const u8*>(property.address(instance));
                if (at < base || at + property.type->size > base + type.size)
                    return false;
                offsets.PushBack(static_cast<u32>(at - base));
            }
            return true;
        }

        struct Surface
        {
            Array<Bound> types;

            const Bound* Find(const TypeInfo* type) const
            {
                if (type == nullptr)
                    return nullptr;
                for (const Bound& b : types)
                    if (b.type->id == type->id)
                        return &b;
                return nullptr;
            }

            // How a parameter or return of `type` crosses.
            Shape ShapeOf(const TypeInfo* type, bool isReturn) const
            {
                if (type == nullptr)
                    return isReturn ? Shape::Void : Shape::None;
                if (!ScalarName(*type).IsEmpty())
                    return Shape::Scalar;
                if (IsText(*type))
                    return Shape::Text;
                if (type->id == TypeOf<Variant>().id)
                    return Shape::Any;
                if (type->id == IScriptDelegate::StaticType().id)
                    return isReturn ? Shape::None : Shape::Handler; // a handler is only ever given
                if (IsReferenceType(*type))
                    return isReturn ? Shape::Reference : Shape::None; // assigning an asset binds it: not offered
                if (type->container != nullptr)
                    return ListElementShape(type) != Shape::None ? Shape::List : Shape::None;
                const Bound* b = Find(type);
                return b != nullptr ? b->shape : Shape::None;
            }

            // The shape of a container's elements when C# can hold it as an array: each element
            // crosses as Bridge.AnyOf reads one and AnyArg packs one, which take these.
            Shape ListElementShape(const TypeInfo* type) const
            {
                const TypeInfo* element = type->container->elementType;
                if (element == nullptr || element->container != nullptr)
                    return Shape::None;
                const Shape shape = ShapeOf(element, true);
                if (shape == Shape::Scalar)
                {
                    const StringView name = ScalarName(*element);
                    const bool packed = name == StringView(u8"float") || name == StringView(u8"double") || name == StringView(u8"int") ||
                                        name == StringView(u8"uint") || name == StringView(u8"long") || name == StringView(u8"ulong") ||
                                        name == StringView(u8"bool");
                    return packed ? shape : Shape::None;
                }
                return shape == Shape::Text || shape == Shape::Struct || shape == Shape::Opaque || shape == Shape::Component ||
                               shape == Shape::Class || shape == Shape::Reference
                           ? shape
                           : Shape::None;
            }

            String CSharpName(const TypeInfo* type) const
            {
                if (type == nullptr)
                    return String(u8"void");
                if (const StringView scalar = ScalarName(*type); !scalar.IsEmpty())
                    return String(scalar);
                if (IsText(*type))
                    return String(u8"string");
                if (type->id == TypeOf<Variant>().id)
                    return String(u8"object");
                if (type->id == IScriptDelegate::StaticType().id)
                    return String(u8"ScriptHandler");
                if (IsReferenceType(*type))
                    return String(u8"Guid");
                if (type->container != nullptr)
                    return Format(u8"{}[]", CSharpName(type->container->elementType));
                const Bound* b = Find(type);
                return b != nullptr ? b->name : String{};
            }

            // As a parameter or return is declared: a class may be null.
            String DeclaredName(const TypeInfo* type) const
            {
                const Shape shape = ShapeOf(type, true);
                const Shape given = ShapeOf(type, false);
                return shape == Shape::Class || shape == Shape::Any || given == Shape::Handler ? Format(u8"{}?", CSharpName(type))
                                                                                                 : CSharpName(type);
            }
        };

        // The bound types of `types`, each given its shape and C# name; a value type whose fields
        // are all scalars or structs becomes a struct of fields, any other one is held opaquely.
        Surface Classify(Span<const TypeInfo* const> given)
        {
            const Array<const TypeInfo*> types = ReachableTypes(given);
            Surface surface;
            Array<String> taken;
            for (const TypeInfo* type : types)
            {
                if (type == nullptr || !ScalarName(*type).IsEmpty() || IsText(*type) || type->container != nullptr ||
                    type->reference != nullptr)
                    continue;
                const StringView scriptName = NameOf(ScriptTypeName(*type));
                if (!IsIdentifier(scriptName) || IsKeyword(scriptName))
                    continue;
                bool clash = false;
                for (const String& t : taken)
                    clash = clash || t.AsView() == scriptName;
                if (clash)
                    continue;
                Bound b;
                b.type = type;
                b.name = String(scriptName);
                const Variant* marked = FindAttribute(*type, "sceneComponent");
                const bool sceneComponent = marked != nullptr && marked->TryGet<bool>() != nullptr && *marked->TryGet<bool>();
                if (type->enumeratorCount > 0)
                    b.shape = Shape::Enum;
                else if (sceneComponent)
                    b.shape = Shape::Component;
                else if (IsScriptValue(type))
                    b.shape = Shape::Opaque; // a struct of fields when they measure (below)
                else
                    b.shape = Shape::Class;
                taken.PushBack(String(scriptName));
                surface.types.PushBack(Move(b));
            }
            // Repeated until none joins: a struct of structs joins after its parts.
            bool grew = true;
            while (grew)
            {
                grew = false;
                for (Bound& b : surface.types)
                {
                    if (b.shape != Shape::Opaque || b.type->propertyCount == 0 || b.type->base != nullptr)
                        continue;
                    bool fits = true;
                    for (u32 i = 0; fits && i < b.type->propertyCount; ++i)
                    {
                        const PropertyInfo& field = b.type->properties[i];
                        const Shape s = surface.ShapeOf(field.type, false);
                        fits = (s == Shape::Scalar || s == Shape::Struct) && IsIdentifier(NameOf(field.name)) &&
                               NameOf(field.name) != b.name.AsView();
                    }
                    if (fits && MeasureFields(*b.type, b.offsets))
                    {
                        b.shape = Shape::Struct;
                        grew = true;
                    }
                }
            }
            return surface;
        }

        String TypeExpression(const TypeInfo& type) { return Format(u8"Types.Get(0x{}ul)", HexOf(type.id)); }

        StringView EnumUnderlying(const TypeInfo& type)
        {
            switch (type.size)
            {
            case 1:
                return u8"byte";
            case 2:
                return u8"short";
            case 8:
                return u8"long";
            default:
                return u8"int";
            }
        }

        // Packs argument `index` (C# name `name`) into args[index].
        void EmitArgument(String& out, const Surface& surface, const TypeInfo& type, u32 index, StringView name)
        {
            switch (surface.ShapeOf(&type, false))
            {
            case Shape::Scalar:
            case Shape::Struct:
            case Shape::Opaque:
            case Shape::Component:
                AppendFormat(out, u8"        args[{}] = DotNetValue.OfBytes({}, &{}, sizeof({}));\n", index, TypeExpression(type), name,
                             surface.CSharpName(&type));
                break;
            case Shape::Enum:
                AppendFormat(out, u8"        {} e{} = ({}){};\n        args[{}] = DotNetValue.OfBytes({}, &e{}, sizeof({}));\n",
                             EnumUnderlying(type), index, EnumUnderlying(type), name, index, TypeExpression(type), index,
                             EnumUnderlying(type));
                break;
            case Shape::Text:
                AppendFormat(out,
                             u8"        byte* s{} = stackalloc byte[TextArg.Capacity];\n"
                             u8"        using TextArg t{} = new({}, s{});\n        args[{}] = t{}.Value;\n",
                             index, index, name, index, index, index);
                break;
            case Shape::Class:
                AppendFormat(out, u8"        args[{}] = {} != null ? {}.EngineValue : default;\n", index, name, name);
                break;
            case Shape::Handler:
                AppendFormat(out, u8"        args[{}] = Bridge.Lend({});\n", index, name);
                break;
            case Shape::List:
                AppendFormat(out, u8"        using ListArg l{} = new({});\n        args[{}] = l{}.Value;\n", index, name, index, index);
                break;
            case Shape::Any:
                // Packed by the value's own type, into storage of its own: several in one call never
                // share a buffer, and text is freed when the call returns.
                AppendFormat(out,
                             u8"        byte* v{} = stackalloc byte[AnyArg.Capacity];\n        using AnyArg a{} = new({}, v{});\n"
                             u8"        args[{}] = a{}.Value;\n",
                             index, index, name, index, index, index);
                break;
            default:
                break;
            }
        }

        // The result's local, the call (`call`, which takes the result pointer last), and the return.
        void EmitCallAndReturn(String& out, const Surface& surface, const TypeInfo* returned, StringView call)
        {
            const String name = surface.CSharpName(returned);
            switch (surface.ShapeOf(returned, true))
            {
            case Shape::Void:
                AppendFormat(out, u8"        {}null);\n", call);
                break;
            case Shape::Scalar:
            case Shape::Struct:
            case Shape::Opaque:
            case Shape::Component:
                AppendFormat(out,
                             u8"        {} returned = default;\n        DotNetValue result = DotNetValue.OfBytes(0, &returned, sizeof({}));\n"
                             u8"        {}&result);\n        return returned;\n",
                             name, name, call);
                break;
            case Shape::Enum:
                AppendFormat(out,
                             u8"        {} returned = default;\n        DotNetValue result = DotNetValue.OfBytes(0, &returned, sizeof({}));\n"
                             u8"        {}&result);\n        return ({})returned;\n",
                             EnumUnderlying(*returned), EnumUnderlying(*returned), call, name);
                break;
            case Shape::Text:
                AppendFormat(out, u8"        DotNetValue result = default;\n        {}&result);\n        return Bridge.TextOf(result);\n", call);
                break;
            case Shape::Class:
                AppendFormat(out,
                             u8"        DotNetValue result = default;\n        {}&result);\n"
                             u8"        return result.Kind == ValueKind.Handle ? new {}(result) : null;\n",
                             call, name);
                break;
            case Shape::Any:
                AppendFormat(out,
                             u8"        byte* returnedBytes = stackalloc byte[AnyArg.Capacity];\n"
                             u8"        DotNetValue result = DotNetValue.OfBytes(0, returnedBytes, AnyArg.Capacity);\n"
                             u8"        {}&result);\n        return Bridge.AnyOf(result);\n",
                             call);
                break;
            case Shape::List:
                AppendFormat(out, u8"        DotNetValue result = default;\n        {}&result);\n        return Bridge.TakeList<{}>(result);\n", call,
                             surface.CSharpName(returned->container->elementType));
                break;
            case Shape::Reference:
                AppendFormat(out,
                             u8"        Guid returned = default;\n        DotNetValue result = DotNetValue.OfBytes(0, &returned, sizeof(Guid));\n"
                             u8"        {}&result);\n        return returned;\n",
                             call);
                break;
            default:
                break;
            }
        }

        String ParamName(const MethodInfo& method, u32 p)
        {
            const StringView given = method.params[p].name != nullptr ? NameOf(method.params[p].name) : StringView{};
            return (given.IsEmpty() || !IsIdentifier(given)) ? Format(u8"arg{}", p) : Identifier(given);
        }

        // The value a member of `b` is called on.
        void EmitSelf(String& out, const Bound& b)
        {
            if (b.shape == Shape::Class)
                out.Append(StringView(u8"        DotNetValue self = EngineValue;\n"));
            else
                AppendFormat(out, u8"        {} copy = this;\n        DotNetValue self = DotNetValue.OfBytes(EngineType, &copy, sizeof({}));\n",
                             b.name, b.name);
        }

        // A type as a left-out member's reason names it; one made without reflection has no name.
        String TypeLabel(const TypeInfo* type)
        {
            if (type == nullptr)
                return String(u8"none");
            const StringView name(reinterpret_cast<const utf8char*>(type->name));
            return name == StringView(u8"<value>") ? String(u8"a type without reflection") : String(name);
        }

        // Records that `member` of `b` is not in C#, and why.
        void LeaveOut(Array<String>* leftOut, const Bound& b, StringView member, StringView why)
        {
            if (leftOut != nullptr)
                leftOut->PushBack(Format(u8"{}.{}: {}", b.name, member, why));
        }

        // A member of a bound type, its own or one it inherits: the type that declares it and its
        // index there, which is how the bridge finds it.
        struct Member
        {
            const TypeInfo* owner = nullptr;
            u32 index = 0;
        };

        // The properties a bound type offers: its own and, on an engine object, its bases' too,
        // derived first, as the script languages bind them (a C# class derives from none of its
        // bases, so what it inherits is written on it). A base's property of a name the derived
        // type already has is shadowed.
        Array<Member> PropertiesOf(const Bound& b)
        {
            Array<Member> out;
            for (const TypeInfo* owner = b.type; owner != nullptr; owner = b.shape == Shape::Class ? owner->base : nullptr)
                for (u32 i = 0; i < owner->propertyCount; ++i)
                {
                    bool shadowed = false;
                    for (const Member& seen : out)
                        shadowed = shadowed || NameOf(seen.owner->properties[seen.index].name) == NameOf(owner->properties[i].name);
                    if (!shadowed)
                        out.PushBack(Member{owner, i});
                }
            return out;
        }

        // The methods a bound type offers: its own and, on an engine object, its bases' instance
        // methods, derived first.
        Array<Member> MethodsOf(const Bound& b)
        {
            Array<Member> out;
            for (const TypeInfo* owner = b.type; owner != nullptr; owner = b.shape == Shape::Class ? owner->base : nullptr)
                for (u32 m = 0; m < owner->methodCount; ++m)
                    if (owner == b.type || !owner->methods[m].isStatic)
                        out.PushBack(Member{owner, m});
            return out;
        }

        // How the generated code names a member's declaring type to the bridge.
        String OwnerExpression(const Bound& b, const Member& member)
        {
            return member.owner == b.type ? String(u8"EngineType") : TypeExpression(*member.owner);
        }

        void EmitMembers(String& out, const Surface& surface, const Bound& b, Array<String>* leftOut)
        {
            const TypeInfo& type = *b.type;
            Array<String> signatures; // a C# method's name, parameter types and staticness: one each
            Array<String> memberNames;
            // Properties: on a class or an opaque value, through the bridge (a struct's are fields).
            if (b.shape == Shape::Class || b.shape == Shape::Opaque || b.shape == Shape::Component)
            {
                const Array<Member> properties = PropertiesOf(b);
                for (u32 i = 0; i < properties.Size(); ++i)
                {
                    const PropertyInfo& property = properties[i].owner->properties[properties[i].index];
                    const String owner = OwnerExpression(b, properties[i]);
                    const u32 index = properties[i].index;
                    const StringView rawName = NameOf(property.name);
                    const Shape shape = surface.ShapeOf(property.type, true);
                    if (!IsIdentifier(rawName) || shape == Shape::None || shape == Shape::Void || rawName == b.name.AsView())
                    {
                        LeaveOut(leftOut, b, rawName,
                                 !IsIdentifier(rawName)       ? String(u8"its name is no C# identifier").AsView()
                                 : rawName == b.name.AsView() ? String(u8"it is named as its type").AsView()
                                                              : Format(u8"its type ({}) has no C# form", TypeLabel(property.type)).AsView());
                        continue;
                    }
                    memberNames.PushBack(String(rawName));
                    // A component's handle is a value whose property writes reach the engine, so a
                    // setter changes nothing of it: readonly, which lets `X.of(e).speed = 4` compile.
                    AppendFormat(out, u8"\n    static nint s_p{};\n    public {}{} {}\n    {{\n        get\n        {{\n", i,
                                 b.shape == Shape::Component ? StringView(u8"readonly ") : StringView(u8""),
                                 surface.DeclaredName(property.type), Identifier(rawName));
                    AppendFormat(out, u8"        if (s_p{} == 0) s_p{} = Bridge.PropertyAt({}, {});\n", i, i, owner, index);
                    EmitSelf(out, b);
                    EmitCallAndReturn(out, surface, property.type, Format(u8"Bridge.GetProperty(s_p{}, &self, ", i).AsView());
                    out.Append(StringView(u8"        }\n"));
                    // A list property is read as an array; writing one back is not offered.
                    // A reference is read as its guid; assigning an asset binds it, which C# cannot yet.
                    const bool readOnly = (static_cast<u32>(property.flags) & static_cast<u32>(PropertyFlags::ReadOnly)) != 0 ||
                                          shape == Shape::List || shape == Shape::Reference;
                    if (!readOnly && (b.shape == Shape::Class || b.shape == Shape::Component))
                    {
                        AppendFormat(out, u8"        set\n        {{\n        if (s_p{} == 0) s_p{} = Bridge.PropertyAt({}, {});\n", i,
                                     i, owner, index);
                        out.Append(StringView(u8"        DotNetValue* args = stackalloc DotNetValue[1];\n"));
                        EmitArgument(out, surface, *property.type, 0, u8"value");
                        EmitSelf(out, b);
                        AppendFormat(out, u8"        Bridge.SetProperty(s_p{}, &self, args);\n        }}\n", i);
                    }
                    out.Append(StringView(u8"    }\n"));
                }
            }
            // Methods, and the operators they implement (written after them).
            String operators;
            const Array<Member> methods = MethodsOf(b);
            for (u32 m = 0; m < methods.Size(); ++m)
            {
                const MethodInfo& method = methods[m].owner->methods[methods[m].index];
                const bool inherited = methods[m].owner != b.type;
                const StringView rawName = NameOf(ScriptMethodName(method));
                if (!method.isStatic && b.shape == Shape::Enum)
                    continue; // a C# enum has no members
                if (!IsIdentifier(rawName) || rawName == b.name.AsView())
                {
                    LeaveOut(leftOut, b, rawName, !IsIdentifier(rawName) ? StringView(u8"its name is no C# identifier")
                                                                          : StringView(u8"it is named as its type"));
                    continue;
                }
                bool nameTaken = false;
                for (const String& n : memberNames)
                    nameTaken = nameTaken || n.AsView() == rawName;
                if (nameTaken)
                {
                    LeaveOut(leftOut, b, rawName, u8"a property has its name");
                    continue;
                }
                const TypeInfo* returned = method.returnType != nullptr ? method.returnType() : nullptr;
                bool bindable = surface.ShapeOf(returned, true) != Shape::None;
                String signature(rawName);
                for (u32 p = 0; bindable && p < method.paramCount; ++p)
                {
                    const TypeInfo* paramType = method.params[p].type != nullptr ? method.params[p].type() : nullptr;
                    bindable = surface.ShapeOf(paramType, false) != Shape::None;
                    if (bindable)
                        AppendFormat(signature, u8",{}", surface.CSharpName(paramType));
                }
                if (!bindable)
                {
                    const TypeInfo* missing = surface.ShapeOf(returned, true) == Shape::None ? returned : nullptr;
                    for (u32 p = 0; missing == nullptr && p < method.paramCount; ++p)
                    {
                        const TypeInfo* paramType = method.params[p].type != nullptr ? method.params[p].type() : nullptr;
                        if (surface.ShapeOf(paramType, false) == Shape::None)
                            missing = paramType;
                    }
                    LeaveOut(leftOut, b, rawName, Format(u8"{} ({}) has no C# form", missing == returned ? StringView(u8"its result") : StringView(u8"a parameter"),
                                                         TypeLabel(missing)).AsView());
                    continue;
                }
                bool overload = true;
                for (const String& s : signatures)
                    overload = overload && s.AsView() != signature.AsView(); // C# overloads by types, not staticness
                if (!overload && inherited)
                    continue; // the derived type's own takes its place (an override)
                if (!overload)
                {
                    LeaveOut(leftOut, b, rawName, u8"another overload takes the same C# types");
                    continue;
                }
                signatures.PushBack(Move(signature));
                // An operator the method implements, written as C#'s on a value type (a + b, v * 2,
                // -v): it calls the method. Equality stays a method: C#'s == asks for Equals and
                // GetHashCode beside it.
                if (b.shape == Shape::Struct && method.isStatic && method.op != MethodOperator::None && method.op != MethodOperator::Equals)
                {
                    const StringView symbol = method.op == MethodOperator::Add        ? StringView(u8"+")
                                              : method.op == MethodOperator::Subtract ? StringView(u8"-")
                                              : method.op == MethodOperator::Multiply ? StringView(u8"*")
                                              : method.op == MethodOperator::Divide   ? StringView(u8"/")
                                                                                      : StringView(u8"-");
                    String operands;
                    String names;
                    for (u32 p = 0; p < method.paramCount; ++p)
                    {
                        AppendFormat(operands, u8"{}{} {}", p > 0 ? StringView(u8", ") : StringView(u8""),
                                     surface.DeclaredName(method.params[p].type()), ParamName(method, p));
                        AppendFormat(names, u8"{}{}", p > 0 ? StringView(u8", ") : StringView(u8""), ParamName(method, p));
                    }
                    AppendFormat(operators, u8"\n    public static {} operator {}({}) => {}({});\n", surface.DeclaredName(returned), symbol,
                                 operands, Identifier(rawName), names);
                }
                // A pure function of its arguments runs in C# (ValueMath), with no crossing.
                if (method.pure)
                {
                    AppendFormat(out, u8"\n    public {}{} {}(", method.isStatic ? StringView(u8"static ") : StringView(u8""),
                                 surface.DeclaredName(returned), Identifier(rawName));
                    String names;
                    if (!method.isStatic)
                        names.Append(StringView(u8"this"));
                    for (u32 p = 0; p < method.paramCount; ++p)
                    {
                        AppendFormat(out, u8"{}{} {}", p > 0 ? StringView(u8", ") : StringView(u8""), surface.DeclaredName(method.params[p].type()),
                                     ParamName(method, p));
                        AppendFormat(names, u8"{}{}", names.IsEmpty() ? StringView(u8"") : StringView(u8", "), ParamName(method, p));
                    }
                    AppendFormat(out, u8") => ValueMath.{}{}({});\n", b.name, Identifier(rawName), names);
                    continue;
                }
                AppendFormat(out, u8"\n    static nint s_m{};\n    public {}{} {}(", m, method.isStatic ? StringView(u8"static ") : StringView(u8""),
                             surface.DeclaredName(returned), Identifier(rawName));
                for (u32 p = 0; p < method.paramCount; ++p)
                    AppendFormat(out, u8"{}{} {}", p > 0 ? StringView(u8", ") : StringView(u8""), surface.DeclaredName(method.params[p].type()),
                                 ParamName(method, p));
                out.Append(StringView(u8")\n    {\n"));
                AppendFormat(out, u8"        if (s_m{} == 0) s_m{} = Bridge.MethodAt({}, {});\n", m, m, OwnerExpression(b, methods[m]),
                             methods[m].index);
                AppendFormat(out, u8"        DotNetValue* args = stackalloc DotNetValue[{}];\n", method.paramCount > 0 ? method.paramCount : 1u);
                for (u32 p = 0; p < method.paramCount; ++p)
                    EmitArgument(out, surface, *method.params[p].type(), p, ParamName(method, p).AsView());
                if (!method.isStatic)
                    EmitSelf(out, b);
                EmitCallAndReturn(out, surface, returned,
                                  Format(u8"Bridge.Invoke(s_m{}, {}, args, {}, ", m, method.isStatic ? StringView(u8"null") : StringView(u8"&self"),
                                         method.paramCount)
                                      .AsView());
                out.Append(StringView(u8"    }\n"));
            }
            out.Append(operators.AsView());
            // A class with a constructor of no arguments is made from C#.
            if (b.shape == Shape::Class)
            {
                bool hasDefault = false;
                for (u32 c = 0; c < type.constructorCount; ++c)
                    hasDefault = hasDefault || type.constructors[c].paramCount == 0;
                if (hasDefault)
                    AppendFormat(out,
                                 u8"\n    public static {} Create()\n    {{\n        DotNetValue result = default;\n"
                                 u8"        Bridge.Construct(EngineType, null, 0, &result);\n        return new {}(result);\n    }}\n",
                                 b.name, b.name);
            }
        }
    }

    Array<const TypeInfo*> ReachableTypes(Span<const TypeInfo* const> types)
    {
        Array<const TypeInfo*> reached;
        const auto known = [&reached](const TypeInfo* type)
        {
            for (const TypeInfo* t : reached)
                if (t->id == type->id)
                    return true;
            return false;
        };
        for (const TypeInfo* type : types)
            if (type != nullptr && !known(type))
                reached.PushBack(type);
        // A type a member reaches that is not given itself, through the elements of a list too: an
        // enum, a value of its own bytes, or a reflected record of fields (an entry holding text,
        // which C# holds as a handle to a copy). Never an engine object: those are given or not at
        // all. Each one added is walked in its turn.
        const auto reach = [&reached, &known](const TypeInfo* type)
        {
            while (type != nullptr && type->container != nullptr)
                type = type->container->elementType;
            if (type == nullptr || known(type) || IsReferenceType(*type))
                return;
            const bool record = type->propertyCount > 0 && !IsDerivedFrom(type, &Object::StaticType());
            if (type->enumeratorCount == 0 && !IsScriptValue(type) && !record)
                return;
            reached.PushBack(type);
        };
        for (usize i = 0; i < reached.Size(); ++i)
        {
            const TypeInfo& type = *reached[i];
            for (u32 p = 0; p < type.propertyCount; ++p)
                reach(type.properties[p].type);
            for (u32 m = 0; m < type.methodCount; ++m)
            {
                const MethodInfo& method = type.methods[m];
                if (method.returnType != nullptr)
                    reach(method.returnType());
                for (u32 p = 0; p < method.paramCount; ++p)
                    if (method.params[p].type != nullptr)
                        reach(method.params[p].type());
            }
        }
        return reached;
    }

    Array<const TypeInfo*> BindableValueTypes()
    {
        const Array<const TypeInfo*> all = GlobalTypeRegistry().All();
        const Surface surface = Classify(Span<const TypeInfo* const>{all.Data(), all.Size()});
        Array<const TypeInfo*> values;
        for (const Bound& b : surface.types)
            if (b.shape == Shape::Struct)
                values.PushBack(b.type);
        return values;
    }

    String GenerateCSharpBindings(Span<const TypeInfo* const> types, Array<String>* leftOut)
    {
        Surface surface = Classify(types);
        // In name order, so the generated file reads the same from one build to the next.
        surface.types.Sort(
            [](const Bound& a, const Bound& b)
            {
                const StringView x = a.name.AsView();
                const StringView y = b.name.AsView();
                for (usize i = 0; i < x.Size() && i < y.Size(); ++i)
                    if (x[i] != y[i])
                        return x[i] < y[i];
                return x.Size() < y.Size();
            });
        String out;
        out.Append(StringView(u8"// <auto-generated/> by CSharp.Foundation from the engine's reflection. Do not edit.\n"
                              u8"#nullable enable\n"
                              u8"using System;\n"
                              u8"using System.Runtime.CompilerServices;\n"
                              u8"using System.Runtime.InteropServices;\n\n"
                              u8"namespace Engine;\n\n"));
        out.Append(StringView(u8"public static unsafe partial class Types\n{\n"
                              u8"    static readonly System.Collections.Generic.Dictionary<ulong, nint> s_found = new();\n"
                              u8"    public static nint Get(ulong id)\n    {\n"
                              u8"        if (!s_found.TryGetValue(id, out nint type))\n"
                              u8"            s_found[id] = type = Bridge.TypeById(id);\n"
                              u8"        return type;\n    }\n}\n\n"));
        String checks;
        for (const Bound& b : surface.types)
        {
            const TypeInfo& type = *b.type;
            switch (b.shape)
            {
            case Shape::Enum:
            {
                AppendFormat(out, u8"public enum {} : {}\n{{\n", b.name, EnumUnderlying(type));
                Array<String> seen;
                for (u32 i = 0; i < type.enumeratorCount; ++i)
                {
                    const StringView name = NameOf(type.enumerators[i].name);
                    bool dup = false;
                    for (const String& s : seen)
                        dup = dup || s.AsView() == name;
                    if (!IsIdentifier(name) || dup)
                        continue;
                    seen.PushBack(String(name));
                    AppendFormat(out, u8"    {} = unchecked(({}){}),\n", Identifier(name), EnumUnderlying(type), type.enumerators[i].value);
                }
                out.Append(StringView(u8"}\n\n"));
                break;
            }
            case Shape::Struct:
            case Shape::Opaque:
            {
                AppendFormat(out, u8"[StructLayout(LayoutKind.{}, Size = {})]\npublic unsafe partial struct {}\n{{\n",
                             b.shape == Shape::Struct ? StringView(u8"Explicit") : StringView(u8"Sequential"), type.size, b.name);
                AppendFormat(out, u8"    internal static nint EngineType => Types.Get(0x{}ul);\n", HexOf(type.id));
                if (b.shape == Shape::Struct)
                {
                    AppendFormat(checks, u8"        if ({}.EngineType != 0 && sizeof({}) != Bridge.TypeSize({}.EngineType)) return \"{} size\";\n", b.name, b.name, b.name,
                                 b.name);
                    for (u32 i = 0; i < type.propertyCount; ++i)
                    {
                        const StringView fieldName = NameOf(type.properties[i].name);
                        AppendFormat(out, u8"    [FieldOffset({})] public {} {};\n", b.offsets[i], surface.CSharpName(type.properties[i].type),
                                     Identifier(fieldName));
                        AppendFormat(checks, u8"        if (Marshal.OffsetOf<{}>(\"{}\") != (nint){}) return \"{}.{}\";\n", b.name, fieldName, b.offsets[i],
                                     b.name, fieldName);
                    }
                }
                else
                {
                    // Held whole as bytes, sized for 64-bit (a 32-bit engine's is no larger), in
                    // fields that cover them: a struct with a size and no fields is copied whole by
                    // CoreCLR but not by every ahead-of-time compiler (the web's dropped an Entity's
                    // bytes on the way into a List of tuples).
                    // The widest word that divides the size, so the fields add up to it exactly.
                    const u32 word = type.size % 8 == 0 ? 8u : type.size % 4 == 0 ? 4u : 1u;
                    const StringView wordType = word == 8 ? StringView(u8"ulong") : word == 4 ? StringView(u8"uint") : StringView(u8"byte");
                    for (u32 i = 0; i < type.size / word; ++i)
                        AppendFormat(out, u8"    {} m_held{};\n", wordType, i);
                    AppendFormat(checks, u8"        if ({}.EngineType != 0 && sizeof({}) < Bridge.TypeSize({}.EngineType)) return \"{} size\";\n", b.name, b.name, b.name,
                                 b.name);
                }
                EmitMembers(out, surface, b, leftOut);
                out.Append(StringView(u8"}\n\n"));
                break;
            }
            case Shape::Component:
            {
                // Its entity: what the engine finds the component by, a value C# copies freely.
                AppendFormat(out, u8"public unsafe partial struct {}\n{{\n", b.name);
                AppendFormat(out, u8"    internal static nint EngineType => Types.Get(0x{}ul);\n", HexOf(type.id));
                out.Append(StringView(u8"    readonly Entity m_entity;\n"));
                AppendFormat(out,
                             u8"    /// <summary>Whether its entity has the component: false for one fetched from an entity\n"
                             u8"    /// without it, or whose entity or component has gone since.</summary>\n"
                             u8"    public readonly bool isValid()\n    {{\n        {} copy = this;\n"
                             u8"        return Bridge.ComponentAlive(EngineType, &copy);\n    }}\n",
                             b.name);
                EmitMembers(out, surface, b, leftOut);
                out.Append(StringView(u8"}\n\n"));
                break;
            }
            case Shape::Class:
            {
                AppendFormat(out, u8"public sealed unsafe partial class {} : EngineObject\n{{\n", b.name);
                AppendFormat(out, u8"    internal {}(DotNetValue handle) : base(handle) {{ }}\n", b.name);
                AppendFormat(out, u8"    internal static nint EngineType => Types.Get(0x{}ul);\n", HexOf(type.id));
                EmitMembers(out, surface, b, leftOut);
                out.Append(StringView(u8"}\n\n"));
                break;
            }
            default:
                break;
            }
        }
        // The C# type of each value an engine id names, the wrapper of each class's handle, and the
        // scalars' ids: what the runtime converts a value crossing into C# code it did not
        // generate (a behaviour's fields and handlers) with.
        // Each value type's typed read and write of its bytes: a copy that needs no marshalling data,
        // so it holds compiled ahead of time.
        out.Append(StringView(u8"public static unsafe partial class Types\n{\n"
                              u8"    public static readonly (ulong Id, System.Type Type, System.Func<nint, object> Read, "
                              u8"System.Action<object, nint> Write, int Size)[] Values =\n    {\n"));
        for (const Bound& b : surface.types)
            if (b.shape == Shape::Struct || b.shape == Shape::Opaque || b.shape == Shape::Component)
                AppendFormat(out, u8"        (0x{}ul, typeof({}), static p => *({}*)p, static (o, p) => *({}*)p = ({})o, sizeof({})),\n",
                             HexOf(b.type->id), b.name, b.name, b.name, b.name, b.name);
        out.Append(StringView(u8"    };\n\n    public static EngineObject? Wrap(ulong id, DotNetValue handle) => id switch\n    {\n"));
        for (const Bound& b : surface.types)
            if (b.shape == Shape::Class)
                AppendFormat(out, u8"        0x{}ul => new {}(handle),\n", HexOf(b.type->id), b.name);
        out.Append(StringView(u8"        _ => null,\n    };\n\n"));
        struct ScalarId
        {
            StringView name;
            u64 id;
        };
        const ScalarId scalarIds[] = {{u8"F32", TypeOf<f32>().id}, {u8"F64", TypeOf<f64>().id}, {u8"I8", TypeOf<i8>().id},
                                      {u8"U8", TypeOf<u8>().id},   {u8"I16", TypeOf<i16>().id}, {u8"U16", TypeOf<u16>().id},
                                      {u8"I32", TypeOf<i32>().id}, {u8"U32", TypeOf<u32>().id}, {u8"I64", TypeOf<i64>().id},
                                      {u8"U64", TypeOf<u64>().id}, {u8"Bool", TypeOf<bool>().id}, {u8"Text", TypeOf<String>().id}};
        for (const ScalarId& scalar : scalarIds)
            AppendFormat(out, u8"    public const ulong {}Id = 0x{}ul;\n", scalar.name, HexOf(scalar.id));
        out.Append(StringView(u8"}\n\n"));
        // The layouts C# was built with, against the engine's: the first that differs, or null. A
        // type the running engine has not registered (a host without that domain) is not checked:
        // nothing of it can cross.
        out.Append(StringView(u8"public static unsafe class Layouts\n{\n    public static string? FirstMismatch()\n    {\n"));
        out.Append(checks.AsView());
        out.Append(StringView(u8"        return null;\n    }\n}\n"));
        return out;
    }
}
