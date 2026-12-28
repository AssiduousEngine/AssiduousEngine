// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// A sprite drawing a frame of an atlas, the pivot a sprite stands on, and a sprite saved before the
// atlas reading as the centred texture it was, the roll that turns a sprite about its facing, and
// the blend, a distortion among its settings.

#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

import foundation.core;
import foundation.scene;
import foundation.render;
import foundation.rhi;
import foundation.texture.resource;
import foundation.sprites;
import foundation.sprites.resource;
import foundation.resource;
import engine.render;
import foundation.materials;

using namespace foundation::core;
using namespace engine::render;
using namespace foundation::render;
namespace rhi = foundation::rhi;
namespace scene = foundation::scene;
namespace sprites = foundation::sprites;

namespace
{
    bool Near(f32 a, f32 b) { return Abs(a - b) < 1e-5f; }
}

TEST_CASE("sprite: a sprite draws its atlas frame standing on its pivot")
{
    // The sheet's texture with no device: extraction only passes its view along. The sheet's size
    // is left to the texture; a 32 by 48 picture trimmed to 20 by 30, stored turned.
    const rhi::TextureViewHandle sheetView{7, 1};
    const rhi::SamplerHandle sheetSampler{9, 1};
    RefPtr<foundation::texture::Texture> sheet = MakeRef<foundation::texture::Texture>(DefaultAllocator());
    sheet->Adopt(nullptr, rhi::TextureHandle{}, sheetView, sheetSampler, 128, 64, rhi::TextureFormat::RGBA8Unorm);
    sprites::SpriteAtlasSource source;
    source.pixelsPerUnit = 16.0f;
    source.frames.PushBack(sprites::SpriteFrame{String(u8"idle_0.png"), 36, 2, 20, 30, Float2{1.0f, -4.0f}, 32, 48, true});
    RefPtr<sprites::SpriteAtlas> atlas = MakeRef<sprites::SpriteAtlas>(DefaultAllocator());
    atlas->Adopt(source);
    atlas->TextureRef() = sheet;

    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* manager = scene.AddSystem<SpriteComponentManager>();
    const scene::EntityHandle hero = scene.CreateEntity(u8"Hero");
    SpriteComponent& sprite = manager->Add(hero);
    sprite.atlas = atlas;
    sprite.frame = String(u8"idle_0.png");
    sprite.pivot = Float2{0.5f, 0.0f};
    scene.UpdateTransforms();

    {
        ExtractedScene out{DefaultAllocator()};
        ExtractSpritesInto(scene, out, 1);
        REQUIRE(out.Items().Size() == 1u);
        const auto* data = static_cast<const SpriteRenderData*>(out.Items()[0]);
        CHECK(data->texture == sheetView);
        CHECK(data->sampler == sheetSampler); // the sheet's own sampling
        CHECK(Near(data->size.x, 20.0f / 16.0f));
        CHECK(Near(data->size.y, 30.0f / 16.0f));
        CHECK(Near(data->offset.x, 1.0f / 16.0f));
        CHECK(Near(data->offset.y, 20.0f / 16.0f));
        CHECK(Near(data->uvRect.x, 36.0f / 128.0f));
        CHECK(Near(data->uvRect.y, 2.0f / 64.0f));
        CHECK(Near(data->uvRect.z, 30.0f / 128.0f));
        CHECK(Near(data->uvRect.w, 20.0f / 64.0f));
        CHECK(data->uvRotated);
    }

    // A frame the atlas does not have draws nothing, as an unset texture does.
    manager->Edit(hero)->frame = String(u8"missing");
    {
        ExtractedScene out{DefaultAllocator()};
        ExtractSpritesInto(scene, out, 1);
        CHECK(out.Items().Size() == 0u);
    }
}

TEST_CASE("sprite: a whole texture stands on its pivot too")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    SpriteComponent& sprite = scene.AddSystem<SpriteComponentManager>()->Add(scene.CreateEntity(u8"Sign"));
    sprite.texture = rhi::TextureViewHandle{1, 1};
    sprite.size = Float2{2.0f, 4.0f};
    sprite.pivot = Float2{0.0f, 0.0f};
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractSpritesInto(scene, out, 1);
    REQUIRE(out.Items().Size() == 1u);
    const auto* data = static_cast<const SpriteRenderData*>(out.Items()[0]);
    CHECK(Near(data->size.x, 2.0f));
    CHECK(Near(data->size.y, 4.0f));
    CHECK(Near(data->offset.x, 1.0f));
    CHECK(Near(data->offset.y, 2.0f));
    CHECK_FALSE(data->uvRotated);
    CHECK_FALSE(data->sampler.IsValid()); // a raw view has no asset to say how it samples
}

