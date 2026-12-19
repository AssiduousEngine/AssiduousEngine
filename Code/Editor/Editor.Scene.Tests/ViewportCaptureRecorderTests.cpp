// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// A viewport capture holds no frame of the page's: it reads its copy back once the frame's fence
// says the GPU has run it, and writes the PNG off the page's thread.
#include "Core/Prelude.h"
#include <doctest/doctest.h>

import foundation.core;
import foundation.rhi;
import foundation.rhi.null;
import editor.scene;

using namespace foundation::core;
namespace rhi = foundation::rhi;

namespace
{
    // A device, a render target and an open encoder on it, the fence a frame signals.
    struct CaptureBed
    {
        rhi::null::NullDevice device{DefaultAllocator()};
        rhi::TextureHandle target{};
        rhi::CommandPool* pool = nullptr;
        rhi::CommandEncoder* encoder = nullptr;
        rhi::Fence* fence = nullptr;

        CaptureBed()
        {
            REQUIRE(device.CreateTexture(rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8Unorm, 8, 4), target).IsOk());
            REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk());
            REQUIRE(pool->CreateEncoder(encoder).IsOk());
            REQUIRE(device.CreateFence(0, fence).IsOk());
        }

        ~CaptureBed()
        {
            pool->DestroyEncoder(encoder);
            device.DestroyCommandPool(pool);
            device.DestroyFence(fence);
            device.DestroyTexture(target);
        }

        CaptureBed(const CaptureBed&) = delete;
        CaptureBed& operator=(const CaptureBed&) = delete;

        // The frame submitted: the null queue runs it at once and signals `value`.
        void Submit(u64 value)
        {
            rhi::CommandBuffer* buffers[] = {encoder->Finish()};
            device.GetQueue(rhi::QueueType::Graphics, 0)->Submit(Span<rhi::CommandBuffer* const>(buffers, 1), fence, value);
        }
    };

    void Remove(StringView path) { (void)FileDelete(path); }
}

TEST_CASE("viewport capture: a capture waits for its frame's fence without holding the update")
{
    CaptureBed bed;
    const String path(u8"viewport_capture_recorder_probe.png");
    Remove(path.AsView());
    editor::ViewportCaptureRecorder recorder;
    recorder.Request(path.AsView());
    recorder.Record(&bed.device, bed.encoder, bed.target, rhi::TextureFormat::RGBA8Unorm, 8, 4,
                    rhi::ResourceState::ShaderRead, bed.fence, 1);
    CHECK_FALSE(recorder.Armed());
    REQUIRE(recorder.Recorded());

    // The GPU is still on the frame: the update goes on, and the request waits.
    recorder.Complete(&bed.device, DefaultAllocator());
    recorder.Complete(&bed.device, DefaultAllocator());
    CHECK(recorder.Recorded()); // the copy is not read before its frame is done
    CHECK(recorder.State().state == editor::ViewportCaptureState::Pending);

    // The frame done: the copy is read back and the file written by a worker, which the updates
    // after it see settle.
    bed.Submit(1);
    recorder.Complete(&bed.device, DefaultAllocator());
    CHECK_FALSE(recorder.Recorded());
    for (u32 tries = 0; tries < 10000 && recorder.State().state == editor::ViewportCaptureState::Pending; ++tries)
    {
        recorder.Complete(&bed.device, DefaultAllocator());
        SleepMilliseconds(1);
    }
    CHECK(recorder.State().state == editor::ViewportCaptureState::Written);
    CHECK(recorder.State().width == 8u);
    CHECK(recorder.State().height == 4u);
    CHECK(FileExists(path.AsView()));

    recorder.Finish(&bed.device, DefaultAllocator());
    recorder.Release(&bed.device);
    Remove(path.AsView());
}

TEST_CASE("viewport capture: an older write does not settle a newer request")
{
    CaptureBed bed;
    const String first(u8"viewport_capture_recorder_first.png");
    const String second(u8"viewport_capture_recorder_second.png");
    editor::ViewportCaptureRecorder recorder;
    recorder.Request(first.AsView());
    recorder.Record(&bed.device, bed.encoder, bed.target, rhi::TextureFormat::RGBA8Unorm, 8, 4,
                    rhi::ResourceState::ShaderRead, bed.fence, 1);
    bed.Submit(1);
    recorder.Complete(&bed.device, DefaultAllocator()); // read back; the write is a worker's
    recorder.Request(second.AsView());
    recorder.Finish(&bed.device, DefaultAllocator()); // the first write done
    CHECK(recorder.State().state == editor::ViewportCaptureState::Pending);
    CHECK(recorder.State().path == second);

    recorder.Release(&bed.device);
    Remove(first.AsView());
}
