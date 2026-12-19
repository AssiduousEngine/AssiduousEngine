// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Headless tests for the RHI render host (GraphicsDevice, RenderWindow,
// FrameContext) over the Null RHI backend and the null shell; no GPU required.
// Covers device bring-up, per-window frame begin/end, the frame-in-flight ring,
// multi-window rendering, resize, and the minimized-skip path.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Profiler/Profiler.h" // BUILD_PROFILING

import foundation.core;
import foundation.profiler;
import foundation.graphics;
import foundation.graphics.null;
import foundation.rhi;
import foundation.rhi.null; // NullSwapChain's fault hooks
import foundation.shell;
import foundation.shell.null;

using namespace foundation::core;
using namespace foundation::graphics;
using namespace foundation::shell;

TEST_CASE("graphics: GraphicsDevice brings up over the null backend")
{
    auto created = CreateNullGraphicsDevice();
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    REQUIRE(gd.Get() != nullptr);
    CHECK(gd->Raw() != nullptr);
    CHECK(gd->GfxQueue() != nullptr);
    CHECK(gd->FramesInFlight() == 2u);
    CHECK(gd->CurrentFrame() == 0u);
    // What it runs on, as an About box names it.
    CHECK_FALSE(gd->Adapter().name.IsEmpty());
    CHECK(gd->ApiName() == StringView(u8"Null"));
    CHECK(GraphicsDevice::NameOf(foundation::rhi::DeviceType::DX12) == StringView(u8"Direct3D 12"));
}

TEST_CASE("graphics: a window renders, and the frame ring advances")
{
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();

    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();

    // Frame 0
    FrameContext f0 = rw->BeginFrame();
    CHECK(f0.valid);
    CHECK(f0.frameIndex == 0u);
    CHECK(f0.window == rw.Get());
    CHECK(f0.encoder != nullptr);
    CHECK(f0.backbufferView.IsValid());
    rw->EndFrame(f0);
    gd->AdvanceFrame();
    CHECK(gd->CurrentFrame() == 1u);

    // Frame 1 uses the next ring slot
    FrameContext f1 = rw->BeginFrame();
    CHECK(f1.valid);
    CHECK(f1.frameIndex == 1u);
    rw->EndFrame(f1);
    gd->AdvanceFrame();
    CHECK(gd->CurrentFrame() == 0u); // wraps with framesInFlight == 2

    // Frame 2 wraps back to slot 0 and must wait the slot-0 fence cleanly.
    FrameContext f2 = rw->BeginFrame();
    CHECK(f2.valid);
    CHECK(f2.frameIndex == 0u);
    rw->EndFrame(f2);
}

TEST_CASE("graphics: two windows render independently in one app frame")
{
    NullShell shell;
    IWindowManager* wm = shell.WindowManager();
    Result<IWindow*> second = wm->CreateWindow(WindowSettings{});
    REQUIRE(second.HasValue());

    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();

    auto a = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    auto b = gd->CreateRenderWindow(*second.Value(), RenderWindowDesc{});
    REQUIRE(a.HasValue());
    REQUIRE(b.HasValue());

    // Both windows render in the same app frame at the same ring index, then the
    // device advances once.
    FrameContext fa = a.Value()->BeginFrame();
    FrameContext fb = b.Value()->BeginFrame();
    CHECK(fa.valid);
    CHECK(fb.valid);
    CHECK(fa.frameIndex == fb.frameIndex);
    CHECK(fa.window != fb.window);
    a.Value()->EndFrame(fa);
    b.Value()->EndFrame(fb);
    gd->AdvanceFrame();
    CHECK(gd->CurrentFrame() == 1u);
}

