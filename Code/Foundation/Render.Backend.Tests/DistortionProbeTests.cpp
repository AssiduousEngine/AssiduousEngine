// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell
// The distortion layer on a real device: a draw that writes an offset moves the picture behind it
// by that much, and an offset that lands on something in front of the distortion leaves the pixel
// as it was, while one that lands on something behind it, however near, still bends.
//
// The scene is a wall split red on the left and green on the right, seen straight on. A test
// renderer draws one distortion plane across the whole view, a unit in front of the wall, writing
// a rightward offset of a quarter of the image and its own depth; or sprites distort it, with
// their three shapes. Only horizontal offsets are used, so the answer does not depend on which way
// a backend stores its rows. Vulkan.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
import foundation.core;
import foundation.rhi;
import foundation.rhi.vulkan;
import foundation.rhi.testsupport;
import foundation.geometry;
import foundation.materials;
import foundation.materials.pipelinecache;
import foundation.shaders;
import foundation.shaders.system;
import foundation.render;
import foundation.rendergraph;
using namespace foundation::core;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace testsupport = foundation::rhi::testsupport;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace shaders = foundation::shaders;
namespace
{
    constexpr u32 kSize = 64;
    // A quarter of the image to the right, in its texture coordinates.
    constexpr f32 kOffset = 0.25f;
    constexpr f32 kCameraZ = 5.0f;
    // A pixel left of the middle, on the red half, whose offset lands on the green half.
    constexpr u32 kProbeX = 24;

    // Draws each of its items as one triangle over the whole view at a fixed depth, writing a fixed
    // offset and that depth: the least a distortion draw can be, so the probe tests the layer and
    // not a shape.
    class OffsetRenderer final : public Renderer
    {
    public:
        OffsetRenderer(rhi::Device& device, shaders::ShaderSystem& shaderSystem, f32 depth)
            : m_device(&device), m_shaders(&shaderSystem)
        {
            String vs = Format(u8"float4 main(uint vid : SV_VertexID) : SV_Position {{\n"
                               u8"    float2 raw = float2((vid << 1) & 2, vid & 2);\n"
                               u8"    return float4(raw * 2.0 - 1.0, {}, 1.0);\n"
                               u8"}}\n",
                               depth);
            String ps = Format(u8"float4 main(float4 pos : SV_Position) : SV_Target {{\n"
                               u8"    return float4({}, 0.0, 0.0, pos.z);\n"
                               u8"}}\n",
                               kOffset);
            m_shaders->RegisterSource(kShader, shaders::ShaderStage::Vertex, vs.AsView(), u8"main");
            m_shaders->RegisterSource(kShader, shaders::ShaderStage::Fragment, ps.AsView(), u8"main");

            rhi::PipelineLayoutDesc pld{};
            REQUIRE(m_device->CreatePipelineLayout(pld, m_layout).IsOk());
            rhi::BufferDesc bd{};
            bd.size = sizeof(u16) * 3;
            bd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryLocation::CpuToGpu;
            bd.label = u8"probe.distortion.indices";
            REQUIRE(m_device->CreateBuffer(bd, m_indices).IsOk());
            void* mapped = m_device->Map(m_indices);
            REQUIRE(mapped != nullptr);
            const u16 indices[] = {0, 1, 2};
            MemCopy(mapped, indices, sizeof(indices));
            m_device->Unmap(m_indices);
        }
        ~OffsetRenderer() override
        {
            if (m_pipeline.IsValid())
            {
                m_device->DestroyRenderPipeline(m_pipeline);
            }
            if (m_layout.IsValid())
            {
                m_device->DestroyPipelineLayout(m_layout);
            }
            if (m_indices.IsValid())
            {
                m_device->DestroyBuffer(m_indices);
            }
        }
        OffsetRenderer(const OffsetRenderer&) = delete;
        OffsetRenderer& operator=(const OffsetRenderer&) = delete;

        [[nodiscard]] Span<const RenderCategory> SupportedCategories() const override
        {
            static const RenderCategory kCats[] = {RenderCategories::Distortion};
            return Span<const RenderCategory>{kCats, 1};
        }

        void Resolve(const RenderRecordContext& ctx, Span<const DrawItem> items,
                     Array<ResolvedDraw>& out) override
        {
            if (!m_pipeline.IsValid())
            {
                m_pipeline = MakePipeline(ctx.colorFormat, ctx.depthFormat);
            }
            for (usize i = 0; i < items.Size(); ++i)
            {
                ResolvedDraw draw{};
                draw.pso = m_pipeline;
                draw.indexBuffer = m_indices;
                draw.indexFormat = rhi::IndexFormat::UInt16;
                draw.indexCount = 3;
                out.PushBack(draw);
            }
        }

