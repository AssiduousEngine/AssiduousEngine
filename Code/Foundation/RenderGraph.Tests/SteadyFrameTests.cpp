// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A graph is declared anew every frame. Its records, its state trackers and its transient textures
// and buffers are kept between frames, so a steady frame allocates nothing. Driven on the Null RHI
// so Execute allocates and returns the transients.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.rhi;
import foundation.rhi.null;
import foundation.rendergraph;

using namespace foundation::core;
using namespace foundation::rendergraph;
namespace rhi = foundation::rhi;

namespace
{
    struct Harness
    {
        rhi::null::NullDevice device{DefaultAllocator()};
        rhi::TextureHandle backbuffer{};
        rhi::TextureViewHandle backbufferView{};
        rhi::CommandPool* pool = nullptr;
        rhi::CommandEncoder* encoder = nullptr;

        bool Init()
        {
            if (!device
                     .CreateTexture(
                         rhi::TextureDesc::RenderTarget(rhi::TextureFormat::BGRA8Unorm, 64, 64),
                         backbuffer)
                     .IsOk())
            {
                return false;
            }
            rhi::TextureViewDesc viewDesc{};
            viewDesc.format = rhi::TextureFormat::BGRA8Unorm;
            if (!device.CreateTextureView(backbuffer, viewDesc, backbufferView).IsOk())
            {
                return false;
            }
            if (!device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk())
            {
                return false;
            }
            return pool->CreateEncoder(encoder).IsOk();
        }

        ~Harness()
        {
            if (pool)
            {
                device.DestroyCommandPool(pool);
            }
            if (backbufferView)
            {
                device.DestroyTextureView(backbufferView);
            }
            if (backbuffer)
            {
                device.DestroyTexture(backbuffer);
            }
        }
    };

    // A compute pass filling a transient buffer, a pass drawing into a transient target from it, and
    // one drawing that to the backbuffer. `compiled` sees the frame once its transients are
    // allocated, before the graph records and hands them back.
    template <typename Compiled>
    bool RunFrame(RenderGraph& graph, Harness& h, i32 slot, Compiled&& compiled)
    {
        graph.SetOutputSize(64, 64);
        graph.BeginFrame(slot);
        const RGHandle data =
            graph.CreateTransientBuffer(u8"Data", RGBufferDesc{256, rhi::BufferUsage::Storage});
        const RGHandle target =
            graph.CreateTransient(u8"Target", RGTextureDesc(rhi::TextureFormat::RGBA8Unorm, 64, 64));
        const RGHandle backbuffer = graph.ImportTarget(u8"Backbuffer", h.backbuffer,
                                                       h.backbufferView, rhi::ResourceState::Present);
        graph.AddComputePass(u8"Fill",
                             [&](PassBuilder& b)
                             {
                                 b.WriteStorage(data);
                                 b.SetComputeExecute([](rhi::ComputePassEncoder&) {});
                             });
        graph.AddRenderPass(u8"Draw",
                            [&](PassBuilder& b)
                            {
                                b.ReadBuffer(data);
                                b.SetColorTarget(0, target, rhi::LoadOp::Clear, rhi::StoreOp::Store);
                                b.SetExecute([](rhi::RenderPassEncoder&) {});
                            });
        graph.AddRenderPass(u8"Present",
                            [&](PassBuilder& b)
                            {
                                b.ReadTexture(target);
                                b.SetColorTarget(0, backbuffer, rhi::LoadOp::Clear,
                                                 rhi::StoreOp::Store);
                                b.NeverCull();
                                b.SetExecute([](rhi::RenderPassEncoder&) {});
                            });
        bool ok = graph.Compile().IsOk();
        compiled(graph, data);
        ok = graph.Execute(h.encoder).IsOk() && ok;
        graph.EndFrame();
        return ok;
    }

    void Nothing(RenderGraph&, RGHandle) {}
}

TEST_CASE("rg.steady: a steady frame allocates nothing from the graph's allocator")
{
    Harness h;
    REQUIRE(h.Init());
    TrackingAllocator tracking(DefaultAllocator());
    {
        RenderGraph graph(tracking, &h.device);
        for (i32 i = 0; i < 4; ++i)
        {
            REQUIRE(RunFrame(graph, h, i % 2, Nothing));
        }

        const u64 before = tracking.TotalAllocations();
        REQUIRE(RunFrame(graph, h, 0, Nothing));
        CHECK(tracking.TotalAllocations() == before);
    }
    CHECK(tracking.LiveAllocations() == 0u);
}

TEST_CASE("rg.steady: a transient buffer is the same GPU buffer the next frame")
{
    Harness h;
    REQUIRE(h.Init());
    RenderGraph graph(DefaultAllocator(), &h.device);
    rhi::BufferHandle first{};
    rhi::BufferHandle second{};
    REQUIRE(RunFrame(graph, h, 0,
                     [&](RenderGraph& g, RGHandle data) { first = g.GetBuffer(data); }));
    REQUIRE(RunFrame(graph, h, 1,
                     [&](RenderGraph& g, RGHandle data) { second = g.GetBuffer(data); }));
    CHECK(first.IsValid());
    CHECK(second == first);
}

TEST_CASE("rg.steady: a state tracker used again starts as a new one")
{
    // The solver keeps its trackers between frames. One that tracked a texture whose layers
    // disagreed starts the next frame's texture with its size and one state throughout.
    using RS = rhi::ResourceState;
    BarrierSolver solver(DefaultAllocator());
    RenderGraphResource cascades(DefaultAllocator(), u8"Cascades", RGResourceType::Texture,
                                 RGResourceLifetime::Imported);
    cascades.texture.index = 9001; // made-up handles: the solver only keys on them
    cascades.texture.generation = 1;
    cascades.textureLayerCount = 4;
    RenderGraphResource* first[] = {&cascades};
    solver.Reset(Span<RenderGraphResource* const>{first, 1});
    SubresourceStateTracker* tracker = solver.GetTextureTracker(cascades.texture);
    REQUIRE(tracker != nullptr);
    tracker->SetState(0, 1, 1, 1, RS::RenderTarget);
    REQUIRE_FALSE(tracker->IsUniform());

    RenderGraphResource color(DefaultAllocator(), u8"Color", RGResourceType::Texture,
                              RGResourceLifetime::Transient);
    color.texture.index = 9002;
    color.texture.generation = 1;
    color.textureMipCount = 2;
    RenderGraphResource* next[] = {&color};
    solver.Reset(Span<RenderGraphResource* const>{next, 1});

    SubresourceStateTracker* reused = solver.GetTextureTracker(color.texture);
    CHECK(reused == tracker);
    CHECK(solver.GetTextureTracker(cascades.texture) == nullptr);
    CHECK(reused->IsUniform());
    CHECK(reused->UniformState() == RS::Undefined);
    CHECK(reused->MipCount() == 2u);
    CHECK(reused->LayerCount() == 1u);
}