TEST_CASE("graphics: SyncSize resizes the swapchain when the window changes")
{
    NullShell shell;
    auto created = CreateNullGraphicsDevice();
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();

    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();

    CHECK_FALSE(rw->SyncSize()); // nothing changed yet

    static_cast<NullWindow*>(shell.MainWindow())->Resize(1600, 900);
    CHECK(rw->SyncSize()); // picked up the change
    CHECK(rw->Swap()->Width() == 1600u);
    CHECK(rw->Swap()->Height() == 900u);
    CHECK_FALSE(rw->SyncSize()); // stable again
}

TEST_CASE("graphics: FrameContext reports the BACKBUFFER size, not the live window size")
{
    // On web the canvas can resize between SyncSize and BeginFrame; the frame must describe
    // the attachment it actually renders into, or downstream viewports/scissors go out of
    // bounds and WebGPU validation drops the whole command buffer.
    NullShell shell;
    auto created = CreateNullGraphicsDevice();
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();

    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();

    // Resize the window without SyncSize: the swapchain (and therefore the frame) must
    // stay at the old size until the host syncs.
    const u32 oldW = rw->Swap()->Width();
    const u32 oldH = rw->Swap()->Height();
    static_cast<NullWindow*>(shell.MainWindow())->Resize(oldW + 320, oldH + 240);
    FrameContext frame = rw->BeginFrame();
    REQUIRE(frame.valid);
    CHECK(frame.width == oldW);
    CHECK(frame.height == oldH);
    rw->EndFrame(frame);
    gd->AdvanceFrame();
}

TEST_CASE("graphics: a minimized window yields an invalid frame")
{
    NullShell shell;
    auto created = CreateNullGraphicsDevice();
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();

    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();

    static_cast<NullWindow*>(shell.MainWindow())->SetMinimized(true);
    FrameContext f = rw->BeginFrame();
    CHECK_FALSE(f.valid);
    rw->EndFrame(f); // must be a harmless no-op
}

TEST_CASE("graphics: validation follows the build config, and the command line overrides it")
{
    GraphicsDeviceDesc desc;
#if BUILD_RELEASE
    CHECK_FALSE(desc.enableValidation); // an optimized build measures the real cost
#else
    CHECK(desc.enableValidation); // a dev build catches API misuse
#endif
    const bool configDefault = desc.enableValidation;

    // No flag: the default stands.
    const char* none[] = {"editor", "--vulkan"};
    ApplyValidationArguments(2, const_cast<char**>(none), desc);
    CHECK(desc.enableValidation == configDefault);

    const char* off[] = {"editor", "--no-gpu-validation"};
    ApplyValidationArguments(2, const_cast<char**>(off), desc);
    CHECK_FALSE(desc.enableValidation);

    const char* on[] = {"editor", "--gpu-validation"};
    ApplyValidationArguments(2, const_cast<char**>(on), desc);
    CHECK(desc.enableValidation);

    // The last one given wins; a prefix is not a match.
    const char* both[] = {"editor", "--gpu-validation", "--no-gpu-validation"};
    ApplyValidationArguments(3, const_cast<char**>(both), desc);
    CHECK_FALSE(desc.enableValidation);
    const char* prefix[] = {"editor", "--gpu-validation-extra"};
    ApplyValidationArguments(2, const_cast<char**>(prefix), desc);
    CHECK_FALSE(desc.enableValidation);
}


TEST_CASE("graphics: an executable's device desc takes both its backend and its validation flags")
{
    // The one call every entry (the editor, the player, the samples) makes, so each honours
    // --no-gpu-validation alike and their frame times compare.
    const char* player[] = {"Player", "--webgpu", "--no-gpu-validation"};
    const GraphicsDeviceDesc desc = DeviceDescFromArguments(3, const_cast<char**>(player));
    CHECK(desc.backend == BackendType::WebGPU);
    CHECK_FALSE(desc.enableValidation);

    const char* plain[] = {"Player"};
    const GraphicsDeviceDesc defaults = DeviceDescFromArguments(1, const_cast<char**>(plain));
    CHECK(defaults.backend == BackendType::Vulkan);
    CHECK(defaults.enableValidation == GraphicsDeviceDesc{}.enableValidation); // the config's
}

