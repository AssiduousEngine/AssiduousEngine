// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Headless VGRenderer test via the Null RHI backend: initialize the pipeline,
// build a VGBatch with VGContext, Prepare it into the frame buffers, and check
// the returned slice. Render needs a live RenderPassEncoder, exercised by the
// real backends; this covers init and the upload and slice path device-agnostically.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include <new>
import foundation.core;
import foundation.rhi;
import foundation.rhi.null;
import foundation.image;
import foundation.vg;
import foundation.vg.renderer;

using namespace foundation::core;
using namespace foundation::vg;
using namespace foundation::vg::renderer;
namespace rhi = foundation::rhi;
namespace image = foundation::image;

namespace
{
    rhi::ShaderModuleHandle MakeModule(rhi::Device& d)
    {
        const u8 dummy[4] = {0, 0, 0, 0};
        rhi::ShaderModuleDesc desc{};
        desc.code = Span<const u8>(dummy, 4);
        desc.entryPoint = u8"main"; // what the shader system records on a module it compiles
        rhi::ShaderModuleHandle m{};
        (void)d.CreateShaderModule(desc, m);
        return m;
    }
}

TEST_CASE("vg.renderer: render-vertex passes color through RAW (the shader owns the decode)")
{
    // White stays white (1,1,1); opaque alpha passes through.
    const VGRenderVertex v(VGVertex::Solid(Float2{2.0f, 3.0f}, Color::White));
    CHECK(v.position[0] == doctest::Approx(2.0f));
    CHECK(v.position[1] == doctest::Approx(3.0f));
    CHECK(v.color[0] == doctest::Approx(1.0f));
    CHECK(v.color[3] == doctest::Approx(1.0f));
    CHECK(v.coverage == doctest::Approx(1.0f));

    // A mid-grey sRGB byte (188) stays 188/255: the single sRGB-to-linear decode
    // happens in vg.vs, never CPU-side (a decode here too would render solids as
    // enc(dec^2(authored)) while gradients stayed right).
    const VGRenderVertex g(VGVertex::Solid(Float2{}, ToColor(Color32{188, 188, 188, 255})));
    CHECK(g.color[0] == doctest::Approx(188.0f / 255.0f));
}

