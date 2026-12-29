// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// GUI - Image widget tests. object-fit and object-position place the picture as CSS places a
// replaced element's content (fill, contain, cover, none, scale-down). Sized along one axis, the
// widget keeps its aspect ratio. `src` loads through the resource provider, and image-color tints
// the picture.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
import foundation.core;
import foundation.vg;
import foundation.image;
import foundation.vg.svg;
import foundation.gui;

using namespace foundation::gui;
namespace core = foundation::core;
namespace vg = foundation::vg;
namespace image = foundation::image;

namespace
{
    template <typename T>
    core::RefPtr<T> Make()
    {
        return core::MakeRef<T>(core::DefaultAllocator());
    }

    // A 4x2 (aspect 2:1) RGBA image.
    image::OwnedImageData MakeImage()
    {
        static const core::u8 pixels[32] = {
            255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255,
            255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255,
        };
        return image::OwnedImageData(4, 2, image::PixelFormat::RGBA8,
                                     core::Span<const core::u8>(pixels, 32));
    }
}

TEST_CASE("image: stretch fills the content box")
{
    image::OwnedImageData img = MakeImage();
    auto drawable = Make<ImageDrawable>();
    drawable->Image = &img;

    auto w = Make<Image>();
    w->SetSize(core::Float2{100.0f, 100.0f});
    w->SetDrawable(drawable);
    w->SetFit(ObjectFit::Fill);

    const Rect r = w->DrawnBounds();
    CHECK(r.x == doctest::Approx(0.0f));
    CHECK(r.y == doctest::Approx(0.0f));
    CHECK(r.width == doctest::Approx(100.0f));
    CHECK(r.height == doctest::Approx(100.0f));
}

TEST_CASE("image: contain preserves aspect inside the box, centered")
{
    image::OwnedImageData img = MakeImage(); // 4x2 -> aspect 2:1
    auto drawable = Make<ImageDrawable>();
    drawable->Image = &img;

    auto w = Make<Image>();
    w->SetSize(core::Float2{100.0f, 100.0f});
    w->SetDrawable(drawable);
    w->SetFit(ObjectFit::Contain); // scale = min(100/4, 100/2) = 25 -> 100x50

    const Rect r = w->DrawnBounds();
    CHECK(r.width == doctest::Approx(100.0f));
    CHECK(r.height == doctest::Approx(50.0f));
    CHECK(r.x == doctest::Approx(0.0f));
    CHECK(r.y == doctest::Approx(25.0f)); // centered vertically
}

TEST_CASE("image: cover covers the box, centered (overflow negative)")
{
    image::OwnedImageData img = MakeImage(); // 4x2
    auto drawable = Make<ImageDrawable>();
    drawable->Image = &img;

    auto w = Make<Image>();
    w->SetSize(core::Float2{100.0f, 100.0f});
    w->SetDrawable(drawable);
    w->SetFit(ObjectFit::Cover); // scale = max(25, 50) = 50 -> 200x100

    const Rect r = w->DrawnBounds();
    CHECK(r.width == doctest::Approx(200.0f));
    CHECK(r.height == doctest::Approx(100.0f));
    CHECK(r.x == doctest::Approx(-50.0f)); // centered, overflowing horizontally
    CHECK(r.y == doctest::Approx(0.0f));
}

TEST_CASE("image: none uses its natural size, centred, or where object-position puts it")
{
    image::OwnedImageData img = MakeImage(); // 4x2
    auto drawable = Make<ImageDrawable>();
    drawable->Image = &img;

    auto w = Make<Image>();
    w->SetSize(core::Float2{100.0f, 100.0f});
    w->SetDrawable(drawable);

    w->SetFit(ObjectFit::None); // natural, centred
    Rect r = w->DrawnBounds();
    CHECK(r.width == doctest::Approx(4.0f));
    CHECK(r.height == doctest::Approx(2.0f));
    CHECK(r.x == doctest::Approx(48.0f)); // (100-4)/2
    CHECK(r.y == doctest::Approx(49.0f)); // (100-2)/2

    w->SetObjectPositionName(core::String(u8"left top"));
    r = w->DrawnBounds();
    CHECK(r.x == doctest::Approx(0.0f));
    CHECK(r.y == doctest::Approx(0.0f));
    CHECK(r.width == doctest::Approx(4.0f));
    CHECK(r.height == doctest::Approx(2.0f));
}

