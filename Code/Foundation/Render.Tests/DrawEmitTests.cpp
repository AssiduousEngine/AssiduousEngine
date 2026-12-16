// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// EmitDraw with an encoder's DrawEmitState: a run of draws records only what differs from the draw
// before (the pipeline, each bind group with its dynamic offset, the cut-out push, the streams), a
// new pipeline sets everything again, and a fresh state (a new encoder or bundle) starts empty.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.rhi;
import foundation.render;

using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;

namespace
{
    // Counts what a run of draws records.
    class RecordingEncoder final : public rhi::RenderCommandEncoder
    {
    public:
        u32 pipelines = 0;
        u32 groups[4] = {};
        u32 pushes = 0;
        u32 vertexBuffers = 0;
        u32 indexBuffers = 0;
        u32 draws = 0;

        void SetPipeline(rhi::RenderPipelineHandle) override { ++pipelines; }
        void SetBindGroup(u32 index, rhi::BindGroupHandle, Span<const u32>) override { ++groups[index]; }
        void SetPushConstants(rhi::ShaderStage, u32, u32, const void*) override { ++pushes; }
        void SetVertexBuffer(u32, rhi::BufferHandle, u64) override { ++vertexBuffers; }
        void SetIndexBuffer(rhi::BufferHandle, rhi::IndexFormat, u64) override { ++indexBuffers; }
        void Draw(u32, u32, u32, u32) override {}
        void DrawIndexed(u32, u32, u32, i32, u32) override { ++draws; }
        void DrawIndirect(rhi::BufferHandle, u64, u32, u32) override {}
        void DrawIndexedIndirect(rhi::BufferHandle, u64, u32, u32) override {}

        [[nodiscard]] u32 Binds() const noexcept
        {
            return pipelines + groups[0] + groups[1] + groups[2] + groups[3] + pushes +
                   vertexBuffers + indexBuffers;
        }
    };

    template <typename H>
    H Make(u32 index)
    {
        H h;
        h.index = index;
        h.generation = 1;
        return h;
    }

    ResolvedDraw Sphere()
    {
        ResolvedDraw d;
        d.pso = Make<rhi::RenderPipelineHandle>(1);
        d.viewSet = Make<rhi::BindGroupHandle>(10);
        d.viewDynamic = true;
        d.viewOffset = 256;
        d.drawSet = Make<rhi::BindGroupHandle>(11);
        d.drawDynamic = true;
        d.drawOffset = 0;
        d.materialSet = Make<rhi::BindGroupHandle>(12);
        d.clusterSet = Make<rhi::BindGroupHandle>(13);
        d.vertexBuffer0 = Make<rhi::BufferHandle>(20);
        d.vertexBuffer1 = Make<rhi::BufferHandle>(21);
        d.indexBuffer = Make<rhi::BufferHandle>(22);
        d.indexCount = 36;
        return d;
    }
}

TEST_CASE("emit: a run of draws records only what differs from the draw before")
{
    RecordingEncoder enc;
    DrawEmitState state;
    const ResolvedDraw first = Sphere();
    EmitDraw(enc, first, state);
    CHECK(enc.Binds() == 8); // pipeline, four groups, two vertex streams, the index stream
    CHECK(enc.draws == 1);

    // The same draw again: nothing to bind.
    EmitDraw(enc, first, state);
    CHECK(enc.Binds() == 8);
    CHECK(enc.draws == 2);

    // Another object of the same material: its draw group's dynamic offset moves, nothing else.
    ResolvedDraw second = first;
    second.drawOffset = 256;
    EmitDraw(enc, second, state);
    CHECK(enc.groups[1] == 2);
    CHECK(enc.Binds() == 9);

    // Another material on the same pipeline: its group, nothing else.
    ResolvedDraw third = second;
    third.materialSet = Make<rhi::BindGroupHandle>(30);
    EmitDraw(enc, third, state);
    CHECK(enc.groups[2] == 2);
    CHECK(enc.Binds() == 10);

    // A cut-out on the same pipeline is pushed once for its threshold.
    ResolvedDraw cut = third;
    cut.alphaThreshold = 0.5f;
    EmitDraw(enc, cut, state);
    EmitDraw(enc, cut, state);
    CHECK(enc.pushes == 1);
    cut.alphaThreshold = 0.25f;
    EmitDraw(enc, cut, state);
    CHECK(enc.pushes == 2);
    CHECK(enc.draws == 7);
}

TEST_CASE("emit: a new pipeline sets everything again, and a new encoder starts empty")
{
    RecordingEncoder enc;
    DrawEmitState state;
    ResolvedDraw d = Sphere();
    EmitDraw(enc, d, state);
    CHECK(enc.Binds() == 8);

    // Its layout may differ, so nothing bound under the last pipeline is trusted.
    d.pso = Make<rhi::RenderPipelineHandle>(2);
    EmitDraw(enc, d, state);
    CHECK(enc.Binds() == 16);

    // A bundle inherits no bindings: its own state sets them all.
    RecordingEncoder bundle;
    DrawEmitState bundleState;
    EmitDraw(bundle, d, bundleState);
    CHECK(bundle.Binds() == 8);

    // A draw without an index buffer or a pipeline records nothing and leaves the state alone.
    ResolvedDraw empty;
    EmitDraw(bundle, empty, bundleState);
    EmitDraw(bundle, d, bundleState);
    CHECK(bundle.Binds() == 8);
    CHECK(bundle.draws == 2);
}