TEST_CASE("vg.renderer: initialize + prepare a batch (headless Null backend)")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(
        renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, /*frameCount*/ 2)
            .IsOk());
    CHECK(renderer.IsInitialized());

    // Produce a batch with VGContext.
    VGContext ctx;
    ctx.FillRect(Rectangle{10, 10, 100, 50}, Color::Red);
    ctx.FillCircle(Float2{50, 50}, 20, Color::Blue);
    VGBatch& batch = ctx.GetBatch();
    REQUIRE(batch.VertexCount() > 0u);

    renderer.BeginFrame(0);
    const VGRenderSlice slice = renderer.Prepare(batch, /*frameIndex*/ 0, 800, 600);
    CHECK(slice.isValid);
    CHECK(slice.drawCommandCount == static_cast<i32>(batch.CommandCount()));
    CHECK(slice.vertexByteOffset == 0u);

    // A second batch in the same frame gets a non-overlapping vertex range.
    VGContext ctx2;
    ctx2.FillRect(Rectangle{0, 0, 10, 10}, Color::Green);
    const VGRenderSlice slice2 = renderer.Prepare(ctx2.GetBatch(), 0, 800, 600);
    CHECK(slice2.isValid);
    CHECK(slice2.vertexByteOffset > 0u);

    renderer.Dispose();
    CHECK_FALSE(renderer.IsInitialized());

    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: a batch whose indices outgrow the frame's buffers draws once they grow")
{
    // The growth target came from the vertices alone, so a batch with few vertices and many
    // indices (three a vertex of capacity is the index buffer's size) asked for the size the
    // buffers already were, and never drew.
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());
    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, /*frameCount*/ 2).IsOk());

    VGContext ctx;
    ctx.FillRect(Rectangle{10, 10, 100, 50}, Color::Red);
    VGBatch& batch = ctx.GetBatch();
    REQUIRE(batch.VertexCount() == 4u);
    REQUIRE(batch.CommandCount() == 1u);
    const u32 quad[6] = {batch.indices[0], batch.indices[1], batch.indices[2],
                         batch.indices[3], batch.indices[4], batch.indices[5]};
    constexpr u32 kIndices = 131072u * 3u + 600u; // past the starting index capacity, by indices alone
    batch.indices.Clear();
    for (u32 i = 0; i < kIndices; ++i)
    {
        batch.indices.PushBack(quad[i % 6u]);
    }
    batch.commands[0].startIndex = 0;
    batch.commands[0].indexCount = static_cast<i32>(kIndices);

    renderer.BeginFrame(0);
    CHECK_FALSE(renderer.Prepare(batch, 0, 800, 600).isValid); // this frame's buffers are too small
    renderer.BeginFrame(1);
    CHECK(renderer.Prepare(batch, 1, 800, 600).isValid); // the next frame's have grown

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: a frame past its uniform slots says so once")
{
    // A slice past the frame's uniform slots drew nothing, without a word.
    struct WarningSink final : ILogSink
    {
        Array<String> lines;
        void Write(LogLevel level, StringView category, StringView message) noexcept override
        {
            if (level == LogLevel::Warning && category == StringView(u8"VG"))
                lines.PushBack(String(message));
        }
    };
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());
    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, /*frameCount*/ 2).IsOk());
    VGContext ctx;
    ctx.FillRect(Rectangle{0, 0, 10, 10}, Color::Green);

    WarningSink sink;
    GlobalLogger().AddSink(&sink);
    u32 drawn = 0;
    for (u32 frame = 0; frame < 2; ++frame)
    {
        renderer.BeginFrame(frame);
        drawn = 0;
        for (u32 i = 0; i < 300; ++i) // one slot a slice: past the 256 a frame
        {
            drawn += renderer.Prepare(ctx.GetBatch(), frame, 800, 600).isValid ? 1u : 0u;
        }
    }
    GlobalLogger().RemoveSink(&sink);
    CHECK(drawn == 256u);
    CHECK(sink.lines.Size() == 1u); // the first frame past them, not every slice or frame

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: external texture register / rebind / unregister")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::RGBA16Float, /*frameCount*/ 2)
                .IsOk());

    // A caller-owned view standing in for a viewport's offscreen color target.
    rhi::TextureDesc td = rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA16Float, 64, 48);
    rhi::TextureHandle tex{};
    REQUIRE(device.CreateTexture(td, tex).IsOk());
    rhi::TextureViewHandle view{};
    REQUIRE(device.CreateTextureView(tex, rhi::TextureViewDesc{}, view).IsOk());

    // The identity key: a pixel-less ImageDataRef (dimensions only).
    image::ImageDataRef key(64, 48);
    CHECK_FALSE(renderer.IsExternalTextureRegistered(&key));

    renderer.RegisterExternalTexture(&key, view);
    CHECK(renderer.IsExternalTextureRegistered(&key));

    // DrawImage(key) Prepares without trying to upload CPU pixels (the ref
    // has none); the pre-registered external view is used instead.
    VGContext ctx;
    ctx.DrawImage(&key, Rectangle{0, 0, 64, 48});
    renderer.BeginFrame(0);
    const VGRenderSlice slice = renderer.Prepare(ctx.GetBatch(), 0, 800, 600);
    CHECK(slice.isValid);

    // Rebinding the same key to a new view keeps a single entry (still external).
    rhi::TextureViewHandle view2{};
    REQUIRE(device.CreateTextureView(tex, rhi::TextureViewDesc{}, view2).IsOk());
    renderer.RegisterExternalTexture(&key, view2);
    CHECK(renderer.IsExternalTextureRegistered(&key));

    // Unregister drops it (without destroying the caller-owned view or texture).
    renderer.UnregisterExternalTexture(&key);
    CHECK_FALSE(renderer.IsExternalTextureRegistered(&key));
    renderer.UnregisterExternalTexture(&key); // unknown key: no-op, no crash

    // The views and texture are still ours to destroy.
    device.DestroyTextureView(view);
    device.DestroyTextureView(view2);
    device.DestroyTexture(tex);

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: Dispose leaves a still-registered external view intact")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);

    rhi::TextureDesc td = rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA16Float, 32, 32);
    rhi::TextureHandle tex{};
    REQUIRE(device.CreateTexture(td, tex).IsOk());
    rhi::TextureViewHandle view{};
    REQUIRE(device.CreateTextureView(tex, rhi::TextureViewDesc{}, view).IsOk());

    {
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::RGBA16Float, 1).IsOk());
        image::ImageDataRef key(32, 32);
        renderer.RegisterExternalTexture(&key, view);
        // Dispose(), through ClearTextureCache(), must not destroy the external view.
    }

    // Still valid: we can destroy it ourselves (a double-free would trip ASAN).
    device.DestroyTextureView(view);
    device.DestroyTexture(tex);

    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: empty batch yields an invalid slice")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1).IsOk());

    VGContext ctx; // nothing drawn
    renderer.BeginFrame(0);
    const VGRenderSlice slice = renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    CHECK_FALSE(slice.isValid);

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: ComputeScissor clamps to content then offsets to the viewport")
{
    using foundation::vg::renderer::VGRenderer;

    // Fully inside: clamp is a no-op, the viewport origin offsets the rect.
    {
        const auto s =
            VGRenderer::ComputeScissor(Rectangle{10.0f, 20.0f, 100.0f, 50.0f}, 400, 300, 400, 300);
        CHECK(s.x == 410);
        CHECK(s.y == 320);
        CHECK(s.width == 100u);
        CHECK(s.height == 50u);
    }
    // Overhanging the content box: clamped to (0..w, 0..h) before the offset, so a clip
    // rect can never reach outside its view's rect (split-screen halves stay sealed).
    {
        const auto s =
            VGRenderer::ComputeScissor(Rectangle{-30.0f, -10.0f, 500.0f, 400.0f}, 400, 0, 400, 300);
        CHECK(s.x == 400);
        CHECK(s.y == 0);
        CHECK(s.width == 400u);
        CHECK(s.height == 300u);
    }
    // Entirely outside the content box: degenerates to zero size (nothing drawn).
    {
        const auto s =
            VGRenderer::ComputeScissor(Rectangle{500.0f, 0.0f, 50.0f, 50.0f}, 0, 0, 400, 300);
        CHECK(s.width == 0u);
    }
    // Full-target viewport (the classic overload's path): identity behavior.
    {
        const auto s =
            VGRenderer::ComputeScissor(Rectangle{10.0f, 10.0f, 50.0f, 50.0f}, 0, 0, 800, 600);
        CHECK(s.x == 10);
        CHECK(s.y == 10);
        CHECK(s.width == 50u);
        CHECK(s.height == 50u);
    }
}