TEST_CASE("image: no drawable falls back to the content box and draws nothing")
{
    auto w = Make<Image>();
    w->SetSize(core::Float2{60.0f, 40.0f});
    w->SetFit(ObjectFit::Contain);

    const Rect r = w->DrawnBounds(); // no intrinsic size, so it fills the box
    CHECK(r.width == doctest::Approx(60.0f));
    CHECK(r.height == doctest::Approx(40.0f));
    CHECK_FALSE(w->IntrinsicSize().HasValue());

    vg::VGContext ctx;
    DrawContext dc{ctx};
    w->Draw(dc);
    CHECK(ctx.GetBatch().vertices.Size() == 0); // nothing drawn
}

TEST_CASE("image: object-position places it by keyword, percentage or pixels; scale-down never enlarges")
{
    image::OwnedImageData img = MakeImage(); // 4x2
    auto drawable = Make<ImageDrawable>();
    drawable->Image = &img;
    auto w = Make<Image>();
    w->SetSize(core::Float2{100.0f, 100.0f});
    w->SetDrawable(drawable);
    w->SetFit(ObjectFit::Contain); // 100x50

    w->SetObjectPositionName(core::String(u8"bottom"));
    CHECK(w->DrawnBounds().y == doctest::Approx(50.0f));
    CHECK(w->DrawnBounds().x == doctest::Approx(0.0f));
    w->SetObjectPositionName(core::String(u8"0% 25%"));
    CHECK(w->DrawnBounds().y == doctest::Approx(12.5f));
    w->SetObjectPositionName(core::String(u8"10px 4px"));
    CHECK(w->DrawnBounds().x == doctest::Approx(10.0f));
    CHECK(w->DrawnBounds().y == doctest::Approx(4.0f));

    w->SetObjectPositionName(core::String(u8"center"));
    w->SetFitName(core::String(u8"scale-down")); // 4x2 fits, so it keeps its own size
    CHECK(w->GetFit() == ObjectFit::ScaleDown);
    CHECK(w->DrawnBounds().width == doctest::Approx(4.0f));
    w->SetSize(core::Float2{2.0f, 2.0f}); // too small, so it is contained
    CHECK(w->DrawnBounds().width == doctest::Approx(2.0f));
    CHECK(w->DrawnBounds().height == doctest::Approx(1.0f));
}

TEST_CASE("image: sized by one axis, it keeps its picture's aspect ratio on the other")
{
    image::OwnedImageData img = MakeImage(); // 2:1
    auto drawable = Make<ImageDrawable>();
    drawable->Image = &img;
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    root->SetSize(core::Float2{400.0f, 400.0f});
    root->EditLayoutStyle([](LayoutStyle& s) { s.AlignItems = Align::Start; });
    auto wide = Make<Image>();
    wide->SetDrawable(drawable);
    wide->EditLayoutStyle([](LayoutStyle& s) { s.Width = LayoutLength::Px(120.0f); });
    root->AddChild(wide.Get());
    auto tall = Make<Image>();
    tall->SetDrawable(drawable);
    tall->EditLayoutStyle([](LayoutStyle& s) { s.Height = LayoutLength::Px(30.0f); });
    root->AddChild(tall.Get());
    auto natural = Make<Image>();
    natural->SetDrawable(drawable);
    root->AddChild(natural.Get());
    (void)root->UpdateLayout();
    CHECK(wide->GetSize().y == doctest::Approx(60.0f));
    CHECK(tall->GetSize().x == doctest::Approx(60.0f));
    CHECK(natural->GetSize().x == doctest::Approx(4.0f));
}

namespace
{
    struct OneImage : IResourceProvider
    {
        OneImage() : IResourceProvider(core::DefaultAllocator()) {}
        image::OwnedImageData img = MakeImage();
        int loads = 0;
        bool lateReady = false; // "later.png": a picture that arrives after it was first asked for
        const image::ImageData* LoadImage(core::StringView path) override
        {
            ++loads;
            if (path == core::StringView(u8"later.png"))
                return lateReady ? &img : nullptr;
            return path == core::StringView(u8"pic.png") ? &img : nullptr;
        }
        bool LoadText(core::StringView, core::String&) override { return false; }
        const foundation::vg::svg::SVGDocument* LoadSvg(core::StringView) override { return nullptr; }
    };

