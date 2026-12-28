// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The full authoring bake: author a ParticleEffectAsset in code, cook it with
// ParticleEffectAssetBuilder into a content-DB instance, then load the cooked ParticleEffectResource
// back through the ResourceManager and factory and confirm it round-trips and simulates. Shaped
// like TexturePipelineTests, adapted for an authored (not imported) asset.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"
import foundation.core;
import foundation.vfs;
import foundation.content;
import foundation.xml.serialization; // XmlSerializerFactory (a version 0 asset read as the editor reads it)
import foundation.resource;
import pipeline.core;
import foundation.rhi;
import foundation.rhi.null;
import foundation.texture;
import foundation.texture.resource;
import particles.foundation;
import particles.pipeline;
import foundation.materials;

using namespace foundation::core;
using namespace pipeline;
using namespace foundation::vfs;
using namespace foundation::resource;
using namespace particles;
namespace rhi = foundation::rhi;

namespace
{
    void RemoveTree()
    {
        FileDelete(u8"scratch_pfx_edit_db/smoke.rasset");
        RemoveDirectory(u8"scratch_pfx_edit_db");
    }
}

TEST_CASE("particles.pipeline: authored asset -> Build() -> cooked resource -> Bind -> run")
{
    RegisterParticleEffectAsset();
    RemoveTree();

    NativeFileSystem mount(u8"scratch_pfx_edit_db", DefaultAllocator());
    Guid id;

    // Author the effect in an asset, then cook it via the builder into the DB instance.
    {
        foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::core::BinarySerializerFactory(),
                                              u8".rasset");
        auto* inst =
            db.RootGroup()->CreateInstance(u8"smoke", ParticleEffectResource::StaticType());
        id = inst->Id();

        ParticleEffectAsset asset;
        ParticleSystem& sys = asset.Effect().AddSystem(1000, 777ull);
        sys.name = String(u8"smoke");
        sys.blendMode = ParticleBlendMode::Alpha;
        sys.emitter.spawnRate = 40.0f;
        sys.AddInitializer<LifetimeInitializer>().lifetime = RangeFloat(2.0f, 3.0f);
        sys.AddInitializer<SizeInitializer>().size = RangeFloat2::Constant(Float2{1.0f, 1.0f});
        sys.AddBehavior<DragBehavior>().drag = 0.3f;
        sys.AddBehavior<SizeOverLifetimeBehavior>().size =
            ParticleCurveFloat::Ease(1, 3); // an eased size, both axes

        ParticleEffectAssetBuilder builder;
        pipeline::AssetBuildContext ctx{DefaultAllocator()};
        ctx.output = inst;
        ctx.db = &db;
        REQUIRE(builder.AssetType() == &ParticleEffectAsset::StaticType());
        REQUIRE(builder.Build(asset, ctx).IsOk());
    }

    // Load the cooked resource back.
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::core::BinarySerializerFactory(),
                                          u8".rasset");
    ParticleEffectFactory factory;
    ResourceManager manager(DefaultAllocator(), db);
    manager.AddFactory(&factory);

    Proxy<ParticleEffectResource> res = manager.Bind<ParticleEffectResource>(id);
    REQUIRE(res);
    ParticleEffect& fx = res->Effect();
    REQUIRE(fx.SystemCount() == 1);

    ParticleSystem* sys = fx.GetSystem(0);
    REQUIRE(sys != nullptr);
    CHECK(sys->MaxParticles() == 1000);
    CHECK(sys->Seed() == 777ull);
    CHECK(sys->blendMode == ParticleBlendMode::Alpha);
    CHECK(sys->emitter.spawnRate == doctest::Approx(40.0f));
    CHECK(sys->InitializerCount() == 2);
    CHECK(sys->BehaviorCount() == 2);

    ParticleEffectInstance inst(fx);
    inst.Update(0.1f);
    CHECK(sys->AliveCount() > 0);

    RemoveTree();
}

