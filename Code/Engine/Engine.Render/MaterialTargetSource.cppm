// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The properties of an entity's mesh materials, for property tracks: a track's target is the
// material slot ("0"), its path the property's name as the material editor shows it
// (`EmissiveColor`, `Roughness`, an effect's `Wind.Strength`), so a clip or a sequence animates a
// mesh's material beside its transform, a custom shader's properties included.
//
// The writes go through the mesh's own overrides (MeshComponent::SetMaterialProperty), so the
// material, shared by every mesh that uses it, stays as authored; a value written back to the
// material's own (a restoring finish puts back what it read) clears the override.
//
// A property's kind comes from its declaration: a float animates as a float, a Float2 or a Float3
// as a Float3 (a Float2 in x and y), a Float4 or a colour as a colour, an HDR colour with its
// intensity in alpha. Textures, samplers, integers and matrices are not offered.

module;

#include "Core/Prelude.h"

export module engine.render:material_targets;

import foundation.core;
import foundation.scene;
import foundation.materials;
import foundation.propertyanimation;
import :components;

using namespace foundation::core;

export namespace engine::render
{
    namespace propanim = foundation::propertyanimation;

    // The name a track saves as its source.
    inline constexpr StringView kMaterialTargetSource = u8"material";

    // The kind a property of `type` animates as; empty for one that does not.
    [[nodiscard]] Optional<propanim::TrackValueKind> MaterialTrackKind(foundation::materials::MaterialPropertyType type) noexcept;

    class MaterialTargetSource final : public propanim::PropertyTargetSource
    {
    public:
        [[nodiscard]] StringView Id() const noexcept override { return kMaterialTargetSource; }
        [[nodiscard]] bool NeedsEntity() const noexcept override { return true; }
        [[nodiscard]] bool Resolve(foundation::scene::Scene& scene, StringView target, propanim::TrackTarget& out) const override;
        // By name: which properties there are depends on each entity's material, so the name is
        // looked up on every read and write.
        void Bind(propanim::TrackTarget& target, StringView propertyPath) const override;
        [[nodiscard]] Variant Read(foundation::scene::Scene& scene, const propanim::TrackTarget& target,
                                   foundation::scene::EntityHandle entity) const override;
        bool Write(foundation::scene::Scene& scene, const propanim::TrackTarget& target, foundation::scene::EntityHandle entity,
                   const Variant& value) const override;
        // One target per material slot of the entity's mesh, each listing its material's
        // properties a track can key.
        void Targets(foundation::scene::Scene& scene, foundation::scene::EntityHandle entity,
                     Array<propanim::PropertyTargetInfo>& out) const override;
    };

    // Registers the render domain's track sources (the material one). Idempotent.
    void RegisterRenderPropertyTargets();
}