    // Counts how often it is drawn, and with what tint.
    struct Probe : Drawable
    {
        int plain = 0, tinted = 0;
        core::Color tint{};
        void Draw(DrawContext&, const Rect&) override { ++plain; }
        void DrawTinted(DrawContext&, const Rect&, core::Color t) override
        {
            ++tinted;
            tint = t;
        }
        [[nodiscard]] core::Optional<core::Float2> IntrinsicSize() const override { return core::Float2{10.0f, 10.0f}; }
    };
}

TEST_CASE("image: src loads through the GUI's resources when first needed; markup and sheets set them all")
{
    OneImage resources;
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    root->SetSize(core::Float2{200.0f, 200.0f});
    root->EditLayoutStyle([](LayoutStyle& s) { s.AlignItems = Align::Start; });
    root->GetContext().SetResourceProvider(&resources);
    auto w = Make<Image>();
    w->SetSource(core::String(u8"pic.png"));
    CHECK(resources.loads == 0); // not yet in a GUI
    root->AddChild(w.Get());
    (void)root->UpdateLayout();
    CHECK(resources.loads == 1);
    CHECK(w->GetSize().x == doctest::Approx(4.0f));
    (void)root->UpdateLayout();
    CHECK(resources.loads == 1); // once

    RegisterGuiElements();
    static const ElementSet elements = ElementSet::All();
    MarkupLoader loader(elements, core::DefaultAllocator());
    auto m = loader.LoadFromString(core::StringView(u8R"(<Image src="pic.png" object-fit="cover" object-position="right top" image-color="#ff000080"/>)"));
    REQUIRE(m.Get() != nullptr);
    auto* img = core::Cast<Image>(m.Get());
    REQUIRE(img != nullptr);
    CHECK(img->GetSource() == core::StringView(u8"pic.png"));
    CHECK(img->GetFit() == ObjectFit::Cover);
    CHECK(img->GetObjectPositionName() == core::StringView(u8"100% 0%"));
    CHECK(img->GetImageColor().a == doctest::Approx(128.0f / 255.0f));
}

// A host's pictures load in their own time (a texture a game names may still be loading). An image
// that got nothing asks again the next time it is laid out, and shows the picture once there is one.
TEST_CASE("image: a picture not there yet is asked for again until it comes")
{
    OneImage resources;
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    root->SetSize(core::Float2{200.0f, 200.0f});
    root->EditLayoutStyle([](LayoutStyle& s) { s.AlignItems = Align::Start; });
    root->GetContext().SetResourceProvider(&resources);
    auto w = Make<Image>();
    w->SetSource(core::String(u8"later.png")); // the provider has none yet
    root->AddChild(w.Get());
    (void)root->UpdateLayout();
    const int first = resources.loads;
    CHECK(first >= 1);
    CHECK(w->GetSize().x == doctest::Approx(0.0f));
    w->RequestLayout(); // as the host does when a picture arrives
    (void)root->UpdateLayout();
    CHECK(resources.loads > first); // asked again
    w->SetSource(core::String(u8"pic.png"));
    (void)root->UpdateLayout();
    CHECK(w->GetSize().x == doctest::Approx(4.0f));
    const int loaded = resources.loads;
    w->RequestLayout();
    (void)root->UpdateLayout();
    CHECK(resources.loads == loaded); // once it has it, never again

    // A box sized by its style (a HUD's portrait) takes the picture when the host lays out again
    // as it arrives, though the box's size does not change.
    auto boxed = Make<Image>();
    boxed->EditLayoutStyle([](LayoutStyle& s) { s.Width = LayoutLength::Px(72.0f); s.Height = LayoutLength::Px(72.0f); });
    boxed->SetSource(core::String(u8"later.png"));
    root->AddChild(boxed.Get());
    (void)root->UpdateLayout();
    CHECK(boxed->GetDrawable() == nullptr);
    resources.lateReady = true;
    root->RequestLayoutTree(); // as the host does when a texture arrives
    (void)root->UpdateLayout();
    CHECK(boxed->GetDrawable() != nullptr);
    CHECK(boxed->NeedsRedraw()); // drawn again with the picture
}

TEST_CASE("image: image-color draws it tinted; white draws it as it is")
{
    auto probe = Make<Probe>();
    auto w = Make<Image>();
    w->SetSize(core::Float2{20.0f, 20.0f});
    w->SetDrawable(probe);
    vg::VGContext ctx;
    DrawContext dc{ctx};
    w->Draw(dc);
    CHECK(probe->plain == 1);
    CHECK(probe->tinted == 0);
    w->SetImageColor(core::Color::Red);
    w->Draw(dc);
    CHECK(probe->tinted == 1);
    CHECK(probe->tint == core::Color::Red);
}

// Sprites: a picture may be a region of its image, a sheet's @spritesheet sprite, or a frame or a
// clip of a sprite atlas, which a provider that has atlases resolves.
namespace
{
    // A 64 by 32 sheet for any path; an atlas named "{atlas}" with a trimmed frame "hero" (a 10 by
    // 20 region cut from a 32 by 32 frame, 11 in and 6 down) and clips "walk" (three frames,
    // round and round) and "wave" (two frames, once).
    struct Sheets : IResourceProvider
    {
        Sheets() : IResourceProvider(core::DefaultAllocator()) {}
        static inline core::u8 kPixels[64 * 32 * 4]{};
        image::OwnedImageData sheet{64, 32, image::PixelFormat::RGBA8, core::Span<const core::u8>(kPixels, sizeof(kPixels))};
        core::Array<core::String> asked;
        const image::ImageData* LoadImage(core::StringView path) override
        {
            asked.PushBack(core::String(path));
            return &sheet;
        }
        bool LoadText(core::StringView, core::String&) override { return false; }
        const foundation::vg::svg::SVGDocument* LoadSvg(core::StringView) override { return nullptr; }
        bool LoadSprite(core::StringView atlas, core::StringView name, SpriteImage& out) override
        {
            if (atlas != core::StringView(u8"{atlas}") || name != core::StringView(u8"hero"))
                return false;
            out = SpriteImage{&sheet, core::Rectangle{40.0f, 0.0f, 10.0f, 20.0f}, core::Float2{32.0f, 32.0f}, core::Float2{11.0f, 6.0f}};
            return true;
        }
        bool LoadSpriteClip(core::StringView atlas, core::StringView name, SpriteClipImage& out) override
        {
            if (atlas != core::StringView(u8"{atlas}"))
                return false;
            const core::usize count = name == core::StringView(u8"walk") ? 3u : name == core::StringView(u8"wave") ? 2u : 0u;
            for (core::usize i = 0; i < count; ++i)
                out.Frames.PushBack(SpriteImage{&sheet, core::Rectangle{static_cast<core::f32>(i) * 16.0f, 0.0f, 16.0f, 16.0f}});
            out.SecondsPerFrame = 0.1f;
            out.Loop = name == core::StringView(u8"walk");
            return count != 0;
        }
    };

    struct SpriteBed
    {
        Sheets resources;
        core::RefPtr<GUIContext> context = core::MakeRef<GUIContext>(core::DefaultAllocator());
        core::RefPtr<SceneRoot> root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), context);
        SpriteBed()
        {
            root->SetSize(core::Float2{200.0f, 200.0f});
            root->EditLayoutStyle([](LayoutStyle& s) { s.AlignItems = Align::Start; });
            context->SetResourceProvider(&resources);
        }
        core::RefPtr<Image> Add(const char8_t* source)
        {
            auto w = Make<Image>();
            w->SetSource(core::String(source));
            root->AddChild(w.Get());
            (void)root->UpdateLayout();
            return w;
        }
    };

    // The x extent of what a canvas drew.
    core::Float2 DrawnSpan(const vg::VGBatch& batch)
    {
        core::Float2 span{1e9f, -1e9f};
        for (const vg::VGVertex& v : batch.vertices)
        {
            span.x = core::Min(span.x, v.position.x);
            span.y = core::Max(span.y, v.position.x);
        }
        return span;
    }
}