TEST_CASE("particles.pipeline: Build resolves a texture path ref -> cooked GUID -> bound Proxy")
{
    RegisterParticleEffectAsset();
    foundation::texture::RegisterTextureResource();
    FileDelete(u8"scratch_pfx_ref_db/smoketex.rasset");
    FileDelete(u8"scratch_pfx_ref_db/smoketex.data.bin");
    FileDelete(u8"scratch_pfx_ref_db/effect.rasset");
    RemoveDirectory(u8"scratch_pfx_ref_db");

    NativeFileSystem mount(u8"scratch_pfx_ref_db", DefaultAllocator());
    Guid effectId, texId;

    {
        foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::core::BinarySerializerFactory(),
                                              u8".rasset");

        // Cook a texture the effect will reference.
        auto* texInst = db.RootGroup()->CreateInstance(
            u8"smoketex", foundation::texture::TextureResource::StaticType());
        texId = texInst->Id();
        foundation::texture::TextureResource tr;
        tr.width = 2;
        tr.height = 2;
        tr.format = rhi::TextureFormat::RGBA8Unorm;
        REQUIRE(texInst->WriteObject(tr).IsOk());
        u8 px[2 * 2 * 4] = {};
        REQUIRE(texInst
                    ->WriteData(u8"data",
                                Span<const byte>(reinterpret_cast<const byte*>(px), sizeof(px)))
                    .IsOk());

        // Author an effect that references the texture by path, then cook it.
        auto* fxInst =
            db.RootGroup()->CreateInstance(u8"effect", ParticleEffectResource::StaticType());
        effectId = fxInst->Id();
        ParticleEffectAsset asset;
        ParticleSystem& sys = asset.Effect().AddSystem(500);
        sys.renderMode = ParticleRenderMode::Billboard;
        sys.AddInitializer<LifetimeInitializer>().lifetime = RangeFloat(1.0f, 1.0f);
        asset.SetSystemTexturePath(0, u8"smoketex");

        ParticleEffectAssetBuilder builder;
        pipeline::AssetBuildContext ctx{DefaultAllocator()};
        ctx.output = fxInst;
        ctx.db = &db;
        REQUIRE(builder.Build(asset, ctx).IsOk());
    }

    // Load with both factories so the effect's Create can Bind the referenced texture.
    rhi::null::NullDevice device{DefaultAllocator()};
    foundation::content::ContentDatabase db(foundation::core::DefaultAllocator(), mount, foundation::core::BinarySerializerFactory(),
                                          u8".rasset");
    ParticleEffectFactory pfxFactory;
    foundation::texture::TextureFactory texFactory(DefaultAllocator(), device);
    ResourceManager manager(DefaultAllocator(), db);
    manager.AddFactory(&pfxFactory);
    manager.AddFactory(&texFactory);

    Proxy<ParticleEffectResource> res = manager.Bind<ParticleEffectResource>(effectId);
    REQUIRE(res);

    // The path was resolved to the texture's cooked id during Build,
    CHECK(res->Effect().GetSystem(0)->texture.id == texId);
    // and the factory bound the system's reference, which follows the texture's reloads.
    foundation::texture::Texture* tex = res->Effect().GetSystem(0)->texture.Get();
    REQUIRE(tex != nullptr);
    CHECK(tex->GpuTexture().IsValid());

    FileDelete(u8"scratch_pfx_ref_db/smoketex.rasset");
    FileDelete(u8"scratch_pfx_ref_db/smoketex.data.bin");
    FileDelete(u8"scratch_pfx_ref_db/effect.rasset");
    RemoveDirectory(u8"scratch_pfx_ref_db");
}

