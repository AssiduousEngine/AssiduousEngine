// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Direct unit tests for pieces the other suites do not cover: SubresourceStateTracker,
// PersistentResource ping-pong and resource tracking.

#include <doctest/doctest.h>

#include "Core/Prelude.h"

import foundation.core;
import foundation.rhi;
import foundation.rendergraph;

using namespace foundation::core;
using namespace foundation::rendergraph;
namespace rhi = foundation::rhi;

TEST_CASE("rg.persistent: ping-pong swap")
{
    const rhi::TextureHandle a{0x10, 1};
    const rhi::TextureHandle b{0x20, 1};
    const rhi::TextureViewHandle va{0x30, 1};
    const rhi::TextureViewHandle vb{0x40, 1};

    PersistentResource single(a, va);
    CHECK_FALSE(single.IsPingPong());
    CHECK(single.CurrentTexture() == a);
    CHECK(single.PreviousTexture() == a);
    single.Swap();
    CHECK(single.CurrentTexture() == a);

    PersistentResource pp(a, b, va, vb);
    CHECK(pp.IsPingPong());
    CHECK(pp.CurrentTexture() == a);
    CHECK(pp.PreviousTexture() == b);
    pp.Swap();
    CHECK(pp.CurrentTexture() == b);
    CHECK(pp.PreviousTexture() == a);
}

TEST_CASE("rg.resource: tracking + totals from descriptor")
{
    RenderGraphResource res(DefaultAllocator(), u8"gbuffer", RGResourceType::Texture, RGResourceLifetime::Transient);
    res.textureDesc.mipLevelCount = 4;
    res.textureDesc.arrayLayerCount = 6;

    CHECK(res.TotalMipLevels() == 4u); // no GPU texture: from the descriptor
    CHECK(res.TotalArrayLayers() == 6u);

    res.refCount = 3;
    res.firstUsePass = 2;
    res.ResetTracking();
    CHECK(res.refCount == 0);
    CHECK(res.firstUsePass == -1);
    CHECK_FALSE(res.firstWriter.IsValid());
    CHECK_FALSE(res.finalState.HasValue());
}

TEST_CASE("rg.state_tracker: uniform fast path, divergence, collapse")
{
    using RS = rhi::ResourceState;
    SubresourceStateTracker t(DefaultAllocator(), 4, 2, RS::Undefined);
    CHECK(t.IsUniform());
    CHECK(t.GetState(0, 0) == RS::Undefined);

    t.SetState(RGSubresourceRange::All(), RS::ShaderRead);
    CHECK(t.IsUniform());
    CHECK(t.GetState(3, 1) == RS::ShaderRead);

    t.SetState(0, 1, 0, 1, RS::RenderTarget);
    CHECK_FALSE(t.IsUniform());
    CHECK(t.GetState(0, 0) == RS::RenderTarget);
    CHECK(t.GetState(1, 0) == RS::ShaderRead);

    Array<RS> snapshot = t.CopyStates();
    CHECK(snapshot.Size() == 8u);

    t.SetAll(RS::ShaderRead);
    CHECK(t.IsUniform());

    SubresourceStateTracker restored(DefaultAllocator(), 4, 2, RS::Undefined);
    restored.InitFromStates(snapshot, RS::Undefined);
    CHECK_FALSE(restored.IsUniform());
    CHECK(restored.GetState(0, 0) == RS::RenderTarget);

    restored.SetState(0, 1, 0, 1, RS::ShaderRead);
    CHECK(restored.IsUniform());
}

TEST_CASE("rg.allocator: a pass, a resource and a state tracker draw from the allocator they are given")
{
    // What the graph makes comes from the graph's allocator, so its owner sees and bounds it.
    using RS = rhi::ResourceState;
    TrackingAllocator tracking(DefaultAllocator());
    {
        RenderGraphPass pass(tracking, u8"A pass whose name is longer than a short string holds",
                             RGPassType::Render);
        pass.accesses.PushBack(RGResourceAccess{});
        pass.colorTargets.PushBack(RGColorTarget{});
        pass.dependencies.PushBack(PassHandle::Invalid());
        RenderGraphResource resource(tracking,
                                     u8"A resource whose name is longer than a short string holds",
                                     RGResourceType::Texture, RGResourceLifetime::Transient);
        SubresourceStateTracker tracker(tracking, 4, 2, RS::Undefined);
        tracker.SetState(0, 1, 0, 1, RS::RenderTarget); // diverged: per subresource storage
        CHECK(tracking.TotalAllocations() >= 6u);
    }
    CHECK(tracking.LiveAllocations() == 0u);
}
