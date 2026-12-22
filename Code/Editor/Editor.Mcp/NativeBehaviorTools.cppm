// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor::Mcp - :native_behavior_tools partition
//
// native_behavior_list: the native behavior classes this host knows (registered by the project's
// plugins), each as the cook reads it (its kind, properties with their defaults, and handlers, or
// why it would not cook), by the name a scene or the run behavior names it with (language native).

module;
#include "Core/Prelude.h"

export module editor.mcp:native_behavior_tools;

import foundation.core;
import foundation.json;
import foundation.mcp;
import foundation.script;
import foundation.script.resource;
import editor.project; // EditorRootAllocator
import script.pipeline;

using namespace foundation::core;
using foundation::json::JsonValue;

namespace editor::mcp::detail
{
    [[nodiscard]] inline StringView PropertyTypeName(foundation::script::BehaviorPropertyType type)
    {
        using foundation::script::BehaviorPropertyType;
        switch (type)
        {
        case BehaviorPropertyType::Float: return u8"float";
        case BehaviorPropertyType::Int: return u8"int";
        case BehaviorPropertyType::Bool: return u8"bool";
        case BehaviorPropertyType::String: return u8"string";
        case BehaviorPropertyType::Color: return u8"color";
        case BehaviorPropertyType::Vec3: return u8"vec3";
        case BehaviorPropertyType::Entity: return u8"entity";
        case BehaviorPropertyType::Asset: return u8"asset";
        case BehaviorPropertyType::None:
        default: return u8"none";
        }
    }
}

export namespace editor::mcp
{
    inline void RegisterNativeBehaviorTools(foundation::mcp::McpServer& server)
    {
        using foundation::mcp::SchemaBuilder;
        using foundation::mcp::ToolResult;

        server.RegisterTool(
            u8"native_behavior_list",
            u8"LIST the native behavior classes (C++ classes a project's plugin registers, deriving from "
            u8"RunBehavior, SceneBehavior or EntityBehavior): each one's className (its qualified name, the "
            u8"key behavior_add and the run behavior name it by, with language native), name, kind, "
            u8"properties (the fields it marks behaviorProperty: name, type, default) and handlers (its "
            u8"on<Name> methods), as the cook reads it, or `error` when it would not cook. The cook builds "
            u8"every one; nothing needs making for it.",
            SchemaBuilder().Build(), foundation::mcp::ToolAnnotations::ReadOnly(),
            [](const JsonValue&) -> ToolResult
            {
                JsonValue classes = JsonValue::MakeArray();
                for (const TypeInfo* type : GlobalTypeRegistry().All())
                {
                    if (pipeline::NativeBehaviorKindOf(*type) == foundation::script::BehaviorKind::None)
                    {
                        continue;
                    }
                    foundation::script::BehaviorClassSource harvested;
                    String why;
                    const bool cooks = pipeline::HarvestNativeBehaviorClass(*type, editor::EditorRootAllocator(), harvested, why);
                    if (cooks && harvested.className.IsEmpty())
                    {
                        continue;
                    }
                    const String className = Format(u8"{}::{}", StringView(reinterpret_cast<const utf8char*>(type->namespaceName)),
                                                    StringView(reinterpret_cast<const utf8char*>(type->name)));
                    JsonValue entry = JsonValue::MakeObject();
                    entry.Set(u8"className", JsonValue::MakeString(className));
                    entry.Set(u8"name", JsonValue::MakeString(String(StringView(reinterpret_cast<const utf8char*>(type->name)))));
                    entry.Set(u8"kind", JsonValue::MakeString(String(foundation::script::BehaviorKinds::TypeName(pipeline::NativeBehaviorKindOf(*type)))));
                    if (!cooks)
                    {
                        entry.Set(u8"error", JsonValue::MakeString(why));
                    }
                    JsonValue properties = JsonValue::MakeArray();
                    for (const foundation::script::BehaviorProperty& property : harvested.properties)
                    {
                        JsonValue p = JsonValue::MakeObject();
                        p.Set(u8"name", JsonValue::MakeString(property.name));
                        p.Set(u8"type", JsonValue::MakeString(String(detail::PropertyTypeName(property.type))));
                        if (property.type == foundation::script::BehaviorPropertyType::Float ||
                            property.type == foundation::script::BehaviorPropertyType::Int)
                        {
                            p.Set(u8"default", JsonValue::MakeNumber(property.defaultValue.number));
                        }
                        else if (property.type == foundation::script::BehaviorPropertyType::Bool)
                        {
                            p.Set(u8"default", JsonValue::MakeBool(property.defaultValue.boolean));
                        }
                        else if (property.type == foundation::script::BehaviorPropertyType::String)
                        {
                            p.Set(u8"default", JsonValue::MakeString(property.defaultValue.text));
                        }
                        if (!property.assetType.IsEmpty())
                        {
                            p.Set(u8"assetType", JsonValue::MakeString(property.assetType));
                        }
                        properties.Add(Move(p));
                    }
                    entry.Set(u8"properties", Move(properties));
                    JsonValue handlers = JsonValue::MakeArray();
                    for (const String& handler : harvested.handlers)
                    {
                        handlers.Add(JsonValue::MakeString(handler));
                    }
                    entry.Set(u8"handlers", Move(handlers));
                    classes.Add(Move(entry));
                }
                JsonValue result = JsonValue::MakeObject();
                result.Set(u8"classes", Move(classes));
                return result;
            });
    }
}