TEST_CASE("vg.renderer: batch eviction retires cached textures until frames age out")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(
        renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, /*frameCount*/ 2)
            .IsOk());

    // A gradient fill produces a LUT texture the renderer caches at first sight.
    VGContext ctx;
    VGLinearGradientFill grad(Float2{0.0f, 0.0f}, Float2{10.0f, 0.0f});
    grad.AddStop(0.0f, Color::Red);
    grad.AddStop(1.0f, Color::Blue);
    PathBuilder pb;
    pb.MoveTo(0, 0);
    pb.LineTo(10, 0);
    pb.LineTo(10, 10);
    pb.LineTo(0, 10);
    pb.Close();
    ctx.FillPath(pb.ToPath(), grad, FillRule::NonZero, false);

    renderer.BeginFrame(0);
    REQUIRE(renderer.Prepare(ctx.GetBatch(), 0, 800, 600).isValid);
    const usize cachedAfterDraw = renderer.CachedTextureCount();
    CHECK(cachedAfterDraw >= 2u); // white + the LUT

    // The producer announces the LUT's death through the batch's eviction list: the
    // entry leaves the cache immediately (the address may be recycled this frame) and its
    // GPU objects are destroyed (the device keeps them while in-flight frames use them).
    const foundation::image::ImageData* lut = ctx.GetBatch().textures[1];
    const u32 texturesBefore = device.m_textures.Size();
    VGBatch evictionBatch;
    evictionBatch.evictedTextures.PushBack(lut);
    renderer.BeginFrame(1);
    (void)renderer.Prepare(evictionBatch, 1, 800, 600); // empty batch: evictions still apply
    CHECK(renderer.CachedTextureCount() == cachedAfterDraw - 1u);
    CHECK(device.m_textures.Size() == texturesBefore - 1u); // the LUT's texture left the device's table

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: texture cache detects address reuse via ImageData::InstanceId")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1).IsOk());

    // Two different images constructed at the same address (placement new models the
    // allocator recycling a freed image's storage).
    alignas(image::OwnedImageData) u8 storage[sizeof(image::OwnedImageData)];
    Array<u8> pixelsA(16 * 16 * 4);
    auto* first = new (storage)
        image::OwnedImageData(16, 16, image::PixelFormat::RGBA8, Move(pixelsA));
    const u64 firstId = first->InstanceId();

    VGContext ctx; // one long-lived context, like a real window's
    ctx.DrawImage(first, Float2{0, 0});
    renderer.BeginFrame(0);
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    const usize baseline = renderer.CachedTextureCount(); // image + batch-internal sources
    CHECK(baseline >= 1);

    first->~OwnedImageData();
    Array<u8> pixelsB(16 * 16 * 4);
    auto* second = new (storage)
        image::OwnedImageData(16, 16, image::PixelFormat::RGBA8, Move(pixelsB));
    CHECK(second->InstanceId() != firstId); // fresh identity at the same address

    ctx.Clear();
    ctx.DrawImage(second, Float2{0, 0});
    renderer.BeginFrame(0);
    const u64 beforeSecond = device.Counters().transferBytes;
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    const u64 secondFrame = device.Counters().transferBytes - beforeSecond;
    // The stale entry was retired and the new identity replaced it (count unchanged);
    // a pointer-only key would have served the dead image's texture instead.
    CHECK(renderer.CachedTextureCount() == baseline);
    // And the new image's pixels went up: the same batch again uploads only its vertices, so the
    // frame that met the new image uploaded its 16 x 16 RGBA8 more.
    renderer.BeginFrame(0);
    const u64 beforeAgain = device.Counters().transferBytes;
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    const u64 againFrame = device.Counters().transferBytes - beforeAgain;
    CHECK(secondFrame == againFrame + 16u * 16u * 4u);

    second->~OwnedImageData();
    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: hundreds of images keep one cache entry each across frames and evictions")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1).IsOk());

    // An asset browser's worth of thumbnails: enough that the cache grows well past any
    // initial capacity.
    constexpr usize kImages = 300;
    Array<UniquePtr<image::OwnedImageData>> images;
    for (usize i = 0; i < kImages; ++i)
    {
        Array<u8> pixels(4 * 4 * 4);
        images.PushBack(MakeUnique<image::OwnedImageData>(DefaultAllocator(), 4, 4, image::PixelFormat::RGBA8, Move(pixels)));
    }

    // One image first: the count then holds it and the batch's own sources.
    VGContext ctx;
    ctx.DrawImage(images[0].Get(), Float2{0, 0});
    renderer.BeginFrame(0);
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    const usize baseline = renderer.CachedTextureCount() - 1u; // the batch's own sources

    ctx.Clear();
    for (const auto& img : images)
        ctx.DrawImage(img.Get(), Float2{0, 0});
    renderer.BeginFrame(0);
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    CHECK(renderer.CachedTextureCount() == baseline + kImages);

    // The same images next frame find their entries: nothing is added.
    renderer.BeginFrame(0);
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    CHECK(renderer.CachedTextureCount() == baseline + kImages);

    // Evicting one image takes exactly its entry; drawing them all again recreates only it.
    VGBatch evictionBatch;
    evictionBatch.evictedTextures.PushBack(images[kImages / 2].Get());
    renderer.BeginFrame(0);
    (void)renderer.Prepare(evictionBatch, 0, 100, 100);
    CHECK(renderer.CachedTextureCount() == baseline + kImages - 1u);
    renderer.BeginFrame(0);
    (void)renderer.Prepare(ctx.GetBatch(), 0, 100, 100);
    CHECK(renderer.CachedTextureCount() == baseline + kImages);

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: stencil target config builds the stencil-then-cover pipelines")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());
    REQUIRE(fs.IsValid());

    // Without a stencil format: no stencil support, stencil commands would be skipped.
    {
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1)
                    .IsOk());
        CHECK_FALSE(renderer.StencilFillsSupported());
        renderer.Dispose();
    }

    // With MSAA and a stencil format: the cover pipelines exist and a stencil batch prepares.
    {
        VGRenderer renderer{DefaultAllocator()};
        VGTargetConfig config;
        config.sampleCount = 4;
        config.depthStencilFormat = rhi::TextureFormat::Depth24PlusStencil8;
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1, {},
                                {}, {}, config)
                    .IsOk());
        CHECK(renderer.StencilFillsSupported());

        VGContext ctx;
        ctx.SetStencilFills(true);
        PathBuilder pb; // donut: one write and one cover command
        pb.MoveTo(0, 0);
        pb.LineTo(100, 0);
        pb.LineTo(100, 100);
        pb.LineTo(0, 100);
        pb.Close();
        pb.MoveTo(30, 30);
        pb.LineTo(30, 70);
        pb.LineTo(70, 70);
        pb.LineTo(70, 30);
        pb.Close();
        ctx.FillPath(pb.ToPath(), Color::Red, FillRule::NonZero, false);

        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(ctx.GetBatch(), 0, 128, 128);
        CHECK(slice.isValid);
        CHECK(slice.drawCommandCount == 2);
        renderer.Dispose();
    }

    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

namespace
{
    // A headless render pass on the Null device: a colour target + an encoder.
    struct NullPass
    {
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        rhi::CommandPool* pool = nullptr;
        rhi::CommandEncoder* encoder = nullptr;
        rhi::RenderPassEncoder* pass = nullptr;

        bool Begin(rhi::Device& device) { return Open(device) && BeginPass(); }

