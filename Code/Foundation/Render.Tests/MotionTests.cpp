// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Motion vectors: the forward pipeline asks for its NO_MOTION variant when nothing in the view
// reads them (no TAA, temporal SSR or SSGI), and always in the colour-only transparent pass,
// which writes none; the G-buffer pass of a view with a temporal effect keeps them.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.shaders;
import foundation.materials;
import foundation.render;

using namespace foundation::core;
using namespace foundation::render;
namespace materials = foundation::materials;
namespace shaders = foundation::shaders;

TEST_CASE("motion: the forward pipeline writes motion only for a view that reads it")
{
    MeshRenderData md;
    RefPtr<materials::Material> opaque = materials::CreatePBR(u8"opaque");
    RefPtr<materials::Material> masked = materials::CreatePBR(u8"masked");
    masked->pipeline.blendMode = materials::BlendMode::Masked;
    RefPtr<materials::Material> blended = materials::CreatePBR(u8"blended");
    blended->pipeline.blendMode = materials::BlendMode::AlphaBlend;

    const auto noMotion = [&](const materials::Material* material, bool needsMotion)
    {
        RenderRecordContext ctx{};
        ctx.needsMotion = needsMotion;
        const materials::PipelineConfig config = MeshRenderer::ConfigFor(md, material, ctx);
        return shaders::HasFlag(config.shaderFlags, shaders::ShaderFlags::NoMotion);
    };

    // A view with a temporal effect: the G-buffer pass writes motion; the transparent pass has
    // no motion target and never does.
    CHECK_FALSE(noMotion(opaque.Get(), true));
    CHECK_FALSE(noMotion(masked.Get(), true));
    CHECK_FALSE(noMotion(nullptr, true)); // the built-in forward
    CHECK(noMotion(blended.Get(), true));

    // A view nothing reads motion in: none, in every pass.
    CHECK(noMotion(opaque.Get(), false));
    CHECK(noMotion(masked.Get(), false));
    CHECK(noMotion(nullptr, false));
    CHECK(noMotion(blended.Get(), false));

    // The flag names its #define, so a stage's variants line can declare it.
    CHECK(shaders::FlagFromName(u8"NO_MOTION") == shaders::ShaderFlags::NoMotion);
}
