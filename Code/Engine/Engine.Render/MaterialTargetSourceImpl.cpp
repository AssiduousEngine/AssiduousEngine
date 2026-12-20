// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Out-of-line MaterialTargetSource (see MaterialTargetSource.cppm).

module;
#include "Core/Prelude.h"

module engine.render;

import foundation.core;
import foundation.scene;
import foundation.materials;
import foundation.propertyanimation;

using namespace foundation::core;

namespace engine::render
{
    namespace
    {
        namespace materials = foundation::materials;
        namespace scene = foundation::scene;

        // The slot a target's name gives ("0"); false for a name that is not one.
        [[nodiscard]] bool ParseSlot(StringView text, i32& slot)
        {
            if (text.IsEmpty() || text.Size() > 4)
            {
                return false;
            }
            i32 value = 0;
            for (usize i = 0; i < text.Size(); ++i)
            {
                const utf8char c = text[i];
                if (c < u8'0' || c > u8'9')
                {
                    return false;
                }
                value = value * 10 + static_cast<i32>(c - u8'0');
            }
            slot = value;
            return true;
        }

        // The property a track names, on the material the entity draws the target's slot with.
        struct Found
        {
            MeshComponentManager* meshes = nullptr;
            i32 slot = 0;
            const materials::MaterialPropertyDef* property = nullptr;
            propanim::TrackValueKind kind = propanim::TrackValueKind::Float;
            Float4 own{0.0f, 0.0f, 0.0f, 0.0f};
        };

        [[nodiscard]] bool FindProperty(const propanim::TrackTarget& target, scene::EntityHandle entity, Found& out)
        {
            out.meshes = static_cast<MeshComponentManager*>(target.object);
            if (out.meshes == nullptr || !ParseSlot(target.name.AsView(), out.slot))
            {
                return false;
            }
            const materials::Material* material = out.meshes->MaterialIn(entity, out.slot);
            if (material == nullptr)
            {
                return false;
            }
            out.property = material->FindUniformDefault(target.binding.key.AsView(), out.own);
            if (out.property == nullptr)
            {
                return false;
            }
            const Optional<propanim::TrackValueKind> kind = MaterialTrackKind(out.property->type);
            if (!kind.HasValue())
            {
                return false;
            }
            out.kind = kind.Value();
            return true;
        }

        [[nodiscard]] Variant ToVariant(propanim::TrackValueKind kind, Float4 v)
        {
            switch (kind)
            {
            case propanim::TrackValueKind::Float:
                return Variant::From(v.x);
            case propanim::TrackValueKind::Float3:
                return Variant::From(Float3{v.x, v.y, v.z});
            case propanim::TrackValueKind::Color:
                return Variant::From(Color{v.x, v.y, v.z, v.w});
            case propanim::TrackValueKind::Quat:
                break;
            }
            return Variant{};
        }

        // The value's four channels, when it is of `kind`.
        [[nodiscard]] bool FromVariant(propanim::TrackValueKind kind, const Variant& value, Float4& out)
        {
            switch (kind)
            {
            case propanim::TrackValueKind::Float:
                if (!value.Is<f32>())
                    return false;
                out = Float4{value.Get<f32>(), 0.0f, 0.0f, 0.0f};
                return true;
            case propanim::TrackValueKind::Float3:
            {
                if (!value.Is<Float3>())
                    return false;
                const Float3 v = value.Get<Float3>();
                out = Float4{v.x, v.y, v.z, 0.0f};
                return true;
            }
            case propanim::TrackValueKind::Color:
            {
                if (!value.Is<Color>())
                    return false;
                const Color c = value.Get<Color>();
                out = Float4{c.r, c.g, c.b, c.a};
                return true;
            }
            case propanim::TrackValueKind::Quat:
                break;
            }
            return false;
        }

        [[nodiscard]] u32 ChannelCount(materials::MaterialPropertyType type) noexcept
        {
            switch (type)
            {
            case materials::MaterialPropertyType::Float:
                return 1;
            case materials::MaterialPropertyType::Float2:
                return 2;
            case materials::MaterialPropertyType::Float3:
                return 3;
            default:
                return 4;
            }
        }

        [[nodiscard]] bool SameChannels(Float4 a, Float4 b, u32 count) noexcept
        {
            return a.x == b.x && (count < 2 || a.y == b.y) && (count < 3 || a.z == b.z) && (count < 4 || a.w == b.w);
        }