        // The target and the encoder, the pass not yet begun (work that goes before it, such as
        // VGRenderer::RenderLayers, records on the encoder first).
        bool Open(rhi::Device& device)
        {
            rhi::TextureDesc td{};
            td.width = 64;
            td.height = 64;
            td.format = rhi::TextureFormat::BGRA8UnormSrgb;
            td.usage = rhi::TextureUsage::RenderTarget;
            if (!device.CreateTexture(td, texture).IsOk() || !texture.IsValid())
                return false;
            if (!device.CreateTextureView(texture, rhi::TextureViewDesc{}, view).IsOk())
                return false;
            if (!device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk())
                return false;
            return pool->CreateEncoder(encoder).IsOk();
        }
        bool BeginPass()
        {
            rhi::RenderPassDesc desc;
            rhi::ColorAttachment color;
            color.view = view;
            desc.colorAttachments.Add(color);
            pass = encoder->BeginRenderPass(desc);
            return pass != nullptr;
        }
        void End(rhi::Device& device)
        {
            if (pass != nullptr)
                pass->End();
            if (encoder != nullptr)
                pool->DestroyEncoder(encoder);
            if (pool != nullptr)
                device.DestroyCommandPool(pool);
            if (view.IsValid())
                device.DestroyTextureView(view);
            if (texture.IsValid())
                device.DestroyTexture(texture);
        }
    };

    // Every dispatch decision the renderer makes, in one batch: each blend mode x (a plain
    // fill, a per-pixel radial, a per-pixel conic), a stencil fill under both rules, the same
    // inside a clip path, an analytic box plain and clipped, and every gradient spread.
    Path CirclePath(Float2 center, f32 radius)
    {
        PathBuilder b;
        ShapeBuilder::BuildCircle(center, radius, b);
        return b.ToPath();
    }
    void BuildDispatchBatch(VGContext& ctx)
    {
        ctx.SetStencilFills(true);
        ctx.SetPerPixelGradients(true);
        ctx.SetAnalyticBoxes(true);
        PathBuilder clipBuilder;
        clipBuilder.MoveTo(0, 0);
        clipBuilder.LineTo(60, 0);
        clipBuilder.LineTo(60, 60);
        clipBuilder.Close();
        const Path clip = clipBuilder.ToPath();
        const VGBlendMode blends[] = {VGBlendMode::Normal, VGBlendMode::Additive,
                                      VGBlendMode::Multiply, VGBlendMode::Screen};
        for (const VGBlendMode blend : blends)
        {
            ctx.SetBlendMode(blend);
            ctx.FillRect(Rectangle{1, 1, 20, 20}, Color::Red);
            ctx.FillBoxShadow(Rectangle{5, 5, 30, 30}, CornerRadii(4.0f), 8.0f, Color::Black);
            // Boxes sit last among the pipeline kinds, so a variant table one kind short shows here.
            ctx.DrawBox(Rectangle{2, 2, 24, 16}, CornerRadii(3.0f), Color::Red, BorderWidths(1.0f), Color::White);
            ctx.PushClipPath(clip);
            ctx.DrawBox(Rectangle{2, 2, 24, 16}, CornerRadii(3.0f), Color::Red, BorderWidths(1.0f), Color::White);
            ctx.PopClipPath();
            VGRadialGradientFill radial(Float2{30, 30}, 10.0f);
            radial.AddStop(0.0f, Color::Red);
            radial.AddStop(1.0f, Color::Blue);
            ctx.FillPath(CirclePath(Float2{30, 30}, 10.0f), radial, FillRule::NonZero, false);
            VGConicGradientFill conic(Float2{30, 30});
            conic.AddStop(0.0f, Color::Green);
            conic.AddStop(1.0f, Color::White);
            ctx.FillPath(CirclePath(Float2{30, 30}, 8.0f), conic, FillRule::NonZero, false);
            const FillRule rules[] = {FillRule::NonZero, FillRule::EvenOdd};
            for (const FillRule rule : rules)
            {
                ctx.FillStar(Float2{30, 30}, 25.0f, 10.0f, 5, Color::White); // convex, direct
                PathBuilder star;
                star.MoveTo(30, 5);
                star.LineTo(45, 55);
                star.LineTo(5, 20);
                star.LineTo(55, 20);
                star.LineTo(15, 55);
                star.Close();
                ctx.FillPath(star.ToPath(), VGSolidFill(Color::Blue), rule, true); // stencil
                ctx.PushClipPath(clip);
                ctx.FillPath(star.ToPath(), VGSolidFill(Color::Blue), rule, true); // clipped
                ctx.PopClipPath();
            }
        }
        ctx.SetBlendMode(VGBlendMode::Normal);
        const VGGradientSpread spreads[] = {VGGradientSpread::Pad, VGGradientSpread::Repeat,
                                            VGGradientSpread::Reflect};
        for (const VGGradientSpread spread : spreads)
        {
            VGLinearGradientFill linear(Float2{0, 0}, Float2{20, 0});
            linear.spread = spread;
            linear.AddStop(0.0f, Color::Red);
            linear.AddStop(1.0f, Color::Blue);
            ctx.SetGradientSpread(spread);
            PathBuilder rect;
            rect.MoveTo(0, 0);
            rect.LineTo(40, 0);
            rect.LineTo(40, 10);
            rect.LineTo(0, 10);
            rect.Close();
            ctx.FillPath(rect.ToPath(), linear, FillRule::NonZero, false);
        }
    }
}

