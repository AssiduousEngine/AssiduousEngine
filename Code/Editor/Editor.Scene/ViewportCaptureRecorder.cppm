// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// Editor::Scene - :viewport_capture partition.
//
// ViewportCaptureRecorder: a page's viewport capture, the steps every capturing page takes: Request
// arms it, Record copies the composed colour target once the page's frame is fully drawn (from
// OnAfterSceneRender), and Complete, called every update, reads the copy back once the GPU has run
// that frame and writes the PNG off the page's thread. The scene page and the Game page both
// capture through one of these; State says where the latest request stands (viewport_screenshot
// and pie_screenshot read it).
//
// NOTHING WAITS ON THE PAGE'S THREAD. A capture once waited for the whole GPU and wrote its PNG
// inside the update, which held a running game for that long: a loop of screenshots showed a fast
// emitter's particles bunched up per held frame. The frame's own fence says when its copy is done,
// and the encoding and the file are a worker's.
module;
#include "Core/Prelude.h"

export module editor.scene:viewport_capture;

import foundation.core;
import foundation.rhi;
import foundation.image;
import foundation.rhi.capture; // ScreenshotCapture
import :scene_page_interface; // ViewportCapture

using namespace foundation::core;

export namespace editor
{
    class ViewportCaptureRecorder
    {
    public:
        ViewportCaptureRecorder() = default;
        ViewportCaptureRecorder(const ViewportCaptureRecorder&) = delete;
        ViewportCaptureRecorder& operator=(const ViewportCaptureRecorder&) = delete;
        ~ViewportCaptureRecorder() { JoinWriter(); }

        /// The latest request.
        [[nodiscard]] const ViewportCapture& State() const noexcept { return m_state; }
        /// Whether a request is waiting for the next rendered frame.
        [[nodiscard]] bool Armed() const noexcept { return m_screenshot.Armed(); }
        /// Whether a copy is recorded and waits for the GPU to run its frame before it is read.
        [[nodiscard]] bool Recorded() const noexcept { return m_screenshot.Recorded(); }

        /// Arms the next Record to write `path`, replacing a pending request.
        void Request(StringView path)
        {
            ++m_request;
            m_state = ViewportCapture{};
            m_state.state = ViewportCaptureState::Pending;
            m_state.path = String(path);
            m_screenshot.Request(path);
        }

        /// Records the copy of `target` (in `targetState`, where it is left) when a request is
        /// armed; a failure to record is the request's failure, logged by the capture. The PNG is
        /// what was drawn, never resampled; `renderWidth` x `renderHeight` names the resolution
        /// the content plays at when the view drew it scaled (reported beside the written size).
        /// `fence` and `fenceValue` are what the frame signals once the GPU has run it (the
        /// FrameContext's); without a fence the read waits for the whole GPU.
        void Record(foundation::rhi::Device* device, foundation::rhi::CommandEncoder* encoder,
                    foundation::rhi::TextureHandle target, foundation::rhi::TextureFormat format,
                    u32 width, u32 height, foundation::rhi::ResourceState targetState,
                    foundation::rhi::Fence* fence, u64 fenceValue, u32 originX = 0,
                    u32 originY = 0, u32 renderWidth = 0, u32 renderHeight = 0)
        {
            // A copy still in flight holds the readback: this request waits for a frame after it.
            if (!m_screenshot.Armed() || m_screenshot.Recorded() || device == nullptr || encoder == nullptr)
            {
                return;
            }
            const bool scaled = renderWidth > 0 && renderHeight > 0 &&
                                (renderWidth != width || renderHeight != height);
            m_state.renderWidth = scaled ? renderWidth : 0;
            m_state.renderHeight = scaled ? renderHeight : 0;
            m_fence = fence;
            m_fenceValue = fenceValue;
            if (!m_screenshot.Record(*device, *encoder, target, format, width, height, targetState, originX,
                                     originY))
            {
                m_state.state = ViewportCaptureState::Failed; // logged by the capture
            }
        }

        /// Called every update: reads a recorded copy back once the GPU has run its frame, hands
        /// the PNG to a worker, and settles the request when the worker is done. Never waits.
        void Complete(foundation::rhi::Device* device, IAllocator& allocator)
        {
            Settle(false);
            if (!m_screenshot.Recorded() || device == nullptr)
            {
                return;
            }
            if (m_fence != nullptr)
            {
                if (m_fence->CompletedValue() < m_fenceValue)
                {
                    return; // the GPU is still on that frame: next update
                }
            }
            else
            {
                device->WaitIdle();
            }
            Read(*device, allocator);
        }

        /// Completes whatever is in flight now, waiting for the GPU and the worker: a page
        /// closing, before its readback buffer goes.
        void Finish(foundation::rhi::Device* device, IAllocator& allocator)
        {
            if (m_screenshot.Recorded() && device != nullptr)
            {
                device->WaitIdle();
                Read(*device, allocator);
            }
            Settle(true);
        }

        /// Drops the readback buffer; the page calls it on close, after Finish, while the device
        /// lives.
        void Release(foundation::rhi::Device* device)
        {
            if (device != nullptr)
            {
                m_screenshot.Release(*device);
            }
        }

    private:
        void Read(foundation::rhi::Device& device, IAllocator& allocator)
        {
            foundation::image::Image image;
            if (!m_screenshot.ReadPixels(device, allocator, image).IsOk())
            {
                m_state.state = ViewportCaptureState::Failed;
                return;
            }
            Settle(true); // one write at a time: a later capture's waits for the earlier one's file
            m_written = Move(image);
            m_writtenPath = String(m_screenshot.Path());
            m_writingRequest = m_request;
            m_writeDone.store(false);
            m_writer = Thread([this]
            {
                m_writeStatus = foundation::rhi::ScreenshotCapture::Save(m_written, m_writtenPath.AsView());
                m_writeDone.store(true);
            });
            m_writing = true;
        }

        /// Settles the request a finished write belongs to; `wait` waits for one still writing.
        void Settle(bool wait)
        {
            if (!m_writing || (!wait && !m_writeDone.load()))
            {
                return;
            }
            JoinWriter();
            if (m_writingRequest == m_request)
            {
                m_state.state = m_writeStatus.IsOk() ? ViewportCaptureState::Written : ViewportCaptureState::Failed;
                m_state.width = m_written.Width();
                m_state.height = m_written.Height();
            }
            m_writing = false;
            m_written = foundation::image::Image{};
        }

        void JoinWriter()
        {
            if (m_writer.IsJoinable())
            {
                m_writer.Join();
            }
        }

        foundation::rhi::ScreenshotCapture m_screenshot;
        ViewportCapture m_state;
        // The recorded frame's fence and the value it signals once the GPU has run it; null
        // without one, when the copy is waited for with the whole GPU.
        foundation::rhi::Fence* m_fence = nullptr;
        u64 m_fenceValue = 0;
        // The PNG being written, and the request it belongs to: a newer request's state is not
        // the older write's to settle. The worker reads m_written and m_writtenPath and sets
        // m_writeStatus, then m_writeDone; nothing else touches them until it is joined.
        Thread m_writer;
        Atomic<bool> m_writeDone{false};
        bool m_writing = false;
        Status m_writeStatus;
        foundation::image::Image m_written;
        String m_writtenPath;
        u64 m_writingRequest = 0;
        u64 m_request = 0;
    };
}