TEST_CASE("particles.pipeline: a version 0 asset's effect links are read onto its systems")
{
    // FireworksV0.xasset is an effect as it was saved before a system owned its sub-emitters:
    // Shells and Sparks, and the effect's one link, into Sparks. Read through its envelope as an
    // editor reads it, the link is the shells' own; the sparks have none.
    RegisterParticleEffectAsset();
    const String fixture = PathJoin(StringView(reinterpret_cast<const char8_t*>(TEST_SOURCE_DIR)), u8"Code/Plugins/Particles/Particles.Pipeline.Tests/FireworksV0.xasset");
    Result<Array<byte>> bytes = ReadFile(fixture.AsView());
    REQUIRE(bytes.HasValue());
    String text(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));

    (void)RemoveDirectoryRecursive(u8"scratch_pfx_v0_db");
    (void)CreateDirectory(u8"scratch_pfx_v0_db");
    {
        NativeFileSystem mount(u8"scratch_pfx_v0_db", DefaultAllocator());
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(), u8".xasset");
        auto* inst = db.RootGroup()->CreateInstance(u8"Fireworks", ParticleEffectAsset::StaticType());
        REQUIRE(inst != nullptr);
        // The fixture's own id is another's: the instance's in its place.
        utf8char id[37];
        inst->Id().ToChars(id);
        const StringView old(u8"38dc5399-3e9d-4863-b7af-b61c991a4875");
        const StringView all = text.AsView();
        usize at = 0;
        while (at + old.Size() <= all.Size() && all.SubStr(at, old.Size()) != old)
            ++at;
        REQUIRE(at + old.Size() <= all.Size());
        String envelope(all.SubStr(0, at));
        envelope.Append(StringView(id, 36));
        envelope.Append(all.SubStr(at + old.Size(), all.Size() - at - old.Size()));
        MemoryStream stream;
        (void)stream.Write(envelope.CStr(), envelope.Size());
        (void)stream.Seek(0, SeekOrigin::Begin);
        Result<RefPtr<ISerializable>, String> read = inst->ReadObjectFrom(stream);
        if (!read.HasValue())
            MESSAGE(doctest::String(reinterpret_cast<const char*>(read.Error().CStr())));
        REQUIRE(read.HasValue());
        auto* asset = Cast<ParticleEffectAsset>(read.Value().Get());
        REQUIRE(asset != nullptr);
        ParticleEffect& fx = asset->Effect();
        REQUIRE(fx.SystemCount() == 2);
        REQUIRE(fx.GetSystem(0)->subEmitters.Size() == 1u);
        CHECK(fx.GetSystem(0)->subEmitters[0].childSystemIndex == 1);
        CHECK(fx.GetSystem(0)->subEmitters[0].spawnCount == 40);
        CHECK(fx.GetSystem(1)->subEmitters.IsEmpty());
        // Written before a system carried its stretch scale: the 0.1 it drew with.
        CHECK(fx.GetSystem(0)->stretchScale == doctest::Approx(0.1f));
    }
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_v0_db");
}

namespace
{
    // `text` with `from` replaced by `to`, once; `from` must be in it.
    String ReplaceOnce(const String& text, StringView from, StringView to)
    {
        const StringView all = text.AsView();
        usize at = 0;
        while (at + from.Size() <= all.Size() && all.SubStr(at, from.Size()) != from)
            ++at;
        REQUIRE(at + from.Size() <= all.Size());
        String out(all.SubStr(0, at));
        out.Append(to);
        out.Append(all.SubStr(at + from.Size(), all.Size() - at - from.Size()));
        return out;
    }