TEST_CASE("vg.renderer: every blend x draw mode, stencil phase x rule x clip, and spread dispatch headlessly")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle df = MakeModule(device);
    rhi::ShaderModuleHandle radial = MakeModule(device);
    rhi::ShaderModuleHandle conic = MakeModule(device);
    rhi::ShaderModuleHandle shadow = MakeModule(device);
    rhi::ShaderModuleHandle boxVs = MakeModule(device);
    rhi::ShaderModuleHandle boxFs = MakeModule(device);
    REQUIRE(vs.IsValid());

    VGContext ctx;
    BuildDispatchBatch(ctx);
    VGBatch& batch = ctx.GetBatch();
    i32 live = 0;
    i32 stencilPhase = 0;
    i32 shadowCommands = 0;
    i32 boxCommands = 0;
    for (usize i = 0; i < batch.CommandCount(); ++i)
    {
        const VGCommand cmd = batch.GetCommand(i);
        if (cmd.indexCount == 0)
            continue;
        ++live;
        if (cmd.fillPhase != VGFillPhase::Direct)
            ++stencilPhase;
        if (cmd.drawMode == VGDrawMode::BoxShadow)
            ++shadowCommands;
        if (cmd.drawMode == VGDrawMode::Box)
            ++boxCommands;
    }
    REQUIRE(live > 8);
    REQUIRE(stencilPhase > 0);
    REQUIRE(shadowCommands == 4); // one per blend mode
    REQUIRE(boxCommands == 8);    // plain and clipped, per blend mode

    // With stencil pipelines and gradient shaders nothing is skipped: every variant is built
    // (the blend variants lazily, on first use) and every command dispatches.
    {
        VGRenderer renderer{DefaultAllocator()};
        VGTargetConfig config;
        config.sampleCount = 4;
        config.depthStencilFormat = rhi::TextureFormat::Depth24PlusStencil8;
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1, df, radial,
                                conic, config, shadow, boxVs, boxFs)
                    .IsOk());
        REQUIRE(renderer.StencilFillsSupported());
        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(batch, 0, 64, 64);
        REQUIRE(slice.isValid);
        NullPass pass;
        REQUIRE(pass.Begin(device));
        const u64 bindsBefore = device.Counters().bindGroupBinds;
        renderer.Render(*pass.pass, 64, 64, 0, slice);
        pass.End(device);
        CHECK(renderer.LastRenderStats().skipped == 0);
        CHECK(renderer.LastRenderStats().drawn == live);
        // Each texture and spread the draws switch to is bound: a lookup that found no group
        // would draw with whatever was bound before.
        CHECK(device.Counters().bindGroupBinds > bindsBefore);
        renderer.Dispose();
    }

    // Without stencil pipelines, the shadow shader or the box shaders: the stencil-phase, box-shadow
    // and box commands are skipped, never drawn with a substitute (winding fans and shadow quadrants
    // would show as flat colour, box vertices are not VG vertices); everything else dispatches.
    {
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1)
                    .IsOk());
        REQUIRE_FALSE(renderer.StencilFillsSupported());
        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(batch, 0, 64, 64);
        REQUIRE(slice.isValid);
        NullPass pass;
        REQUIRE(pass.Begin(device));
        renderer.Render(*pass.pass, 64, 64, 0, slice);
        pass.End(device);
        CHECK(renderer.LastRenderStats().skipped == stencilPhase + shadowCommands + boxCommands);
        CHECK(renderer.LastRenderStats().drawn == live - stencilPhase - shadowCommands - boxCommands);
        renderer.Dispose();
    }

    device.DestroyShaderModule(boxFs);
    device.DestroyShaderModule(boxVs);
    device.DestroyShaderModule(shadow);
    device.DestroyShaderModule(conic);
    device.DestroyShaderModule(radial);
    device.DestroyShaderModule(df);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: a command under a clip that leaves nothing of the target is not drawn")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    REQUIRE(vs.IsValid());

    VGContext ctx;
    ctx.FillRect(Rectangle{4.0f, 4.0f, 20.0f, 20.0f}, Color{1.0f, 0.0f, 0.0f, 1.0f}); // drawn
    ctx.PushClipRect(Rectangle{10.0f, 10.0f, 0.0f, 0.0f}); // an empty clip (a collapsed panel)
    ctx.FillRect(Rectangle{4.0f, 4.0f, 20.0f, 20.0f}, Color{0.0f, 1.0f, 0.0f, 1.0f});
    ctx.PopClip();
    ctx.PushClipRect(Rectangle{200.0f, 200.0f, 30.0f, 30.0f}); // wholly off the 64 x 64 target
    ctx.FillRect(Rectangle{200.0f, 200.0f, 20.0f, 20.0f}, Color{0.0f, 0.0f, 1.0f, 1.0f});
    ctx.PopClip();
    ctx.PushClipRect(Rectangle{8.0f, 8.0f, 16.0f, 16.0f}); // a clip with something in it
    ctx.FillRect(Rectangle{4.0f, 4.0f, 20.0f, 20.0f}, Color{1.0f, 1.0f, 0.0f, 1.0f});
    ctx.PopClip();
    VGBatch& batch = ctx.GetBatch();
    i32 live = 0;
    for (usize i = 0; i < batch.CommandCount(); ++i)
    {
        live += batch.GetCommand(i).indexCount > 0 ? 1 : 0;
    }

    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1).IsOk());
    renderer.BeginFrame(0);
    const VGRenderSlice slice = renderer.Prepare(batch, 0, 64, 64);
    REQUIRE(slice.isValid);
    NullPass pass;
    REQUIRE(pass.Begin(device));
    renderer.Render(*pass.pass, 64, 64, 0, slice);
    pass.End(device);
    // Whatever the context kept of the two clipped-out fills, none of it is drawn.
    CHECK(renderer.LastRenderStats().drawn == 2);
    CHECK(renderer.LastRenderStats().clippedOut == live - 2);
    CHECK(renderer.LastRenderStats().skipped == 0);
    renderer.Dispose();
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: layers draw into targets of their own, then composite into what holds them")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle layerFs = MakeModule(device);
    REQUIRE(layerFs.IsValid());

    VGContext ctx;
    ctx.SetLayers(true);
    ctx.FillRect(Rectangle{0, 0, 8, 8}, Color::White); // into the target
    ctx.PushLayer(0.5f);
    ctx.FillRect(Rectangle{10, 10, 20, 20}, Color::Red);
    ctx.PushLayer(0.5f, VGBlendMode::Screen); // nested, with a blend of its own
    ctx.FillRect(Rectangle{20, 20, 20, 20}, Color::Blue);
    ctx.PopLayer();
    ctx.PopLayer();
    ctx.PushLayer(0.5f); // wholly off the canvas: never drawn, its composite skipped
    ctx.FillRect(Rectangle{200, 200, 10, 10}, Color::Red);
    ctx.PopLayer();
    VGBatch& batch = ctx.GetBatch();
    REQUIRE(batch.layers.Size() == 3u);

    VGTargetConfig config;
    config.sampleCount = 4; // layer targets resolve their own multisampled draws
    config.depthStencilFormat = rhi::TextureFormat::Depth24PlusStencil8;
    const auto run = [&](rhi::ShaderModuleHandle layerShader, VGRenderer::RenderStats& layers,
                         VGRenderer::RenderStats& main)
    {
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 2, {}, {},
                                {}, config, {}, {}, {}, layerShader)
                    .IsOk());
        for (i32 frame = 0; frame < 3; ++frame) // the frame slots' targets are reused
        {
            renderer.BeginFrame(frame % 2);
            const VGRenderSlice slice = renderer.Prepare(batch, frame % 2, 64, 64);
            REQUIRE(slice.isValid);
            CHECK(slice.layerCount == 3);
            NullPass pass;
            REQUIRE(pass.Open(device));
            renderer.RenderLayers(*pass.encoder, frame % 2, slice);
            REQUIRE(pass.BeginPass());
            renderer.Render(*pass.pass, 64, 64, frame % 2, slice);
            pass.End(device);
            layers = renderer.LastLayerStats();
            main = renderer.LastRenderStats();
        }
        renderer.Dispose();
    };

    // With the composite shader: the two layers on the canvas are drawn (each its own fill, the
    // outer one also the inner one's composite); the target gets the white fill and the outer
    // composite, the off-canvas layer's composite skipped.
    {
        VGRenderer::RenderStats layers;
        VGRenderer::RenderStats main;
        run(layerFs, layers, main);
        CHECK(layers.layers == 2);
        CHECK(layers.drawn == 3);
        CHECK(layers.skipped == 0);
        CHECK(main.drawn == 2);
        CHECK(main.skipped == 1);
    }
    // Without it: no layer is drawn and every composite is skipped, never drawn by the default
    // shader (it would multiply the premultiplied colour again).
    {
        VGRenderer::RenderStats layers;
        VGRenderer::RenderStats main;
        run(rhi::ShaderModuleHandle{}, layers, main);
        CHECK(layers.layers == 0);
        CHECK(main.drawn == 1);
        CHECK(main.skipped == 2);
    }

    device.DestroyShaderModule(layerFs);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: a blurred layer runs two blur passes before its composite, or none without the shader")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle layerFs = MakeModule(device);
    rhi::ShaderModuleHandle blurVs = MakeModule(device);
    rhi::ShaderModuleHandle blurFs = MakeModule(device);

    VGContext ctx;
    ctx.SetLayers(true);
    ctx.PushLayer(1.0f, VGBlendMode::Normal, 3.0f);
    ctx.FillRect(Rectangle{20, 20, 16, 16}, Color::White);
    ctx.PopLayer();
    VGBatch& batch = ctx.GetBatch();

    VGTargetConfig config;
    config.sampleCount = 4; // the content resolves; the blur passes run single-sampled
    config.depthStencilFormat = rhi::TextureFormat::Depth24PlusStencil8;
    const auto run = [&](rhi::ShaderModuleHandle blurVertex, rhi::ShaderModuleHandle blurFragment, u64& passes)
    {
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1, {}, {}, {},
                                config, {}, {}, {}, layerFs, blurVertex, blurFragment)
                    .IsOk());
        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(batch, 0, 64, 64);
        REQUIRE(slice.isValid);
        rhi::null::NullCommandEncoder encoder;
        renderer.RenderLayers(encoder, 0, slice);
        passes = encoder.counters->Snapshot().renderPasses;
        CHECK(renderer.LastLayerStats().layers == 1);
        renderer.Dispose();
    };
    u64 blurred = 0;
    u64 sharp = 0;
    run(blurVs, blurFs, blurred);
    run(rhi::ShaderModuleHandle{}, rhi::ShaderModuleHandle{}, sharp);
    CHECK(blurred == 3); // the content, across, down
    CHECK(sharp == 1);   // the content alone: drawn, composited, not blurred

    device.DestroyShaderModule(blurFs);
    device.DestroyShaderModule(blurVs);
    device.DestroyShaderModule(layerFs);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: a colour filtered layer runs one colour pass, after its blur, or none without the shader")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle layerFs = MakeModule(device);
    rhi::ShaderModuleHandle blurVs = MakeModule(device);
    rhi::ShaderModuleHandle blurFs = MakeModule(device);
    rhi::ShaderModuleHandle colorFs = MakeModule(device);

    const auto run = [&](f32 blur, const foundation::vg::VGColorMatrix& color, rhi::ShaderModuleHandle colorFragment)
    {
        VGContext ctx;
        ctx.SetLayers(true);
        ctx.PushLayer(1.0f, VGBlendMode::Normal, blur, color);
        ctx.FillRect(Rectangle{20, 20, 16, 16}, Color::White);
        ctx.PopLayer();
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1, {}, {}, {}, VGTargetConfig{},
                                {}, {}, {}, layerFs, blurVs, blurFs, colorFragment)
                    .IsOk());
        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(ctx.GetBatch(), 0, 64, 64);
        REQUIRE(slice.isValid);
        rhi::null::NullCommandEncoder encoder;
        renderer.RenderLayers(encoder, 0, slice);
        const u64 passes = encoder.counters->Snapshot().renderPasses;
        CHECK(renderer.LastLayerStats().layers == 1);
        renderer.Dispose();
        return passes;
    };
    const foundation::vg::VGColorMatrix grey = foundation::vg::VGColorMatrix::Grayscale(1.0f);
    CHECK(run(0.0f, grey, colorFs) == 2);                               // the content, the colour
    CHECK(run(3.0f, grey, colorFs) == 4);                               // the content, across, down, the colour
    CHECK(run(0.0f, foundation::vg::VGColorMatrix{}, colorFs) == 1);    // the identity costs nothing
    CHECK(run(0.0f, grey, rhi::ShaderModuleHandle{}) == 1);             // no shader: drawn unfiltered

    device.DestroyShaderModule(colorFs);
    device.DestroyShaderModule(blurFs);
    device.DestroyShaderModule(blurVs);
    device.DestroyShaderModule(layerFs);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: a drop shadow is tinted in a colour pass and blurred when it blurs")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle layerFs = MakeModule(device);
    rhi::ShaderModuleHandle blurVs = MakeModule(device);
    rhi::ShaderModuleHandle blurFs = MakeModule(device);
    rhi::ShaderModuleHandle colorFs = MakeModule(device);

    const auto run = [&](f32 shadowBlur, const foundation::vg::VGColorMatrix& color)
    {
        foundation::vg::VGDropShadow shadow;
        shadow.offset = Float2{3.0f, 3.0f};
        shadow.blur = shadowBlur;
        shadow.color = Color::Black;
        VGContext ctx;
        ctx.SetLayers(true);
        ctx.PushLayer(1.0f, VGBlendMode::Normal, 0.0f, color, shadow);
        ctx.FillRect(Rectangle{20, 20, 16, 16}, Color::White);
        ctx.PopLayer();
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1, {}, {}, {}, VGTargetConfig{},
                                {}, {}, {}, layerFs, blurVs, blurFs, colorFs)
                    .IsOk());
        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(ctx.GetBatch(), 0, 64, 64);
        REQUIRE(slice.isValid);
        rhi::null::NullCommandEncoder encoder;
        renderer.RenderLayers(encoder, 0, slice);
        const u64 passes = encoder.counters->Snapshot().renderPasses;
        renderer.Dispose();
        return passes;
    };
    const foundation::vg::VGColorMatrix grey = foundation::vg::VGColorMatrix::Grayscale(1.0f);
    CHECK(run(0.0f, foundation::vg::VGColorMatrix{}) == 2); // the content, the tint
    CHECK(run(2.0f, foundation::vg::VGColorMatrix{}) == 4); // the content, the tint, across, down
    CHECK(run(2.0f, grey) == 5);                            // the filter before the shadow

    device.DestroyShaderModule(colorFs);
    device.DestroyShaderModule(blurFs);
    device.DestroyShaderModule(blurVs);
    device.DestroyShaderModule(layerFs);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: pass targets configure, create, resize and describe the quality pass")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    VGPassTargets targets;
    CHECK_FALSE(targets.IsValid());
    CHECK(targets.ConfigFor().sampleCount == 1u); // off: a plain pass

    targets.Configure(device);
    REQUIRE(targets.IsValid());
    CHECK(targets.StencilFormat() != rhi::TextureFormat::Undefined);
    const VGTargetConfig config = targets.ConfigFor();
    CHECK(config.sampleCount == u32{kVGPassTargetsDefaultSamples}); // a copy: a DLL exports no definition to bind
    CHECK(config.depthStencilFormat == targets.StencilFormat());

    REQUIRE(targets.Create(rhi::TextureFormat::BGRA8Unorm, 64, 32));
    CHECK(targets.Matches(64, 32));
    CHECK_FALSE(targets.NeedsResize(64, 32));
    CHECK(targets.NeedsResize(80, 32));
    CHECK_FALSE(targets.NeedsResize(0, 0)); // a minimised window keeps its targets
    REQUIRE(targets.Resize(80, 32));
    CHECK(targets.Matches(80, 32));

    // A zero size creates nothing, and leaves the targets off until the next Create.
    CHECK_FALSE(targets.Create(rhi::TextureFormat::BGRA8Unorm, 0, 0));
    CHECK_FALSE(targets.Matches(80, 32));
    CHECK_FALSE(targets.NeedsResize(80, 32));
    // A resize does not bring targets that are off back (a host resizing after a failed Create).
    CHECK_FALSE(targets.Resize(96, 48));
    CHECK_FALSE(targets.Matches(96, 48));
}