TEST_CASE("image: a source's fragment names a region, and an inline SVG has none")
{
    core::StringView path, fragment;
    SplitImageFragment(core::StringView(u8"atlas.png#xywh=8,0,16,4"), path, fragment);
    CHECK(path == core::StringView(u8"atlas.png"));
    core::Rectangle region;
    REQUIRE(ParseRegionFragment(fragment, region));
    CHECK(region.x == doctest::Approx(8.0f));
    CHECK(region.height == doctest::Approx(4.0f));
    CHECK_FALSE(ParseRegionFragment(core::StringView(u8"xywh=1,2,3"), region));
    CHECK_FALSE(ParseRegionFragment(core::StringView(u8"xywh=0,0,0,4"), region));
    CHECK_FALSE(ParseRegionFragment(core::StringView(u8"walk_0"), region));
    SplitImageFragment(core::StringView(u8"data:image/svg+xml,<svg fill='#fff'/>"), path, fragment);
    CHECK(fragment.Size() == 0u);
}

TEST_CASE("image: a region of an image is its picture, sized as the region")
{
    SpriteBed bed;
    auto w = bed.Add(u8"atlas.png#xywh=16,0,16,8");
    CHECK(bed.resources.asked.Back() == core::StringView(u8"atlas.png"));
    CHECK(w->GetSize().x == doctest::Approx(16.0f));
    CHECK(w->GetSize().y == doctest::Approx(8.0f));
    auto* picture = core::Cast<ImageDrawable>(w->GetDrawable());
    REQUIRE(picture != nullptr);
    CHECK(picture->Region.x == doctest::Approx(16.0f));
}