    // `text` without its every element named `name` (`<tag name="...">...</tag>` or `<tag .../>`).
    String WithoutField(const String& text, StringView name)
    {
        String key(u8"name=\"");
        key.Append(name);
        key.Append(u8"\"");
        String out = text;
        for (;;)
        {
            const StringView all = out.AsView();
            usize at = 0;
            while (at + key.Size() <= all.Size() && all.SubStr(at, key.Size()) != key.AsView())
                ++at;
            if (at + key.Size() > all.Size())
                return out;
            usize open = at;
            while (open > 0 && all[open] != u8'<')
                --open;
            usize tagEnd = open + 1;
            while (tagEnd < all.Size() && all[tagEnd] != u8' ' && all[tagEnd] != u8'>')
                ++tagEnd;
            String close(u8"</");
            close.Append(all.SubStr(open + 1, tagEnd - open - 1));
            close.Append(u8">");
            usize end = at;
            while (end < all.Size() && all[end] != u8'>')
                ++end;
            if (end > 0 && all[end - 1] != u8'/')
            {
                while (end + close.Size() <= all.Size() && all.SubStr(end, close.Size()) != close.AsView())
                    ++end;
                REQUIRE(end + close.Size() <= all.Size());
                end += close.Size() - 1;
            }
            String next(all.SubStr(0, open));
            next.Append(all.SubStr(end + 1, all.Size() - end - 1));
            out = next;
        }
    }

    // The asset `text` (written at the current layout) as the layout `version` wrote it: the fields
    // added after it gone, and its version so.
    String AsVersion(const String& text, u32 version)
    {
        StringBuilder current;
        current.Append(u8"<u32 name=\"version\">").AppendUInt(kParticleEffectLayout).Append(u8"</u32>");
        StringBuilder older;
        older.Append(u8"<u32 name=\"version\">").AppendUInt(version).Append(u8"</u32>");
        String out = ReplaceOnce(text, current.View(), older.View());
        if (version < 10)
        {
            const StringView fields[] = {u8"distortionShape", u8"distortionStrength", u8"distortionScroll",
                                         u8"distortionRadius", u8"distortionWidth"};
            for (const StringView field : fields)
                out = WithoutField(out, field);
        }
        if (version < 9)
            out = WithoutField(out, u8"textureMode");
        if (version < 8)
            out = WithoutField(out, u8"every");
        if (version < 7)
            out = WithoutField(out, u8"randomStart");
        if (version < 5)
            out = WithoutField(out, u8"depthBias");
        if (version < 4)
            out = WithoutField(out, u8"offset");
        if (version < 3)
            out = WithoutField(out, u8"startDelay");
        return out;
    }
}

// An emitter's start delay persists through the asset's text; the same asset as version 2 wrote
// it (no start delay) reads with none, and nothing after it shifts.
TEST_CASE("particles.pipeline: a start delay persists, and a version 2 asset has none")
{
    RegisterParticleEffectAsset();
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_delay_db");
    (void)CreateDirectory(u8"scratch_pfx_delay_db");
    {
        NativeFileSystem mount(u8"scratch_pfx_delay_db", DefaultAllocator());
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(), u8".xasset");
        auto* inst = db.RootGroup()->CreateInstance(u8"Burst", ParticleEffectAsset::StaticType());
        REQUIRE(inst != nullptr);
        ParticleEffectAsset asset;
        ParticleSystem& ring = asset.Effect().AddSystem(16);
        ring.emitter.startDelay = 0.25f;
        ring.trail.maxPoints = 23;
        REQUIRE(inst->WriteObject(asset).IsOk());

        String file = inst->Path();
        file.Append(u8".xasset"); // the envelope: "<path>.<ext>"
        const String path = PathJoin(u8"scratch_pfx_delay_db", file.AsView());
        Result<Array<byte>> bytes = ReadFile(path.AsView());
        REQUIRE(bytes.HasValue());
        const String text(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));

        auto readText = [&](const String& from) -> RefPtr<ISerializable>
        {
            MemoryStream stream;
            (void)stream.Write(from.CStr(), from.Size());
            (void)stream.Seek(0, SeekOrigin::Begin);
            Result<RefPtr<ISerializable>, String> read = inst->ReadObjectFrom(stream);
            if (!read.HasValue())
                MESSAGE(doctest::String(reinterpret_cast<const char*>(read.Error().CStr())));
            REQUIRE(read.HasValue());
            return read.Value();
        };

        RefPtr<ISerializable> same = readText(text);
        auto* read = Cast<ParticleEffectAsset>(same.Get());
        REQUIRE(read != nullptr);
        REQUIRE(read->Effect().SystemCount() == 1);
        CHECK(read->Effect().GetSystem(0)->emitter.startDelay == doctest::Approx(0.25f));

        RefPtr<ISerializable> old = readText(AsVersion(text, 2));
        auto* readOld = Cast<ParticleEffectAsset>(old.Get());
        REQUIRE(readOld != nullptr);
        REQUIRE(readOld->Effect().SystemCount() == 1);
        CHECK(readOld->Effect().GetSystem(0)->emitter.startDelay == 0.0f);
        CHECK(readOld->Effect().GetSystem(0)->trail.maxPoints == 23);
    }
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_delay_db");
}