        void Offer(StringView path, const materials::MaterialPropertyDef& property, Array<propanim::PropertyTargetProperty>& out)
        {
            const Optional<propanim::TrackValueKind> kind =
                property.IsUniform() ? MaterialTrackKind(property.type) : Optional<propanim::TrackValueKind>{};
            if (kind.HasValue())
            {
                out.PushBack(propanim::PropertyTargetProperty{String(path), kind.Value()});
            }
        }
    }

    Optional<propanim::TrackValueKind> MaterialTrackKind(foundation::materials::MaterialPropertyType type) noexcept
    {
        using Type = foundation::materials::MaterialPropertyType;
        switch (type)
        {
        case Type::Float:
            return propanim::TrackValueKind::Float;
        case Type::Float2:
        case Type::Float3:
            return propanim::TrackValueKind::Float3;
        case Type::Float4:
        case Type::Color:
        case Type::ColorHdr:
            return propanim::TrackValueKind::Color;
        default:
            return {};
        }
    }

    bool MaterialTargetSource::Resolve(scene::Scene& scene, StringView target, propanim::TrackTarget& out) const
    {
        i32 slot = 0;
        MeshComponentManager* meshes = scene.GetSystem<MeshComponentManager>();
        if (meshes == nullptr || !ParseSlot(target, slot))
        {
            return false;
        }
        out.object = meshes;
        out.type = nullptr;
        return true;
    }

    void MaterialTargetSource::Bind(propanim::TrackTarget& target, StringView propertyPath) const
    {
        target.binding = propanim::PropertyBinding{};
        if (!propertyPath.IsEmpty())
        {
            target.binding.key = String(propertyPath);
        }
    }

    Variant MaterialTargetSource::Read(scene::Scene& scene, const propanim::TrackTarget& target, scene::EntityHandle entity) const
    {
        (void)scene;
        Found found;
        if (!FindProperty(target, entity, found))
        {
            return Variant{};
        }
        Float4 value = found.own;
        const MeshComponent* mesh = found.meshes->Get(entity);
        if (mesh != nullptr)
        {
            Float4 set{};
            if (mesh->FindMaterialProperty(static_cast<u32>(found.slot), target.binding.key.AsView(), set))
            {
                value = set;
            }
        }
        return ToVariant(found.kind, value);
    }

    bool MaterialTargetSource::Write(scene::Scene& scene, const propanim::TrackTarget& target, scene::EntityHandle entity,
                                     const Variant& value) const
    {
        (void)scene;
        Found found;
        Float4 channels{};
        if (!FindProperty(target, entity, found) || !FromVariant(found.kind, value, channels))
        {
            return false;
        }
        MeshComponent* mesh = found.meshes->Edit(entity);
        if (mesh == nullptr)
        {
            return false;
        }
        // The material's own value is no override: clearing it leaves the mesh drawing with the
        // shared material again.
        if (SameChannels(channels, found.own, ChannelCount(found.property->type)))
        {
            (void)mesh->ClearMaterialProperty(static_cast<u32>(found.slot), target.binding.key.AsView());
            return true;
        }
        mesh->SetMaterialProperty(static_cast<u32>(found.slot), target.binding.key.AsView(), channels, found.property->size);
        return true;
    }

    void MaterialTargetSource::Targets(scene::Scene& scene, scene::EntityHandle entity, Array<propanim::PropertyTargetInfo>& out) const
    {
        const MeshComponentManager* meshes = scene.GetSystem<MeshComponentManager>();
        const MeshComponent* mesh = meshes != nullptr ? meshes->Get(entity) : nullptr;
        if (mesh == nullptr)
        {
            return;
        }
        for (usize i = 0; i < mesh->materials.Size(); ++i)
        {
            const materials::Material* material = mesh->materials[i].Get();
            if (material == nullptr)
            {
                continue;
            }
            propanim::PropertyTargetInfo info;
            info.name = Format(u8"{}", i);
            for (const materials::MaterialPropertyDef& property : material->Properties())
            {
                Offer(property.name, property, info.properties);
            }
            for (const materials::MaterialEffectGroup& group : material->EffectGroups())
            {
                for (const materials::MaterialPropertyDef& property : group.properties)
                {
                    const String path = Format(u8"{}.{}", group.name, property.name);
                    Offer(path.AsView(), property, info.properties);
                }
            }
            out.PushBack(Move(info));
        }
    }

    void RegisterRenderPropertyTargets()
    {
        // Replaces itself when called again, so a host that composes twice changes nothing.
        static const MaterialTargetSource kSource;
        propanim::RegisterPropertyTargetSource(kSource);
    }
}