    private:
        static constexpr StringView kShader = u8"probe_distortion_offset";

        // Into the offset image as every distortion draws, the offsets added and its depth kept in
        // alpha, and depth tested without writing, so the scene in front hides it.
        rhi::RenderPipelineHandle MakePipeline(rhi::TextureFormat colorFormat, rhi::TextureFormat depthFormat)
        {
            rhi::ShaderModuleHandle vs = m_shaders->GetVariant(kShader, shaders::ShaderStage::Vertex,
                                                               shaders::ShaderFlags::None);
            rhi::ShaderModuleHandle ps = m_shaders->GetVariant(kShader, shaders::ShaderStage::Fragment,
                                                               shaders::ShaderFlags::None);
            REQUIRE(vs.IsValid());
            REQUIRE(ps.IsValid());
            rhi::ColorTargetState color{};
            color.format = colorFormat;
            color.blend = rhi::BlendState::AdditiveMaxAlpha();
            rhi::FragmentState frag{};
            frag.shader = rhi::StageOf(ps, rhi::ShaderStage::Fragment);
            frag.targets = Span<const rhi::ColorTargetState>{&color, 1};
            rhi::DepthStencilState ds{};
            ds.format = depthFormat;
            ds.depthTestEnabled = true;
            ds.depthWriteEnabled = false;
            ds.depthCompare = rhi::depth::NearerOrEqual();
            rhi::RenderPipelineDesc pd{};
            pd.layout = m_layout;
            pd.vertex.shader = rhi::StageOf(vs, rhi::ShaderStage::Vertex);
            pd.fragment = frag;
            pd.depthStencil = ds;
            pd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            pd.primitive.cullMode = rhi::CullMode::None;
            pd.label = u8"probe.distortion";
            rhi::RenderPipelineHandle pipeline{};
            REQUIRE(m_device->CreateRenderPipeline(pd, pipeline).IsOk());
            return pipeline;
        }

        rhi::Device* m_device;
        shaders::ShaderSystem* m_shaders;
        rhi::PipelineLayoutHandle m_layout{};
        rhi::RenderPipelineHandle m_pipeline{};
        rhi::BufferHandle m_indices{};
    };

    // A 2 x 2 texture of one colour, red and green as given, blue full with both full, else
    // nought, and alpha full. The caller destroys both.
    rhi::TextureHandle MakeTexture(rhi::Device& device, rhi::TextureFormat format, u8 red, u8 green,
                                   rhi::TextureViewHandle& view)
    {
        rhi::TextureDesc td{};
        td.format = format;
        td.width = 2;
        td.height = 2;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        td.label = u8"probe.white";
        rhi::TextureHandle texture{};
        REQUIRE(device.CreateTexture(td, texture).IsOk());
        const u8 blue = (red == 255 && green == 255) ? 255 : 0;
        u8 pixels[2 * 2 * 4];
        for (u32 i = 0; i < 4; ++i)
        {
            pixels[i * 4 + 0] = red;
            pixels[i * 4 + 1] = green;
            pixels[i * 4 + 2] = blue;
            pixels[i * 4 + 3] = 255;
        }
        rhi::Queue* queue = device.GetQueue(rhi::QueueType::Graphics);
        rhi::TransferBatch* batch = nullptr;
        REQUIRE(queue->CreateTransferBatch(batch).IsOk());
        rhi::TextureDataLayout layout{};
        layout.bytesPerRow = 2 * 4;
        layout.rowsPerImage = 2;
        batch->WriteTexture(texture, Span<const u8>{pixels, sizeof(pixels)}, layout, rhi::Extent3D{2, 2, 1});
        REQUIRE(batch->Submit().IsOk());
        queue->DestroyTransferBatch(batch);
        rhi::TextureViewDesc vd{};
        vd.format = format;
        REQUIRE(device.CreateTextureView(texture, vd, view).IsOk());
        return texture;
    }

    // Sprites a unit in front of the wall, facing the camera.
    enum class SpriteDraw
    {
        None,
        OffsetMap,
        Ring,
        Swirl,
    };

    struct Probe
    {
        bool plane = false;       // the offset renderer's plane over the whole view
        bool nearQuad = false;    // a blue quad in front of the plane, over where the offset lands
        bool greenNearer = false; // the green half half a unit nearer, still behind the plane
        SpriteDraw sprite = SpriteDraw::None;
    };