// A system's distortion settings persist through the asset's text; the same asset as version 9
// wrote it reads with the defaults, and nothing after them shifts.
TEST_CASE("particles.pipeline: a system's distortion persists, and a version 9 asset has the defaults")
{
    RegisterParticleEffectAsset();
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_distortion_db");
    (void)CreateDirectory(u8"scratch_pfx_distortion_db");
    {
        NativeFileSystem mount(u8"scratch_pfx_distortion_db", DefaultAllocator());
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(), u8".xasset");
        auto* inst = db.RootGroup()->CreateInstance(u8"Haze", ParticleEffectAsset::StaticType());
        REQUIRE(inst != nullptr);
        ParticleEffectAsset asset;
        ParticleSystem& haze = asset.Effect().AddSystem(16);
        haze.blendMode = ParticleBlendMode::Distortion;
        haze.distortionShape = foundation::materials::DistortionShape::Ring;
        haze.distortionStrength = -0.3f;
        haze.distortionScroll = Float2{0.25f, 0.5f};
        haze.distortionRadius = 0.6f;
        haze.distortionWidth = 0.15f;
        haze.emitter.spawnRate = 7.0f;
        REQUIRE(inst->WriteObject(asset).IsOk());

        String file = inst->Path();
        file.Append(u8".xasset");
        const String path = PathJoin(u8"scratch_pfx_distortion_db", file.AsView());
        Result<Array<byte>> bytes = ReadFile(path.AsView());
        REQUIRE(bytes.HasValue());
        const String text(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));

        auto readText = [&](const String& from) -> RefPtr<ISerializable>
        {
            MemoryStream stream;
            (void)stream.Write(from.CStr(), from.Size());
            (void)stream.Seek(0, SeekOrigin::Begin);
            Result<RefPtr<ISerializable>, String> read = inst->ReadObjectFrom(stream);
            if (!read.HasValue())
                MESSAGE(doctest::String(reinterpret_cast<const char*>(read.Error().CStr())));
            REQUIRE(read.HasValue());
            return read.Value();
        };
        auto systemOf = [](const RefPtr<ISerializable>& object) -> const ParticleSystem&
        {
            auto* effect = Cast<ParticleEffectAsset>(object.Get());
            REQUIRE(effect != nullptr);
            REQUIRE(effect->Effect().SystemCount() == 1);
            return *effect->Effect().GetSystem(0);
        };

        const RefPtr<ISerializable> same = readText(text);
        const ParticleSystem& read = systemOf(same);
        CHECK(read.blendMode == ParticleBlendMode::Distortion);
        CHECK(read.distortionShape == foundation::materials::DistortionShape::Ring);
        CHECK(read.distortionStrength == doctest::Approx(-0.3f));
        CHECK(read.distortionScroll.x == doctest::Approx(0.25f));
        CHECK(read.distortionScroll.y == doctest::Approx(0.5f));
        CHECK(read.distortionRadius == doctest::Approx(0.6f));
        CHECK(read.distortionWidth == doctest::Approx(0.15f));

        const String olderText = AsVersion(text, 9);
        CHECK_FALSE(olderText.AsView().Contains(u8"distortionShape"));
        const RefPtr<ISerializable> old = readText(olderText);
        const ParticleSystem& older = systemOf(old);
        CHECK(older.distortionShape == foundation::materials::DistortionShape::Texture);
        CHECK(older.distortionStrength == doctest::Approx(0.1f));
        CHECK(older.emitter.spawnRate == doctest::Approx(7.0f));
    }
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_distortion_db");
}