TEST_CASE("graphics: a profiled frame start times the slot's fence and the image apart")
{
#if BUILD_PROFILING
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();
    foundation::profiler::Profiler& profiler = foundation::profiler::Profiler::Get();
    profiler.Arm();
    u32 fences = 0, images = 0;
    // Three frames: the third reuses slot 0, so it waits that slot's fence.
    for (u32 n = 0; n < 3; ++n)
    {
        profiler.BeginFrame();
        FrameContext frame = rw->BeginFrame();
        REQUIRE(frame.valid);
        rw->EndFrame(frame);
        gd->AdvanceFrame();
        profiler.EndFrame();
        const foundation::profiler::FrameRecord* record = profiler.LatestFrame();
        REQUIRE(record != nullptr);
        for (const foundation::profiler::ThreadFrame& thread : record->threads)
            for (const foundation::profiler::ScopeEvent& scope : thread.scopes)
            {
                const StringView name = profiler.NameOf(scope.name);
                fences += name == StringView(u8"Render.Acquire.Fence") ? 1u : 0u;
                images += name == StringView(u8"Render.Acquire.Image") ? 1u : 0u;
            }
    }
    profiler.Disarm();
    CHECK(images == 3u);      // every frame takes an image
    CHECK(fences >= 1u);      // a slot used before waits its fence
    CHECK(fences <= 3u);
#endif
}

// A window that asks to pre-rotate, on a display that presents turned (a phone held landscape): the
// frame is the backbuffer, the window's size turned, and says the turn and the window's own size;
// the window is not made again for its backbuffer not matching its size. One that does not ask
// draws as the window stands.
TEST_CASE("graphics: a pre-rotated window's frame says its turn and the window's size")
{
    NullShell shell;
    auto created = CreateNullGraphicsDevice();
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    SetNullDisplayTurn(*gd, ContentRotation::Quarter);
    static_cast<NullWindow*>(shell.MainWindow())->Resize(2400, 1080);

    RenderWindowDesc desc;
    desc.preRotate = true;
    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), desc);
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();
    CHECK_FALSE(rw->SyncSize()); // the window's size is what it was made at, turned or not

    FrameContext frame = rw->BeginFrame();
    REQUIRE(frame.valid);
    CHECK(frame.preRotation == ContentRotation::Quarter);
    CHECK(frame.width == 1080u);
    CHECK(frame.height == 2400u);
    CHECK(frame.windowWidth == 2400u);
    CHECK(frame.windowHeight == 1080u);
    rw->EndFrame(frame);
    gd->AdvanceFrame();

    // Turned upright: made again at the window's new size, still turned for the display.
    static_cast<NullWindow*>(shell.MainWindow())->Resize(1080, 2400);
    CHECK(rw->SyncSize());
    FrameContext upright = rw->BeginFrame();
    REQUIRE(upright.valid);
    CHECK(upright.width == 2400u);
    CHECK(upright.windowWidth == 1080u);
    rw->EndFrame(upright);
    gd->AdvanceFrame();

    // A window that does not ask: drawn as it stands.
    auto plainResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(plainResult.HasValue());
    FrameContext plain = plainResult.Value()->BeginFrame();
    REQUIRE(plain.valid);
    CHECK(plain.preRotation == ContentRotation::None);
    CHECK(plain.width == plain.windowWidth);
    plainResult.Value()->EndFrame(plain);
    gd->AdvanceFrame();
}

namespace
{
    // One frame begun and ended; whether it rendered.
    bool RenderOne(GraphicsDevice& gd, RenderWindow& rw)
    {
        FrameContext f = rw.BeginFrame();
        const bool valid = f.valid;
        rw.EndFrame(f);
        gd.AdvanceFrame();
        return valid;
    }
}