TEST_CASE("vg.renderer: a premultiplied image draws through the composite shader with its own texture, or not at all")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle layerFs = MakeModule(device);
    REQUIRE(layerFs.IsValid());

    static const u8 pixels[16]{};
    const image::OwnedImageData picture(2, 2, image::PixelFormat::RGBA8, Span<const u8>(pixels, 16));
    VGContext ctx;
    ctx.FillRect(Rectangle{0, 0, 8, 8}, Color::White);
    ctx.DrawImagePremultiplied(&picture, Rectangle{10, 10, 20, 20}, Rectangle{0, 0, 2, 2});
    VGBatch& batch = ctx.GetBatch();

    const auto run = [&](rhi::ShaderModuleHandle layerShader)
    {
        VGRenderer renderer{DefaultAllocator()};
        REQUIRE(renderer
                    .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 2, {}, {}, {},
                                VGTargetConfig{}, {}, {}, {}, layerShader)
                    .IsOk());
        renderer.BeginFrame(0);
        const VGRenderSlice slice = renderer.Prepare(batch, 0, 64, 64);
        REQUIRE(slice.isValid);
        CHECK(slice.layerCount == 0);
        NullPass pass;
        REQUIRE(pass.Open(device));
        renderer.RenderLayers(*pass.encoder, 0, slice);
        REQUIRE(pass.BeginPass());
        renderer.Render(*pass.pass, 64, 64, 0, slice);
        pass.End(device);
        const VGRenderer::RenderStats stats = renderer.LastRenderStats();
        renderer.Dispose();
        return stats;
    };
    const VGRenderer::RenderStats with = run(layerFs);
    CHECK(with.drawn == 2); // the fill and the picture, no layer target asked for
    CHECK(with.skipped == 0);
    // Without the composite shader the picture is skipped, never premultiplied again by the
    // default one.
    const VGRenderer::RenderStats without = run(rhi::ShaderModuleHandle{});
    CHECK(without.drawn == 1);
    CHECK(without.skipped == 1);

    device.DestroyShaderModule(layerFs);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}