// A system's offset, depth bias, flipbook random start, sub-emitter every and trail texture mode
// persist through the asset's text; the same asset as an older layout wrote it reads with none of what came after, and
// nothing after them shifts.
TEST_CASE("particles.pipeline: a system's newer fields persist, and older assets have none")
{
    RegisterParticleEffectAsset();
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_offset_db");
    (void)CreateDirectory(u8"scratch_pfx_offset_db");
    {
        NativeFileSystem mount(u8"scratch_pfx_offset_db", DefaultAllocator());
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(), u8".xasset");
        auto* inst = db.RootGroup()->CreateInstance(u8"Flash", ParticleEffectAsset::StaticType());
        REQUIRE(inst != nullptr);
        ParticleEffectAsset asset;
        ParticleSystem& flash = asset.Effect().AddSystem(16);
        flash.offset = Float3{0.0f, 1.5f, 0.25f};
        flash.depthBias = 0.4f;
        flash.flipbook.enabled = true;
        flash.flipbook.randomStart = true;
        flash.trail.textureMode = TrailTextureMode::Stretch;
        (void)asset.Effect().AddSystem(16); // what the link spawns into
        SubEmitterLink shed = SubEmitterLink::Default();
        shed.trigger = ParticleEventType::Distance;
        shed.every = 0.75f;
        shed.childSystemIndex = 1;
        flash.subEmitters.PushBack(shed);
        flash.emitter.startDelay = 0.5f;
        REQUIRE(inst->WriteObject(asset).IsOk());

        String file = inst->Path();
        file.Append(u8".xasset");
        const String path = PathJoin(u8"scratch_pfx_offset_db", file.AsView());
        Result<Array<byte>> bytes = ReadFile(path.AsView());
        REQUIRE(bytes.HasValue());
        const String text(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));

        auto readText = [&](const String& from) -> RefPtr<ISerializable>
        {
            MemoryStream stream;
            (void)stream.Write(from.CStr(), from.Size());
            (void)stream.Seek(0, SeekOrigin::Begin);
            Result<RefPtr<ISerializable>, String> read = inst->ReadObjectFrom(stream);
            if (!read.HasValue())
                MESSAGE(doctest::String(reinterpret_cast<const char*>(read.Error().CStr())));
            REQUIRE(read.HasValue());
            return read.Value();
        };

        RefPtr<ISerializable> same = readText(text);
        auto* read = Cast<ParticleEffectAsset>(same.Get());
        REQUIRE(read != nullptr);
        CHECK(read->Effect().GetSystem(0)->offset.y == doctest::Approx(1.5f));
        CHECK(read->Effect().GetSystem(0)->offset.z == doctest::Approx(0.25f));
        CHECK(read->Effect().GetSystem(0)->depthBias == doctest::Approx(0.4f));
        CHECK(read->Effect().GetSystem(0)->flipbook.randomStart);
        REQUIRE(read->Effect().GetSystem(0)->subEmitters.Size() == 1u);
        CHECK(read->Effect().GetSystem(0)->subEmitters[0].every == doctest::Approx(0.75f));
        CHECK(read->Effect().GetSystem(0)->trail.textureMode == TrailTextureMode::Stretch);

        // Written before a trail had its texture mode: the column, and its every still read.
        RefPtr<ISerializable> column = readText(AsVersion(text, 8));
        auto* readColumn = Cast<ParticleEffectAsset>(column.Get());
        REQUIRE(readColumn != nullptr);
        CHECK(readColumn->Effect().GetSystem(0)->trail.textureMode == TrailTextureMode::Column);
        CHECK(readColumn->Effect().GetSystem(0)->subEmitters[0].every == doctest::Approx(0.75f));

        // Written before a link had its every: the default, and the link otherwise whole.
        RefPtr<ISerializable> untimed = readText(AsVersion(text, 7));
        auto* readUntimed = Cast<ParticleEffectAsset>(untimed.Get());
        REQUIRE(readUntimed != nullptr);
        REQUIRE(readUntimed->Effect().GetSystem(0)->subEmitters.Size() == 1u);
        CHECK(readUntimed->Effect().GetSystem(0)->subEmitters[0].every == doctest::Approx(0.1f));
        CHECK(readUntimed->Effect().GetSystem(0)->subEmitters[0].childSystemIndex == 1);
        CHECK(readUntimed->Effect().GetSystem(0)->flipbook.randomStart);

        // Written before a flipbook had a random start: every particle starts alike.
        RefPtr<ISerializable> aligned = readText(AsVersion(text, 6));
        auto* readAligned = Cast<ParticleEffectAsset>(aligned.Get());
        REQUIRE(readAligned != nullptr);
        CHECK_FALSE(readAligned->Effect().GetSystem(0)->flipbook.randomStart);
        CHECK(readAligned->Effect().GetSystem(0)->flipbook.enabled);
        CHECK(readAligned->Effect().GetSystem(0)->depthBias == doctest::Approx(0.4f));

        // Written before a system carried its depth bias: none, and the offset still read.
        RefPtr<ISerializable> unbiased = readText(AsVersion(text, 4));
        auto* readUnbiased = Cast<ParticleEffectAsset>(unbiased.Get());
        REQUIRE(readUnbiased != nullptr);
        CHECK(readUnbiased->Effect().GetSystem(0)->depthBias == 0.0f);
        CHECK(readUnbiased->Effect().GetSystem(0)->offset.y == doctest::Approx(1.5f));

        RefPtr<ISerializable> old = readText(AsVersion(text, 3));
        auto* readOld = Cast<ParticleEffectAsset>(old.Get());
        REQUIRE(readOld != nullptr);
        CHECK(readOld->Effect().GetSystem(0)->offset.y == 0.0f);
        CHECK(readOld->Effect().GetSystem(0)->emitter.startDelay == doctest::Approx(0.5f));
    }
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_offset_db");
}