TEST_CASE("sprite: a v0 sprite record reads as a centred texture")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<SpriteComponent>();
    CHECK(type.dataVersion == 4u);
    CHECK(type.minReadDataVersion == 0u);
    // A v0 record's fields, then a value past them, which reading the record must not consume.
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        foundation::resource::Ref<foundation::texture::Texture> texture;
        Float2 size{2.0f, 3.0f};
        Float4 uvRect{0.0f, 0.0f, 0.5f, 0.5f};
        Color tint{1.0f, 1.0f, 1.0f, 1.0f};
        u32 orientation = 2;
        bool additive = true;
        bool visible = true;
        u32 trailing = 77;
        foundation::core::Serialize(writer, "texture", texture);
        foundation::core::Serialize(writer, "size", size);
        foundation::core::Serialize(writer, "uvRect", uvRect);
        foundation::core::Serialize(writer, "tint", tint);
        foundation::core::Serialize(writer, "orientation", orientation);
        foundation::core::Serialize(writer, "additive", additive);
        foundation::core::Serialize(writer, "visible", visible);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(blob, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, 0}};
    reader.PushVersionScope(chain, 1);
    SpriteComponent sprite;
    Serialize(reader, sprite);
    reader.PopVersionScope();
    CHECK(reader.IsOk()); // no atlas, frame or pivot asked of a v0 record
    CHECK(sprite.orientation == SpriteOrientation::WorldAligned);
    CHECK(sprite.blend == SpriteBlend::Additive); // the old switch reads into the blend
    CHECK(sprite.atlas.id.IsNil());
    CHECK(sprite.frame.IsEmpty());
    CHECK(Near(sprite.pivot.x, 0.5f));
    CHECK(Near(sprite.pivot.y, 0.5f));
    u32 after = 0;
    foundation::core::Serialize(reader, "trailing", after);
    CHECK(after == 77u);
}

TEST_CASE("sprite: a v1 sprite record reads as drawn before the tone map")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<SpriteComponent>();
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        foundation::resource::Ref<foundation::texture::Texture> texture;
        Float2 size{2.0f, 3.0f};
        Float4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
        Color tint{1.0f, 1.0f, 1.0f, 1.0f};
        u32 orientation = 0;
        bool additive = false;
        bool visible = true;
        foundation::resource::Ref<sprites::SpriteAtlas> atlas;
        String frame(u8"idle_1.png");
        Float2 pivot{0.5f, 0.0f};
        u32 trailing = 77;
        foundation::core::Serialize(writer, "texture", texture);
        foundation::core::Serialize(writer, "size", size);
        foundation::core::Serialize(writer, "uvRect", uvRect);
        foundation::core::Serialize(writer, "tint", tint);
        foundation::core::Serialize(writer, "orientation", orientation);
        foundation::core::Serialize(writer, "additive", additive);
        foundation::core::Serialize(writer, "visible", visible);
        foundation::core::Serialize(writer, "atlas", atlas);
        foundation::core::Serialize(writer, "frame", frame);
        foundation::core::Serialize(writer, "pivot", pivot);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(blob, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, 1}};
    reader.PushVersionScope(chain, 1);
    SpriteComponent sprite;
    Serialize(reader, sprite);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(sprite.frame == StringView(u8"idle_1.png"));
    CHECK_FALSE(sprite.postTonemap);
    u32 after = 0;
    foundation::core::Serialize(reader, "trailing", after);
    CHECK(after == 77u);
}

TEST_CASE("sprite: a roll reaches the draw with the sprite's orientation")
{
    scene::Scene scene(DefaultAllocator(), u8"world");
    SpriteComponentManager* sprites = scene.AddSystem<SpriteComponentManager>();
    const scene::EntityHandle entity = scene.CreateEntity(u8"Spark");
    SpriteComponent& sprite = sprites->Add(entity);
    sprite.texture = rhi::TextureViewHandle{1, 1};
    sprite.size = Float2{2.0f, 1.0f};
    scene.UpdateTransforms();

    f32 unturnedRadius = 0.0f;
    {
        ExtractedScene out{DefaultAllocator()};
        ExtractSpritesInto(scene, out, 1);
        REQUIRE(out.Items().Size() == 1u);
        const auto* data = static_cast<const SpriteRenderData*>(out.Items()[0]);
        CHECK(data->roll == 0.0f);
        unturnedRadius = data->worldRadius;
    }

    // A turn about the quad's centre stays inside the circle its diagonal draws, so the culling
    // radius is the same.
    sprites->Edit(entity)->roll = 0.75f;
    ExtractedScene out{DefaultAllocator()};
    ExtractSpritesInto(scene, out, 1);
    REQUIRE(out.Items().Size() == 1u);
    const auto* data = static_cast<const SpriteRenderData*>(out.Items()[0]);
    CHECK(Near(data->roll, 0.75f));
    CHECK(data->orientation == static_cast<u32>(SpriteOrientation::CameraFacing));
    CHECK(Near(data->worldRadius, unturnedRadius));
}