TEST_CASE("vg.renderer: a batch the slot already holds is not uploaded again")
{
    // A window whose GUI did not change draws its last batch again: the slot's buffers hold it from
    // the last frame that used the slot, so nothing is written. What changes the bytes (a Clear and
    // a redraw, another extent) uploads, and a slice that differs forgets the ones after it, whose
    // bytes it may write over.
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    VGRenderer renderer{DefaultAllocator()};
    REQUIRE(renderer.Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, /*frameCount*/ 2).IsOk());

    VGContext window;
    window.FillRect(Rectangle{10, 10, 100, 50}, Color::Red);
    window.FillCircle(Float2{50, 50}, 20, Color::Blue);
    VGContext popup;
    popup.FillRect(Rectangle{0, 0, 10, 10}, Color::Green);

    renderer.BeginFrame(0);
    const VGRenderSlice first = renderer.Prepare(window.GetBatch(), 0, 800, 600);
    REQUIRE(first.isValid);
    CHECK(renderer.GeometryUploadCount() == 1u);
    renderer.BeginFrame(1); // the other slot holds nothing yet
    (void)renderer.Prepare(window.GetBatch(), 1, 800, 600);
    CHECK(renderer.GeometryUploadCount() == 2u);

    // The same batch in slot 0 again: already there, and the slice is the same.
    renderer.BeginFrame(0);
    const VGRenderSlice again = renderer.Prepare(window.GetBatch(), 0, 800, 600);
    CHECK(renderer.GeometryUploadCount() == 2u);
    CHECK(again.isValid);
    CHECK(again.vertexByteOffset == first.vertexByteOffset);
    CHECK(again.indexByteOffset == first.indexByteOffset);
    CHECK(again.drawCommandCount == first.drawCommandCount);

    // Another extent decides its layers' bounds: uploaded.
    renderer.BeginFrame(0);
    (void)renderer.Prepare(window.GetBatch(), 0, 640, 480);
    CHECK(renderer.GeometryUploadCount() == 3u);

    // Two slices in slot 1, both kept; then the first redrawn, which forgets the second.
    renderer.BeginFrame(1);
    (void)renderer.Prepare(window.GetBatch(), 1, 800, 600);
    (void)renderer.Prepare(popup.GetBatch(), 1, 800, 600);
    CHECK(renderer.GeometryUploadCount() == 4u); // the window held, the popup written
    renderer.BeginFrame(1);
    (void)renderer.Prepare(window.GetBatch(), 1, 800, 600);
    (void)renderer.Prepare(popup.GetBatch(), 1, 800, 600);
    CHECK(renderer.GeometryUploadCount() == 4u); // both held
    window.Clear();
    window.FillRect(Rectangle{10, 10, 100, 50}, Color::Red);
    window.FillCircle(Float2{50, 50}, 20, Color::Blue);
    renderer.BeginFrame(1);
    (void)renderer.Prepare(window.GetBatch(), 1, 800, 600);
    (void)renderer.Prepare(popup.GetBatch(), 1, 800, 600);
    CHECK(renderer.GeometryUploadCount() == 6u); // a new revision, and the popup after it

    renderer.Dispose();
    device.DestroyShaderModule(vs);
    device.DestroyShaderModule(fs);
}