    // Renders the scene twice into a fresh sRGB target and answers the probe pixel's bytes.
    FixedArray<u8, 4> Render(rhi::Device& device, const Probe& probe)
    {
        FixedArray<u8, 4> pixel{};
        shaders::ShaderSystemHost host{DefaultAllocator()};
        if (!host.Initialize(device, testsupport::DataFileSystem()))
        {
            MESSAGE("shader system unavailable - skipped");
            return pixel;
        }
        {
            shaders::ShaderSystem& shaderSystem = *host.System();
            materials::PipelineStateCache psoCache(shaderSystem, device);
            materials::MaterialSystem materialSystem;
            REQUIRE(materialSystem.Initialize(device).IsOk());
            MeshRenderer meshRenderer(DefaultAllocator(), device, shaderSystem, psoCache, materialSystem, 2);
            REQUIRE(meshRenderer.Initialize().IsOk());

            const Float4x4 view = Float4x4::LookAtRH(Float3{0, 0, kCameraZ}, Float3{0, 0, 0}, Float3{0, 1, 0});
            const Float4x4 projection = Float4x4::PerspectiveFovRH(1.0472f, 1.0f, 0.1f, 100.0f);
            // The plane a unit in front of the wall, as the backend's depth sees it.
            const Float4x4 viewProj = view * projection;
            const Float3 at{0.0f, 0.0f, 1.0f};
            const f32 clipZ = at.x * viewProj.m[0][2] + at.y * viewProj.m[1][2] + at.z * viewProj.m[2][2] +
                              viewProj.m[3][2];
            const f32 clipW = at.x * viewProj.m[0][3] + at.y * viewProj.m[1][3] + at.z * viewProj.m[2][3] +
                              viewProj.m[3][3];
            OffsetRenderer offsetRenderer(device, shaderSystem, clipZ / clipW);

            SpriteRenderer spriteRenderer(device, shaderSystem, 2);
            REQUIRE(spriteRenderer.Initialize().IsOk());
            RendererRegistry registry;
            registry.Register(&meshRenderer);
            registry.Register(&offsetRenderer);
            registry.Register(&spriteRenderer);
            TonemapPass tonemap(device, shaderSystem, 2);
            REQUIRE(tonemap.Initialize().IsOk());
            DistortionPass distortion(device, shaderSystem, 2);
            REQUIRE(distortion.Initialize().IsOk());
            RenderFrame frame(DefaultAllocator(), device, registry, 2, nullptr, &tonemap);
            frame.SetDistortion(&distortion);

            rhi::TextureViewHandle whiteView{};
            rhi::TextureHandle white =
                MakeTexture(device, rhi::TextureFormat::RGBA8UnormSrgb, 255, 255, whiteView);
            // An offset map pointing right: red full, green at the half that means nothing.
            rhi::TextureViewHandle rightwardView{};
            rhi::TextureHandle rightward =
                MakeTexture(device, rhi::TextureFormat::RGBA8Unorm, 255, 128, rightwardView);
            const auto unlit = [&](StringView name, Float4 colour)
            {
                RefPtr<materials::Material> material = materials::CreateUnlit(name, colour);
                material->SetDefaultTexture(u8"AlbedoMap", whiteView);
                return material;
            };
            RefPtr<materials::Material> red = unlit(u8"probe.red", Float4{1, 0, 0, 1});
            RefPtr<materials::Material> green = unlit(u8"probe.green", Float4{0, 1, 0, 1});
            RefPtr<materials::Material> blue = unlit(u8"probe.blue", Float4{0, 0, 1, 1});
            RefPtr<geometry::StaticMesh> wallHalf = geometry::Primitives::Quad(DefaultAllocator(), 3.0f, 6.0f);
            RefPtr<geometry::StaticMesh> small = geometry::Primitives::Quad(DefaultAllocator(), 0.6f, 0.6f);

            ExtractedScene scene{DefaultAllocator()};
            const auto add = [&](geometry::StaticMesh* mesh, Float3 position, materials::Material* material)
            {
                MeshRenderData* rd = scene.Add<MeshRenderData>();
                rd->world = Float4x4::Translation(position);
                rd->worldCenter = position;
                rd->worldRadius = 4.0f;
                rd->mesh = mesh;
                rd->material = material;
                rd->rendererId = meshRenderer.RendererId();
                rd->category = RenderCategories::Opaque;
            };
            add(wallHalf.Get(), Float3{-1.5f, 0.0f, 0.0f}, red.Get());
            add(wallHalf.Get(), Float3{1.5f, 0.0f, probe.greenNearer ? 0.5f : 0.0f}, green.Get());
            // Two units in front of the wall, so nearer than the plane, over the point the probe's
            // offset lands on and not over the probe itself.
            if (probe.nearQuad)
            {
                add(small.Get(), Float3{0.5f, 0.0f, 2.0f}, blue.Get());
            }
            if (probe.plane)
            {
                RenderData* plane = scene.Add<RenderData>();
                plane->category = RenderCategories::Distortion;
                plane->rendererId = offsetRenderer.RendererId();
                plane->worldCenter = Float3{0.0f, 0.0f, 1.0f};
                plane->worldRadius = 10.0f;
            }

            // The probe's point on the sprites' plane: at four units from the camera, the view's half
            // width is 4 tan 30 degrees, and the probe is 0.22 of it left of the middle.
            constexpr f32 kProbeWorldX = -0.508f;
            const auto addSprite = [&](Float3 at, f32 size, materials::DistortionShape shape,
                                       rhi::TextureViewHandle picture)
            {
                SpriteRenderData* sprite = scene.Add<SpriteRenderData>();
                sprite->worldCenter = at;
                sprite->worldRadius = size;
                sprite->size = Float2{size, size};
                sprite->category = RenderCategories::Distortion;
                sprite->rendererId = spriteRenderer.RendererId();
                sprite->texture = picture;
                sprite->distortion.shape = shape;
                sprite->distortion.strength = 1.15f;
                sprite->distortion.radius = 0.5f;
                sprite->distortion.width = 0.25f;
            };
            // 1.15 units at four units from the camera is a quarter of this view.
            switch (probe.sprite)
            {
            case SpriteDraw::OffsetMap:
                addSprite(Float3{0.0f, 0.0f, 1.0f}, 10.0f, materials::DistortionShape::Texture, rightwardView);
                break;
            // Four units across, so the probe, one unit from the centre, sits halfway out.
            case SpriteDraw::Ring:
                addSprite(Float3{kProbeWorldX - 1.0f, 0.0f, 1.0f}, 4.0f, materials::DistortionShape::Ring, {});
                break;
            case SpriteDraw::Swirl:
                addSprite(Float3{kProbeWorldX, 1.0f, 1.0f}, 4.0f, materials::DistortionShape::Swirl, {});
                break;
            case SpriteDraw::None:
                break;
            }

            ViewCamera camera;
            camera.view = view;
            camera.projection = projection;
            camera.farZ = 100.0f;

            rhi::TextureDesc td{};
            td.format = rhi::TextureFormat::RGBA8UnormSrgb;
            td.width = kSize;
            td.height = kSize;
            td.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySrc;
            td.label = u8"distortion.target";
            rhi::TextureHandle target{};
            REQUIRE(device.CreateTexture(td, target).IsOk());
            rhi::TextureViewDesc vd{};
            vd.format = rhi::TextureFormat::RGBA8UnormSrgb;
            rhi::TextureViewHandle targetView{};
            REQUIRE(device.CreateTextureView(target, vd, targetView).IsOk());
            rhi::CommandPool* pool = nullptr;
            REQUIRE(device.CreateCommandPool(rhi::QueueType::Graphics, pool).IsOk());
            rhi::Fence* fence = nullptr;
            REQUIRE(device.CreateFence(0, fence).IsOk());
            rhi::Queue* queue = device.GetQueue(rhi::QueueType::Graphics);
            REQUIRE(queue != nullptr);

            ViewSettings settings;
            settings.clear = rhi::ClearColor::Black();
            settings.targetTexture = target;
            settings.targetFinalState = rhi::ResourceState::CopySrc;
            settings.post.taaEnabled = false;
            settings.post.bloomEnabled = false;
            for (u32 i = 0; i < 2; ++i)
            {
                rhi::CommandEncoder* encoder = nullptr;
                REQUIRE(pool->CreateEncoder(encoder).IsOk());
                settings.targetCurrentState = (i == 0) ? rhi::ResourceState::Undefined : rhi::ResourceState::CopySrc;
                frame.Begin(*encoder, i % 2);
                frame.AddView(scene, camera, settings, targetView, rhi::TextureFormat::RGBA8UnormSrgb, kSize, kSize);
                frame.End();
                rhi::CommandBuffer* commandBuffer = encoder->Finish();
                REQUIRE(commandBuffer != nullptr);
                rhi::CommandBuffer* commandBuffers[] = {commandBuffer};
                queue->Submit(Span<rhi::CommandBuffer* const>(commandBuffers, 1), fence, i + 1);
                REQUIRE(fence->Wait(i + 1, ~0ull));
                pool->DestroyEncoder(encoder);
            }
            const testsupport::CapturedImage img = testsupport::Readback(device, target, kSize, kSize);
            REQUIRE(img.valid);
            const u8* p = img.At(kProbeX, kSize / 2);
            for (usize c = 0; c < 4; ++c)
            {
                pixel[c] = p[c];
            }

            device.WaitIdle();
            device.DestroyFence(fence);
            device.DestroyCommandPool(pool);
            device.DestroyTextureView(targetView);
            device.DestroyTexture(target);
            device.DestroyTextureView(whiteView);
            device.DestroyTexture(white);
            device.DestroyTextureView(rightwardView);
            device.DestroyTexture(rightward);
        }
        host.Shutdown();
        return pixel;
    }