TEST_CASE("image: a sheet's sprite, written as the sheet's src, is its atlas's region")
{
    SpriteBed bed;
    auto w = Make<Image>();
    w->AddClass(core::StringView(u8"star"));
    bed.root->AddChild(w.Get());
    StyleManager styles;
    styles.SetResourceProvider(&bed.resources);
    styles.SetStyleSheet(CSSParser::Parse(core::StringView(
        u8"@spritesheet ui { src: url(theme/atlas.png); star: 32 16 16 16; } .star { src: url(star); }")));
    styles.ApplyTree(*bed.root.Get());
    (void)bed.root->UpdateLayout();
    auto* picture = core::Cast<ImageDrawable>(w->GetDrawable());
    REQUIRE(picture != nullptr);
    CHECK(picture->Region.x == doctest::Approx(32.0f));
    CHECK(picture->Region.y == doctest::Approx(16.0f));
    CHECK(bed.resources.asked.Back() == core::StringView(u8"theme/atlas.png"));
}

TEST_CASE("image: a sprite atlas's trimmed frame keeps its frame's size and places its region in it")
{
    SpriteBed bed;
    auto w = bed.Add(u8"{atlas}#hero");
    CHECK(w->GetSize().x == doctest::Approx(32.0f)); // the untrimmed frame
    w->SetSize(core::Float2{64.0f, 64.0f});          // twice the frame
    vg::VGContext ctx;
    DrawContext dc{ctx};
    w->Draw(dc);
    const core::Float2 span = DrawnSpan(ctx.GetBatch());
    CHECK(span.x == doctest::Approx(22.0f)); // 11 in, doubled
    CHECK(span.y == doctest::Approx(42.0f)); // and 10 wide, doubled
    CHECK(bed.Add(u8"{atlas}#nobody")->GetDrawable() == nullptr);
}

TEST_CASE("image: a sprite atlas's clip plays on the GUI's clock, round and round or once")
{
    SpriteBed bed;
    auto walk = bed.Add(u8"{atlas}#walk");
    auto* clip = core::Cast<SpriteClipDrawable>(walk->GetDrawable());
    REQUIRE(clip != nullptr);
    CHECK(walk->GetSize().x == doctest::Approx(16.0f));
    CHECK(clip->CurrentFrame() == core::usize{0});
    bed.context->Update(core::Duration::FromSeconds(0.15));
    CHECK(clip->CurrentFrame() == core::usize{1});
    CHECK(walk->NeedsRedraw());
    bed.context->Update(core::Duration::FromSeconds(0.2)); // 0.35: past the end, round to 0.05
    CHECK(clip->CurrentFrame() == 0u);

    auto wave = bed.Add(u8"{atlas}#wave");
    auto* once = core::Cast<SpriteClipDrawable>(wave->GetDrawable());
    REQUIRE(once != nullptr);
    bed.context->Update(core::Duration::FromSeconds(0.25));
    CHECK(once->CurrentFrame() == 1u); // holds the last frame
    CHECK_FALSE(once->IsAnimated());
    bed.context->Update(core::Duration::FromSeconds(0.25));
    CHECK(once->CurrentFrame() == 1u);
    CHECK(clip->IsAnimated()); // the loop plays on
}