TEST_CASE("vg.renderer: the scissor is set only where the clip changes, and binds survive a pipeline switch")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    rhi::ShaderModuleHandle vs = MakeModule(device);
    rhi::ShaderModuleHandle fs = MakeModule(device);
    rhi::ShaderModuleHandle boxVs = MakeModule(device);
    rhi::ShaderModuleHandle boxFs = MakeModule(device);
    VGRenderer renderer{DefaultAllocator()};
    VGTargetConfig config;
    REQUIRE(renderer
                .Initialize(device, vs, fs, rhi::TextureFormat::BGRA8UnormSrgb, 1, {}, {}, {}, config, {}, boxVs, boxFs)
                .IsOk());

    // Three unclipped shapes, then two inside one clip rect, then one unclipped again: three
    // scissors (the viewport, the clip, the viewport).
    VGContext ctx;
    ctx.FillRect(Rectangle{0, 0, 8, 8}, Color::Red);
    ctx.FillCircle(Float2{20, 20}, 4, Color::Blue);
    ctx.FillRect(Rectangle{30, 0, 8, 8}, Color::Green);
    ctx.PushClipRect(Rectangle{0, 32, 32, 32});
    ctx.FillRect(Rectangle{0, 32, 8, 8}, Color::Red);
    ctx.FillCircle(Float2{20, 50}, 4, Color::Blue);
    ctx.PopClip();
    ctx.FillRect(Rectangle{40, 40, 8, 8}, Color::Green);

    renderer.BeginFrame(0);
    const VGRenderSlice slice = renderer.Prepare(ctx.GetBatch(), 0, 64, 64);
    REQUIRE(slice.isValid);
    NullPass pass;
    REQUIRE(pass.Begin(device));
    renderer.Render(*pass.pass, 64, 64, 0, slice);
    CHECK(renderer.LastRenderStats().drawn >= 3);
    CHECK(renderer.LastRenderStats().scissors == 3);

    // A box between two fills switches pipeline twice; the one texture stays bound throughout.
    VGContext boxes;
    boxes.SetAnalyticBoxes(true);
    boxes.FillRect(Rectangle{0, 0, 8, 8}, Color::Red);
    boxes.DrawBox(Rectangle{10, 10, 20, 20}, CornerRadii(4.0f), Color::Blue);
    boxes.FillRect(Rectangle{40, 40, 8, 8}, Color::Green);
    renderer.BeginFrame(0);
    const VGRenderSlice mixed = renderer.Prepare(boxes.GetBatch(), 0, 64, 64);
    REQUIRE(mixed.isValid);
    const u64 pipelinesBefore = device.Counters().pipelineBinds;
    const u64 bindsBefore = device.Counters().bindGroupBinds;
    renderer.Render(*pass.pass, 64, 64, 0, mixed);
    CHECK(renderer.LastRenderStats().drawn == 3);
    CHECK(device.Counters().pipelineBinds - pipelinesBefore >= 3u);
    CHECK(device.Counters().bindGroupBinds - bindsBefore == 1u);
    pass.End(device);

    renderer.Dispose();
    device.DestroyShaderModule(boxFs);
    device.DestroyShaderModule(boxVs);
    device.DestroyShaderModule(fs);
    device.DestroyShaderModule(vs);
}