    // Runs `body` with a Vulkan device, or says why it cannot.
    template <typename Body>
    void OnVulkan(Body body)
    {
        rhi::Backend* vulkan = nullptr;
        (void)rhi::vk::CreateBackend(rhi::vk::VkBackendDesc{}, vulkan);
        if (rhi::Device* device = vulkan != nullptr ? testsupport::MakeTestDevice(vulkan) : nullptr)
        {
            body(*device);
            device->Destroy();
        }
        else
        {
            MESSAGE("Vulkan unavailable - distortion probe skipped");
        }
        if (vulkan != nullptr)
        {
            vulkan->Destroy();
        }
    }
}

TEST_CASE("distortion probe: a distortion moves the picture behind it by its offset")
{
    OnVulkan(
        [](rhi::Device& device)
        {
            const FixedArray<u8, 4> still = Render(device, Probe{});
            INFO("undistorted ", static_cast<u32>(still[0]), ", ", static_cast<u32>(still[1]));
            CHECK((still[0] > 100 && still[1] < 50)); // red

            Probe probe;
            probe.plane = true;
            const FixedArray<u8, 4> bent = Render(device, probe);
            INFO("distorted ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}

TEST_CASE("distortion probe: an offset landing on something in front of the distortion leaves the pixel as it was")
{
    // A blue quad in front of the plane covers the point the probe's offset lands on. Its colour
    // must not be pulled into the pixel, which shows the wall further back.
    OnVulkan(
        [](rhi::Device& device)
        {
            Probe probe;
            probe.plane = true;
            probe.nearQuad = true;
            const FixedArray<u8, 4> guarded = Render(device, probe);
            INFO("guarded ", static_cast<u32>(guarded[0]), ", ", static_cast<u32>(guarded[1]), ", ",
                 static_cast<u32>(guarded[2]));
            CHECK(guarded[2] < 50); // no blue pulled in
            CHECK((guarded[0] > 100 && guarded[1] < 50)); // the pixel's own red
        });
}

TEST_CASE("distortion probe: an offset landing on something nearer but behind the distortion still bends")
{
    // The green half stands half a unit nearer than the red, still behind the plane, as a floor
    // sloping toward the camera stands nearer at the bottom of the view than a ring lying on it.
    // The offset lands on something nearer than what the pixel shows, but behind what distorts.
    OnVulkan(
        [](rhi::Device& device)
        {
            Probe probe;
            probe.plane = true;
            probe.greenNearer = true;
            const FixedArray<u8, 4> bent = Render(device, probe);
            INFO("distorted ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}

TEST_CASE("distortion probe: a sprite reading its picture as an offset map moves the picture")
{
    // A camera facing sprite whose offset map points right moves the picture by its strength in
    // world units on the sprite, from the red half onto the green.
    OnVulkan(
        [](rhi::Device& device)
        {
            Probe probe;
            probe.sprite = SpriteDraw::OffsetMap;
            const FixedArray<u8, 4> bent = Render(device, probe);
            INFO("distorted ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}

TEST_CASE("distortion probe: a ring pushes the picture away from its centre")
{
    // A ring sprite whose centre is left of the probe, with the probe on its ring, pushes the
    // probe's picture outward, to the right, onto the green half.
    OnVulkan(
        [](rhi::Device& device)
        {
            Probe probe;
            probe.sprite = SpriteDraw::Ring;
            const FixedArray<u8, 4> bent = Render(device, probe);
            INFO("pushed out ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}

TEST_CASE("distortion probe: a swirl turns the picture about its centre")
{
    // A swirl whose centre is straight above the probe turns the probe's picture counter
    // clockwise about it, which below the centre is to the right, onto the green half. Read with
    // up and down swapped, it would turn left and stay red.
    OnVulkan(
        [](rhi::Device& device)
        {
            Probe probe;
            probe.sprite = SpriteDraw::Swirl;
            const FixedArray<u8, 4> bent = Render(device, probe);
            INFO("turned ", static_cast<u32>(bent[0]), ", ", static_cast<u32>(bent[1]));
            CHECK((bent[1] > 100 && bent[0] < 50)); // green
        });
}