TEST_CASE("graphics: a swapchain out of date at the same size is made again, not left blank")
{
    // Only a size change rebuilt the swapchain: one out of date at the window's size (a surface
    // lost, a display change) failed every acquire, and the window stayed blank for good.
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    RenderWindow& rw = *rwResult.Value();
    auto* swap = static_cast<foundation::rhi::null::NullSwapChain*>(rw.Swap());
    REQUIRE(RenderOne(*gd, rw));
    const u32 before = swap->resizes;

    swap->nextAcquire = ErrorCode::OutOfDate;
    CHECK_FALSE(RenderOne(*gd, rw)); // this frame is lost
    CHECK(RenderOne(*gd, rw));       // the next makes it again, at the same size, and renders
    CHECK(swap->resizes == before + 1);

    swap->nextPresent = ErrorCode::OutOfDate; // said by the present instead
    CHECK(RenderOne(*gd, rw));
    CHECK(RenderOne(*gd, rw));
    CHECK(swap->resizes == before + 2);
}

TEST_CASE("graphics: a rebuild that fails keeps the old swapchain and is tried again")
{
    // SyncSize ignored Resize's status and took the new size as done: a failed rebuild was never
    // tried again, and the window went on at a size its swapchain did not have.
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    RenderWindow& rw = *rwResult.Value();
    auto* swap = static_cast<foundation::rhi::null::NullSwapChain*>(rw.Swap());
    const u32 oldWidth = swap->Width();

    static_cast<NullWindow*>(shell.MainWindow())->Resize(1600, 900);
    swap->nextResize = ErrorCode::Unknown;
    CHECK_FALSE(rw.SyncSize());          // failed: no resize happened
    CHECK(swap->Width() == oldWidth);    // the old chain stands
    CHECK(RenderOne(*gd, rw));           // the next frame tries again, succeeds, and renders
    CHECK(swap->Width() == 1600u);
}

