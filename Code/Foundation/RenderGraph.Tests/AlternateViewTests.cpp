// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A colour target drawn through its sRGB or UNORM twin view: an imported one through the view its
// owner gave, a transient made with an alternate format through a view made for the frame.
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
    // The null encoder, noting the first colour attachment's view of each render pass begun.
    class RecordingEncoder final : public rhi::null::NullCommandEncoder
    {
    public:
        Array<rhi::TextureViewHandle> passViews;

        rhi::RenderPassEncoder* BeginRenderPass(const rhi::RenderPassDesc& desc) override
        {
            passViews.PushBack(desc.colorAttachments.Size() > 0 ? desc.colorAttachments[0].view
                                                                 : rhi::TextureViewHandle{});
            return NullCommandEncoder::BeginRenderPass(desc);
        }
    };
}

TEST_CASE("rg.alternate view: a pass draws through a target's twin view")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::TextureDesc backDesc =
        rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8Unorm, 64, 64);
    backDesc.alternateViewFormat = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::TextureHandle back{};
    REQUIRE(device.CreateTexture(backDesc, back).IsOk());
    rhi::TextureViewDesc ownDesc{};
    ownDesc.format = rhi::TextureFormat::RGBA8Unorm;
    rhi::TextureViewHandle backView{};
    REQUIRE(device.CreateTextureView(back, ownDesc, backView).IsOk());
    rhi::TextureViewDesc twinDesc{};
    twinDesc.format = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::TextureViewHandle twin{};
    REQUIRE(device.CreateTextureView(back, twinDesc, twin).IsOk());

    RenderGraph graph(DefaultAllocator(), &device);
    graph.SetOutputSize(64, 64);
    graph.BeginFrame(0);
    const RGHandle backbuffer =
        graph.ImportTarget(u8"Backbuffer", back, backView, rhi::ResourceState::Present);
    CHECK_FALSE(graph.HasAlternateView(backbuffer));
    graph.SetAlternateView(backbuffer, twin);
    CHECK(graph.HasAlternateView(backbuffer));

    const RGHandle plain = graph.CreateTransient(
        u8"Plain", RGTextureDesc(rhi::TextureFormat::RGBA8UnormSrgb, 64, 64));
    RGTextureDesc twinned(rhi::TextureFormat::RGBA8UnormSrgb, 64, 64);
    twinned.alternateViewFormat = rhi::TextureFormat::RGBA8Unorm;
    const RGHandle scene = graph.CreateTransient(u8"Scene", twinned);
    CHECK_FALSE(graph.HasAlternateView(plain));
    CHECK(graph.HasAlternateView(scene));

    rhi::TextureViewHandle sceneOwn{};
    rhi::TextureViewHandle sceneTwin{};
    graph.AddRenderPass(u8"Scene",
                        [&](PassBuilder& b)
                        {
                            b.SetColorTarget(0, scene, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                             rhi::ClearColor::Black(), {}, true);
                            b.SetExecute(
                                [&](rhi::RenderPassEncoder&)
                                {
                                    sceneOwn = graph.GetTextureView(scene);
                                    sceneTwin = graph.GetAlternateView(scene);
                                });
                        });
    graph.AddRenderPass(u8"Present",
                        [&](PassBuilder& b)
                        {
                            b.ReadTexture(scene);
                            b.SetColorTarget(0, backbuffer, rhi::LoadOp::Load, rhi::StoreOp::Store,
                                             rhi::ClearColor::Black(), {}, true);
                            b.NeverCull();
                            b.SetExecute([](rhi::RenderPassEncoder&) {});
                        });

    RecordingEncoder encoder;
    CHECK(graph.Execute(&encoder).IsOk());
    graph.EndFrame();

    REQUIRE(encoder.passViews.Size() == 2);
    CHECK(sceneTwin.IsValid());
    CHECK(sceneOwn != sceneTwin);
    CHECK(encoder.passViews[0] == sceneTwin);
    CHECK(encoder.passViews[1] == twin);

    device.DestroyTextureView(twin);
    device.DestroyTextureView(backView);
    device.DestroyTexture(back);
}