TEST_CASE("sprite: a v2 sprite record reads as unturned, and the current version keeps its roll")
{
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<SpriteComponent>();
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        foundation::resource::Ref<foundation::texture::Texture> texture;
        Float2 size{2.0f, 3.0f};
        Float4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
        Color tint{1.0f, 1.0f, 1.0f, 1.0f};
        u32 orientation = 0;
        bool additive = false;
        bool visible = true;
        foundation::resource::Ref<sprites::SpriteAtlas> atlas;
        String frame;
        Float2 pivot{0.5f, 0.5f};
        bool postTonemap = true;
        u32 trailing = 77;
        foundation::core::Serialize(writer, "texture", texture);
        foundation::core::Serialize(writer, "size", size);
        foundation::core::Serialize(writer, "uvRect", uvRect);
        foundation::core::Serialize(writer, "tint", tint);
        foundation::core::Serialize(writer, "orientation", orientation);
        foundation::core::Serialize(writer, "additive", additive);
        foundation::core::Serialize(writer, "visible", visible);
        foundation::core::Serialize(writer, "atlas", atlas);
        foundation::core::Serialize(writer, "frame", frame);
        foundation::core::Serialize(writer, "pivot", pivot);
        foundation::core::Serialize(writer, "postTonemap", postTonemap);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    {
        BinarySerializer reader(blob, SerializeMode::Read);
        const SerializedDataVersion chain[] = {{type.id, 2}};
        reader.PushVersionScope(chain, 1);
        SpriteComponent sprite;
        Serialize(reader, sprite);
        u32 after = 0;
        foundation::core::Serialize(reader, "trailing", after);
        reader.PopVersionScope();
        CHECK(reader.IsOk());
        CHECK(sprite.postTonemap);
        CHECK(sprite.roll == 0.0f);
        CHECK(after == 77u);
    }

    MemoryStream current;
    {
        BinarySerializer writer(current, SerializeMode::Write);
        SpriteComponent turned;
        turned.roll = -0.5f;
        Serialize(writer, turned);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(current.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(current, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, type.dataVersion}};
    reader.PushVersionScope(chain, 1);
    SpriteComponent read;
    Serialize(reader, read);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(Near(read.roll, -0.5f));
}

TEST_CASE("sprite: a v3 sprite's additive switch reads into its blend, and the distortion settings survive")
{
    // A sprite written before the blend setting reads its additive switch into the blend, keeps
    // its roll, and gets the distortion defaults, consuming nothing past its own fields.
    RegisterRenderComponentReflection();
    const TypeInfo& type = TypeOf<SpriteComponent>();
    MemoryStream blob;
    {
        BinarySerializer writer(blob, SerializeMode::Write);
        foundation::resource::Ref<foundation::texture::Texture> texture;
        Float2 size{2.0f, 3.0f};
        Float4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
        Color tint{1.0f, 1.0f, 1.0f, 1.0f};
        u32 orientation = 0;
        bool additive = true;
        bool visible = true;
        foundation::resource::Ref<sprites::SpriteAtlas> atlas;
        String frame;
        Float2 pivot{0.5f, 0.5f};
        bool postTonemap = false;
        f32 roll = 0.5f;
        u32 trailing = 77;
        foundation::core::Serialize(writer, "texture", texture);
        foundation::core::Serialize(writer, "size", size);
        foundation::core::Serialize(writer, "uvRect", uvRect);
        foundation::core::Serialize(writer, "tint", tint);
        foundation::core::Serialize(writer, "orientation", orientation);
        foundation::core::Serialize(writer, "additive", additive);
        foundation::core::Serialize(writer, "visible", visible);
        foundation::core::Serialize(writer, "atlas", atlas);
        foundation::core::Serialize(writer, "frame", frame);
        foundation::core::Serialize(writer, "pivot", pivot);
        foundation::core::Serialize(writer, "postTonemap", postTonemap);
        foundation::core::Serialize(writer, "roll", roll);
        foundation::core::Serialize(writer, "trailing", trailing);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(blob.Seek(0, SeekOrigin::Begin) == 0);
    {
        BinarySerializer reader(blob, SerializeMode::Read);
        const SerializedDataVersion chain[] = {{type.id, 3}};
        reader.PushVersionScope(chain, 1);
        SpriteComponent sprite;
        Serialize(reader, sprite);
        u32 after = 0;
        foundation::core::Serialize(reader, "trailing", after);
        reader.PopVersionScope();
        CHECK(reader.IsOk());
        CHECK(sprite.blend == SpriteBlend::Additive);
        CHECK(Near(sprite.roll, 0.5f));
        CHECK(sprite.distortionShape == foundation::materials::DistortionShape::Texture);
        CHECK(after == 77u);
    }

    MemoryStream current;
    {
        BinarySerializer writer(current, SerializeMode::Write);
        SpriteComponent wave;
        wave.blend = SpriteBlend::Distortion;
        wave.distortionShape = foundation::materials::DistortionShape::Swirl;
        wave.distortionStrength = -0.4f;
        wave.distortionScroll = Float2{0.1f, 0.2f};
        wave.distortionRadius = 0.7f;
        wave.distortionWidth = 0.05f;
        Serialize(writer, wave);
        REQUIRE(writer.IsOk());
    }
    REQUIRE(current.Seek(0, SeekOrigin::Begin) == 0);
    BinarySerializer reader(current, SerializeMode::Read);
    const SerializedDataVersion chain[] = {{type.id, type.dataVersion}};
    reader.PushVersionScope(chain, 1);
    SpriteComponent read;
    Serialize(reader, read);
    reader.PopVersionScope();
    CHECK(reader.IsOk());
    CHECK(read.blend == SpriteBlend::Distortion);
    CHECK(read.distortionShape == foundation::materials::DistortionShape::Swirl);
    CHECK(Near(read.distortionStrength, -0.4f));
    CHECK(Near(read.distortionScroll.x, 0.1f));
    CHECK(Near(read.distortionScroll.y, 0.2f));
    CHECK(Near(read.distortionRadius, 0.7f));
    CHECK(Near(read.distortionWidth, 0.05f));
}

TEST_CASE("sprite: a distorting sprite draws in the Distortion category with its settings")
{
    // Whatever its post tone map switch says, since it draws no colour.
    scene::Scene scene(DefaultAllocator(), u8"world");
    SpriteComponent& sprite = scene.AddSystem<SpriteComponentManager>()->Add(scene.CreateEntity(u8"Haze"));
    sprite.texture = rhi::TextureViewHandle{1, 1};
    sprite.postTonemap = true;
    sprite.blend = SpriteBlend::Distortion;
    sprite.distortionShape = foundation::materials::DistortionShape::Ring;
    sprite.distortionStrength = 0.3f;
    sprite.distortionScroll = Float2{0.5f, -0.25f};
    sprite.distortionRadius = 0.6f;
    sprite.distortionWidth = 0.1f;
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractSpritesInto(scene, out, 1);
    REQUIRE(out.Items().Size() == 1u);
    const auto* data = static_cast<const SpriteRenderData*>(out.Items()[0]);
    CHECK(data->category == RenderCategories::Distortion);
    CHECK_FALSE(data->additive);
    CHECK(data->distortion.shape == foundation::materials::DistortionShape::Ring);
    CHECK(Near(data->distortion.strength, 0.3f));
    CHECK(Near(data->distortion.scroll.x, 0.5f));
    CHECK(Near(data->distortion.scroll.y, -0.25f));
    CHECK(Near(data->distortion.radius, 0.6f));
    CHECK(Near(data->distortion.width, 0.1f));
}

TEST_CASE("sprite: only an offset map distortion needs a picture")
{
    // A ring or a swirl needs no picture and is drawn without one; an offset map with no picture
    // has nothing to read and is left out, as a coloured sprite without one is.
    scene::Scene scene(DefaultAllocator(), u8"world");
    auto* manager = scene.AddSystem<SpriteComponentManager>();
    SpriteComponent& ring = manager->Add(scene.CreateEntity(u8"Ring"));
    ring.blend = SpriteBlend::Distortion;
    ring.distortionShape = foundation::materials::DistortionShape::Ring;
    SpriteComponent& map = manager->Add(scene.CreateEntity(u8"Map"));
    map.blend = SpriteBlend::Distortion;
    map.distortionShape = foundation::materials::DistortionShape::Texture;
    scene.UpdateTransforms();

    ExtractedScene out{DefaultAllocator()};
    ExtractSpritesInto(scene, out, 1);
    REQUIRE(out.Items().Size() == 1u);
    const auto* data = static_cast<const SpriteRenderData*>(out.Items()[0]);
    CHECK(data->distortion.shape == foundation::materials::DistortionShape::Ring);
    CHECK_FALSE(data->texture.IsValid());
}