TEST_CASE("graphics: a phone's window without its surface yet gets a render window that starts suspended")
{
    // A fullscreen switch at startup cycles an Android window's surface; a render window made in
    // that gap failed (or, before SDL cleared the stale pointer, crashed making the surface).
    NullShell shell;
    auto created = CreateNullGraphicsDevice();
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto* window = static_cast<NullWindow*>(shell.MainWindow());
    window->SetWindowSystem(WindowSystem::Android);
    window->SetSurfaceGone(true);

    auto rwResult = gd->CreateRenderWindow(*window, RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    UniquePtr<RenderWindow>& rw = rwResult.Value();
    CHECK(rw->IsSuspended());
    FrameContext none = rw->BeginFrame();
    CHECK_FALSE(none.valid); // still no surface: the frame is skipped

    window->SetSurfaceGone(false); // the platform gives the surface
    FrameContext frame = rw->BeginFrame();
    CHECK(frame.valid);
    CHECK_FALSE(rw->IsSuspended());
    rw->EndFrame(frame);
}

TEST_CASE("graphics: a window's present mode changes at once, its swapchain made again in it")
{
    // A preference for vsync or an uncapped frame rate applies without a restart: the swapchain is
    // made again in the new mode, and the window keeps rendering.
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    RenderWindow& rw = *rwResult.Value();
    REQUIRE(RenderOne(*gd, rw));
    CHECK(rw.PresentMode() == foundation::rhi::PresentMode::Fifo);

    CHECK(rw.SetPresentMode(foundation::rhi::PresentMode::Immediate));
    CHECK(rw.PresentMode() == foundation::rhi::PresentMode::Immediate);
    auto* swap = static_cast<foundation::rhi::null::NullSwapChain*>(rw.Swap());
    REQUIRE(swap != nullptr);
    CHECK(swap->m_presentMode == foundation::rhi::PresentMode::Immediate);
    CHECK(swap->Width() == shell.MainWindow()->PixelWidth());
    CHECK(RenderOne(*gd, rw));

    // The same mode again leaves the swapchain as it is.
    CHECK(rw.SetPresentMode(foundation::rhi::PresentMode::Immediate));
    CHECK(rw.Swap() == swap);

    CHECK(rw.SetPresentMode(foundation::rhi::PresentMode::Fifo));
    CHECK(static_cast<foundation::rhi::null::NullSwapChain*>(rw.Swap())->m_presentMode == foundation::rhi::PresentMode::Fifo);
    CHECK(RenderOne(*gd, rw));
}

TEST_CASE("graphics: a present mode the device refuses leaves the window in the mode it had")
{
    // A surface without the mode (or a driver without tearing) refuses the swapchain: the window
    // must not be left dark, so it is made again in its old mode.
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto* device = static_cast<foundation::rhi::null::NullDevice*>(gd->Raw());
    auto rwResult = gd->CreateRenderWindow(*shell.MainWindow(), RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    RenderWindow& rw = *rwResult.Value();

    device->refusePresentMode = true;
    device->refusedPresentMode = foundation::rhi::PresentMode::Immediate;
    CHECK_FALSE(rw.SetPresentMode(foundation::rhi::PresentMode::Immediate));
    CHECK(rw.PresentMode() == foundation::rhi::PresentMode::Fifo);
    REQUIRE(rw.Swap() != nullptr);
    CHECK(static_cast<foundation::rhi::null::NullSwapChain*>(rw.Swap())->m_presentMode == foundation::rhi::PresentMode::Fifo);
    CHECK(RenderOne(*gd, rw));
}

TEST_CASE("graphics: a minimized window takes a new present mode when it is shown again")
{
    // No swapchain can be made for a window with no pixels, so the mode waits for the next frame
    // that has some.
    NullShell shell;
    auto created = CreateNullGraphicsDevice(2);
    REQUIRE(created.HasValue());
    UniquePtr<GraphicsDevice>& gd = created.Value();
    auto* window = static_cast<NullWindow*>(shell.MainWindow());
    auto rwResult = gd->CreateRenderWindow(*window, RenderWindowDesc{});
    REQUIRE(rwResult.HasValue());
    RenderWindow& rw = *rwResult.Value();
    const u32 width = window->PixelWidth();
    const u32 height = window->PixelHeight();

    window->Resize(0, 0);
    CHECK(rw.SetPresentMode(foundation::rhi::PresentMode::Mailbox));
    CHECK(rw.PresentMode() == foundation::rhi::PresentMode::Mailbox);
    CHECK_FALSE(RenderOne(*gd, rw)); // nothing to draw into yet

    window->Resize(width, height);
    CHECK(RenderOne(*gd, rw));
    REQUIRE(rw.Swap() != nullptr);
    CHECK(static_cast<foundation::rhi::null::NullSwapChain*>(rw.Swap())->m_presentMode == foundation::rhi::PresentMode::Mailbox);
}

TEST_CASE("graphics: a present mode is found by its name, and named back")
{
    using foundation::rhi::PresentMode;
    REQUIRE(FindPresentMode(u8"vsync") != nullptr);
    CHECK(FindPresentMode(u8"vsync")->mode == PresentMode::Fifo);
    REQUIRE(FindPresentMode(u8"mailbox") != nullptr);
    CHECK(FindPresentMode(u8"mailbox")->mode == PresentMode::Mailbox);
    REQUIRE(FindPresentMode(u8"immediate") != nullptr);
    CHECK(FindPresentMode(u8"immediate")->mode == PresentMode::Immediate);
    CHECK(FindPresentMode(u8"uncapped") == nullptr);
    CHECK(FindPresentMode(u8"VSync") == nullptr); // names are kept as written
    for (const NamedPresentMode& entry : kPresentModes)
        CHECK(PresentModeName(entry.mode) == entry.name);
    CHECK(PresentModeName(PresentMode::FifoRelaxed) == StringView(u8"vsync")); // not offered by name
}