namespace
{
    // One system tinted `tint`, under no curve (0), an alpha curve (1) or a colour curve (2), as the
    // asset's text.
    String WrittenWithCurve(foundation::content::Instance* inst, Float4 tint, i32 curve,
                            StringView root)
    {
        ParticleEffectAsset asset;
        ParticleSystem& sys = asset.Effect().AddSystem(8);
        sys.AddInitializer<ColorInitializer>().color = RangeColor::Constant(tint);
        if (curve == 1)
        {
            sys.AddBehavior<AlphaOverLifetimeBehavior>().curve = ParticleCurveFloat::Linear(1.0f, 0.0f);
        }
        else if (curve == 2)
        {
            sys.AddBehavior<ColorOverLifetimeBehavior>().curve =
                ParticleCurveColor::Linear(Float4{1, 0, 0, 1}, Float4{0, 0, 1, 0});
        }
        REQUIRE(inst->WriteObject(asset).IsOk());
        String file = inst->Path();
        file.Append(u8".xasset");
        Result<Array<byte>> bytes = ReadFile(PathJoin(root, file.AsView()).AsView());
        REQUIRE(bytes.HasValue());
        return String(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));
    }
}

// An asset from before the lifetime curves scaled the start colour reads drawing as it did: under
// an alpha curve its colour initializer's alpha becomes one (the curve replaced it), under a colour
// curve the whole start colour white; a system without a curve keeps its own.
TEST_CASE("particles.pipeline: a version 5 asset's curve colours draw as they did")
{
    RegisterParticleEffectAsset();
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_curves_db");
    (void)CreateDirectory(u8"scratch_pfx_curves_db");
    {
        NativeFileSystem mount(u8"scratch_pfx_curves_db", DefaultAllocator());
        foundation::content::ContentDatabase db(DefaultAllocator(), mount, foundation::xml::XmlSerializerFactory(), u8".xasset");
        auto* inst = db.RootGroup()->CreateInstance(u8"Dust", ParticleEffectAsset::StaticType());
        REQUIRE(inst != nullptr);
        const Float4 tint{0.78f, 0.72f, 0.62f, 0.75f};
        const String none = WrittenWithCurve(inst, tint, 0, u8"scratch_pfx_curves_db");
        const String alpha = WrittenWithCurve(inst, tint, 1, u8"scratch_pfx_curves_db");
        const String colour = WrittenWithCurve(inst, tint, 2, u8"scratch_pfx_curves_db");

        auto startTint = [&](const String& from) -> Float4
        {
            MemoryStream stream;
            (void)stream.Write(from.CStr(), from.Size());
            (void)stream.Seek(0, SeekOrigin::Begin);
            Result<RefPtr<ISerializable>, String> read = inst->ReadObjectFrom(stream);
            if (!read.HasValue())
                MESSAGE(doctest::String(reinterpret_cast<const char*>(read.Error().CStr())));
            REQUIRE(read.HasValue());
            auto* asset = Cast<ParticleEffectAsset>(read.Value().Get());
            REQUIRE(asset != nullptr);
            auto* initializer = Cast<ColorInitializer>(asset->Effect().GetSystem(0)->GetInitializer(0));
            REQUIRE(initializer != nullptr);
            return initializer->color.min;
        };

        auto same = [](Float4 a, Float4 b)
        {
            return Abs(a.x - b.x) < 1e-6f && Abs(a.y - b.y) < 1e-6f && Abs(a.z - b.z) < 1e-6f &&
                   Abs(a.w - b.w) < 1e-6f;
        };
        CHECK(same(startTint(alpha), tint));
        CHECK(same(startTint(AsVersion(none, 5)), tint));
        CHECK(same(startTint(AsVersion(alpha, 5)), Float4{0.78f, 0.72f, 0.62f, 1.0f}));
        CHECK(same(startTint(AsVersion(colour, 5)), Float4{1, 1, 1, 1}));
    }
    (void)RemoveDirectoryRecursive(u8"scratch_pfx_curves_db");
}

TEST_CASE("particles.pipeline: an effect declares what its systems draw with as references, so a cook of it cooks them")
{
    ParticleEffectAsset asset;
    ParticleEffect& fx = asset.Effect();
    (void)fx.AddSystem(64);
    (void)fx.AddSystem(64);
    ParticleSystem* sparks = fx.GetSystem(0);
    ParticleSystem* debris = fx.GetSystem(1);
    REQUIRE(sparks != nullptr);
    REQUIRE(debris != nullptr);
    const Guid texture{0x11u, 0x1u};
    const Guid mesh{0x22u, 0x2u};
    const Guid material{0x33u, 0x3u};
    sparks->texture.SetId(texture);
    debris->mesh.SetId(mesh);
    debris->materials.EmplaceBack(); // an empty slot
    debris->materials.EmplaceBack().SetId(material);
    ParticleEffectAssetBuilder builder;
    AssetBuildContext ctx{DefaultAllocator()};
    AssetDependencies deps;
    builder.ScanDependencies(asset, ctx, deps);
    REQUIRE(deps.references.Size() == 3u); // the empty slot left out
    CHECK(deps.references[0] == texture);
    CHECK(deps.references[1] == mesh);
    CHECK(deps.references[2] == material);
    CHECK(deps.reads.IsEmpty()); // runtime references: an edit of them re-cooks nothing
}
