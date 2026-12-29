// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// GUI - effects through VG: filter's blur and colour functions, backdrop-filter's blur,
// mix-blend-mode, group opacity through
// layers, and overflow clipping to rounded corners. Each is parsed, applied, animated where it can
// move, and drawn.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vg;
import foundation.gui;

using namespace foundation::gui;
namespace core = foundation::core;
namespace vg = foundation::vg;

namespace
{
    core::StringView SV(const char8_t* s) { return core::StringView(s); }

    core::RefPtr<UIWidget> Box(const char8_t* tag)
    {
        auto w = core::MakeRef<UIWidget>(core::DefaultAllocator());
        w->SetTag(SV(tag));
        w->SetSize(core::Float2{100.0f, 50.0f});
        return w;
    }

    void Apply(UIWidget& w, const char8_t* css)
    {
        StyleSheet sheet = CSSParser::Parse(SV(css));
        ApplyStyle(w, sheet.Resolve(w));
    }

    // Draws `node` into a canvas with layers on (and stencil fills, when asked).
    void DrawWith(Node& node, vg::VGContext& canvas, bool stencil = false)
    {
        canvas.SetLayers(true);
        canvas.SetStencilFills(stencil);
        DrawContext dc{canvas};
        node.Draw(dc);
    }
}

TEST_CASE("effects: filter lists parse blur and the colour functions, and refuse the rest")
{
    const auto parsed = ParseFilters(SV(u8"blur(4px) blur(3px)"));
    REQUIRE(parsed.HasValue());
    REQUIRE(parsed.Value().Size() == 2u);
    CHECK(parsed.Value()[0].Amount.Value == doctest::Approx(4.0f));
    CHECK(ParseFilters(SV(u8"none")).Value().IsEmpty());
    CHECK(ParseFilters(SV(u8"blur()")).Value()[0].Amount.Value == doctest::Approx(0.0f));
    CHECK_FALSE(ParseFilters(SV(u8"blur(-1px)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"blur(10%)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"blur(2px) url(#f)")).HasValue());

    // Numbers and percentages; nothing is 100%, and a share past 100% stops there.
    const auto one = [](const char8_t* text) { return ParseFilters(SV(text)).Value()[0]; };
    CHECK(one(u8"grayscale(1)").Kind == FilterKind::Grayscale);
    CHECK(one(u8"grayscale(50%)").Number == doctest::Approx(0.5f));
    CHECK(one(u8"grayscale()").Number == doctest::Approx(1.0f));
    CHECK(one(u8"grayscale(250%)").Number == doctest::Approx(1.0f));
    CHECK(one(u8"brightness(2)").Number == doctest::Approx(2.0f)); // a factor, not a share
    CHECK(one(u8"saturate(300%)").Number == doctest::Approx(3.0f));
    CHECK(one(u8"opacity(0.25)").Kind == FilterKind::Opacity);
    CHECK(one(u8"hue-rotate(90deg)").Number == doctest::Approx(90.0f));
    CHECK(one(u8"hue-rotate(0.5turn)").Number == doctest::Approx(180.0f));
    CHECK(one(u8"hue-rotate(-45deg)").Number == doctest::Approx(-45.0f));
    CHECK(one(u8"hue-rotate()").Number == doctest::Approx(0.0f));
    CHECK(ParseFilters(SV(u8"blur(2px) sepia(1) contrast(1.2) invert(0)")).Value().Size() == 4u);
    CHECK_FALSE(ParseFilters(SV(u8"grayscale(-1)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"brightness(2px)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"hue-rotate(90)")).HasValue()); // an angle needs its unit

    // backdrop-filter blurs only: a colour function there is refused, not quietly dropped.
    StyleValue backdrop;
    CHECK(ParseStyleValue(StyleGrammar::BackdropFilters, SV(u8"blur(4px)"), backdrop));
    CHECK_FALSE(ParseStyleValue(StyleGrammar::BackdropFilters, SV(u8"grayscale(1)"), backdrop));
    CHECK_FALSE(ParseStyleValue(StyleGrammar::BackdropFilters, SV(u8"drop-shadow(1px 1px red)"), backdrop));
}

TEST_CASE("effects: drop-shadow parses as one shadow, without spread or inset")
{
    const auto parsed = ParseFilters(SV(u8"drop-shadow(2px 3px 4px red)"));
    REQUIRE(parsed.HasValue());
    const FilterFunction& f = parsed.Value()[0];
    CHECK(f.Kind == FilterKind::DropShadow);
    CHECK(f.Shadow.OffsetX.Value == doctest::Approx(2.0f));
    CHECK(f.Shadow.OffsetY.Value == doctest::Approx(3.0f));
    CHECK(f.Shadow.Blur.Value == doctest::Approx(4.0f));
    CHECK(f.Shadow.ShadowColor.r == doctest::Approx(1.0f));
    CHECK(ParseFilters(SV(u8"drop-shadow(rgba(0,0,0,0.5) 1px 1px)")).HasValue()); // the colour first
    CHECK(ParseFilters(SV(u8"drop-shadow(1px 1px) grayscale(1)")).Value().Size() == 2u);
    CHECK_FALSE(ParseFilters(SV(u8"drop-shadow(1px)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"drop-shadow(1px 1px 2px 3px)")).HasValue()); // a spread
    CHECK_FALSE(ParseFilters(SV(u8"drop-shadow(inset 1px 1px)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"drop-shadow(1px 1px -2px)")).HasValue());
    CHECK_FALSE(ParseFilters(SV(u8"drop-shadow(1px 1px, 2px 2px)")).HasValue());

    // From none, a shadow grows from a transparent one in place.
    StyleValue none, shadow;
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"none"), none));
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"drop-shadow(4px 8px 2px black)"), shadow));
    const StyleValue half = InterpolateStyleValue(none, shadow, 0.5f);
    REQUIRE(half.Filters.Size() == 1u);
    CHECK(half.Filters[0].Shadow.OffsetY.Value == doctest::Approx(4.0f));
    CHECK(half.Filters[0].Shadow.Blur.Value == doctest::Approx(1.0f));
    CHECK(half.Filters[0].Shadow.ShadowColor.a == doctest::Approx(0.5f));
}

TEST_CASE("effects: a drop shadow is the box's, and a colour function after it filters its colour")
{
    auto w = Box(u8"card");
    Apply(*w.Get(), u8"card { filter: drop-shadow(2px 3px 4px red); }");
    const vg::VGDropShadow& shadow = w->GetBox().FilterShadow;
    CHECK(shadow.offset.x == doctest::Approx(2.0f));
    CHECK(shadow.offset.y == doctest::Approx(3.0f));
    CHECK(shadow.blur == doctest::Approx(4.0f)); // a standard deviation, as blur()'s
    CHECK(shadow.color.r == doctest::Approx(1.0f));
    CHECK(w->GetBox().NeedsLayer());

    // Before the shadow, a filter changes the picture the shadow is cut from, not its colour;
    // after it, the shadow's colour too.
    Apply(*w.Get(), u8"card { filter: invert(1) drop-shadow(1px 1px red); }");
    CHECK(w->GetBox().FilterShadow.color.r == doctest::Approx(1.0f));
    CHECK(w->GetBox().FilterColor == vg::VGColorMatrix::Invert(1.0f));
    Apply(*w.Get(), u8"card { filter: drop-shadow(1px 1px red) invert(1); }");
    CHECK(w->GetBox().FilterShadow.color.r == doctest::Approx(0.0f));
    CHECK(w->GetBox().FilterShadow.color.g == doctest::Approx(1.0f));
    CHECK(w->GetBox().FilterColor == vg::VGColorMatrix::Invert(1.0f));

    Apply(*w.Get(), u8"card { filter: none; }");
    CHECK(w->GetBox().FilterShadow.IsNone());
}

TEST_CASE("effects: a drop shadow draws with the layer in device pixels, and reaches the node's ink")
{
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    root->SetDisplayScale(2.0f);
    auto card = Box(u8"card");
    root->AddChild(card.Get());
    Apply(*card.Get(), u8"card { background-color: white; filter: drop-shadow(10px 0 2px black); }");
    vg::VGContext canvas;
    DrawWith(*root.Get(), canvas);
    REQUIRE(canvas.GetBatch().layers.Size() == 1u);
    const vg::VGDropShadow& shadow = canvas.GetBatch().layers[0].shadow;
    CHECK(shadow.offset.x == doctest::Approx(20.0f));
    CHECK(shadow.blur == doctest::Approx(4.0f));
    const Rect ink = card->GetSubtreeInk();
    CHECK(ink.x + ink.width == doctest::Approx(100.0f + 10.0f + 6.0f)); // moved, then three sigmas
}

TEST_CASE("effects: colour filters interpolate from their identity")
{
    StyleValue none, grey, turned;
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"none"), none));
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"grayscale(1) brightness(0.5)"), grey));
    const StyleValue half = InterpolateStyleValue(none, grey, 0.5f);
    REQUIRE(half.Filters.Size() == 2u);
    CHECK(half.Filters[0].Number == doctest::Approx(0.5f));  // from grayscale(0)
    CHECK(half.Filters[1].Number == doctest::Approx(0.75f)); // from brightness(1)
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"hue-rotate(-90deg)"), turned));
    CHECK(InterpolateStyleValue(none, turned, 0.5f).Filters[0].Number == doctest::Approx(-45.0f)); // may turn back
    CHECK(InterpolateStyleValue(none, grey, -0.5f).Filters[0].Number == doctest::Approx(0.0f));    // never below 0
}

TEST_CASE("effects: the colour functions fold into the box's matrix in order, opacity() into its opacity")
{
    auto w = Box(u8"card");
    Apply(*w.Get(), u8"card { filter: brightness(0.5) invert(1) opacity(50%) blur(2px) opacity(0.5); }");
    const NodeBox& box = w->GetBox();
    CHECK(box.FilterColor == vg::VGColorMatrix::Brightness(0.5f).Then(vg::VGColorMatrix::Invert(1.0f)));
    CHECK(box.FilterOpacity == doctest::Approx(0.25f));
    CHECK(box.FilterBlur == doctest::Approx(2.0f));
    CHECK(box.NeedsLayer());

    Apply(*w.Get(), u8"card { filter: grayscale(0) brightness(1); }"); // all identities
    CHECK(w->GetBox().FilterColor.IsIdentity());
    CHECK_FALSE(w->GetBox().NeedsLayer());
    Apply(*w.Get(), u8"card { filter: opacity(0.5); }"); // alone, still a layer: the subtree fades as one
    CHECK(w->GetBox().NeedsLayer());
}

TEST_CASE("effects: a colour filter draws the node through a layer carrying its matrix")
{
    auto card = Box(u8"card");
    Apply(*card.Get(), u8"card { background-color: red; filter: grayscale(100%) opacity(0.5); }");
    card->SetAlpha(0.5f);
    vg::VGContext canvas;
    DrawWith(*card.Get(), canvas);
    REQUIRE(canvas.GetBatch().layers.Size() == 1u);
    const vg::VGLayer& layer = canvas.GetBatch().layers[0];
    CHECK(layer.color == vg::VGColorMatrix::Grayscale(1.0f));
    CHECK(layer.opacity == doctest::Approx(0.25f)); // the node's alpha times opacity()
}

TEST_CASE("effects: filters interpolate, from none through blur(0)")
{
    StyleValue none, blur;
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"none"), none));
    REQUIRE(ParseStyleValue(StyleGrammar::Filters, SV(u8"blur(8px)"), blur));
    const StyleValue half = InterpolateStyleValue(none, blur, 0.5f);
    REQUIRE(half.Filters.Size() == 1u);
    CHECK(half.Filters[0].Amount.Value == doctest::Approx(4.0f));
    // An overshooting easing does not take a blur below zero.
    CHECK(InterpolateStyleValue(none, blur, -0.25f).Filters[0].Amount.Value == doctest::Approx(0.0f));
    CHECK(IsTransitionable(SV(u8"filter")));
    CHECK(IsTransitionable(SV(u8"backdrop-filter")));
}

TEST_CASE("effects: the sheet's filter, backdrop filter and blend become the box's")
{
    auto w = Box(u8"card");
    Apply(*w.Get(), u8"card { filter: blur(3px) blur(4px); backdrop-filter: blur(6px); mix-blend-mode: screen; }");
    const NodeBox& box = w->GetBox();
    CHECK(box.FilterBlur == doctest::Approx(5.0f)); // two blurs combine as the square root of the sum of squares
    CHECK(box.BackdropBlur == doctest::Approx(6.0f));
    CHECK(box.BlendMode == vg::VGBlendMode::Screen);
    CHECK(box.NeedsLayer());

    Apply(*w.Get(), u8"card { mix-blend-mode: plus-lighter; }");
    CHECK(w->GetBox().BlendMode == vg::VGBlendMode::Additive);
    CHECK(w->GetBox().FilterBlur == doctest::Approx(0.0f)); // the sheet owns the box, so the blur is dropped
    Apply(*w.Get(), u8"card { mix-blend-mode: difference; }"); // not a mode VG composites
    CHECK(w->GetBox().BlendMode == vg::VGBlendMode::Normal);
}

TEST_CASE("effects: a faded node with children draws through one layer, a faded leaf does not")
{
    auto parent = Box(u8"panel");
    auto child = Box(u8"button");
    parent->AddChild(child.Get());
    Apply(*child.Get(), u8"button { background-color: red; }");
    parent->SetAlpha(0.5f);
    {
        vg::VGContext canvas;
        DrawWith(*parent.Get(), canvas);
        REQUIRE(canvas.GetBatch().layers.Size() == 1u);
        CHECK(canvas.GetBatch().layers[0].opacity == doctest::Approx(0.5f));
    }
    child->SetAlpha(0.5f);
    parent->SetAlpha(1.0f);
    {
        vg::VGContext canvas;
        DrawWith(*parent.Get(), canvas);
        CHECK(canvas.GetBatch().layers.IsEmpty()); // the leaf's opacity multiplies into its draws
    }
}

TEST_CASE("effects: a filter blurs the node's layer in device pixels, and a blend composites it")
{
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    root->SetDisplayScale(2.0f);
    auto card = Box(u8"card");
    root->AddChild(card.Get());
    Apply(*card.Get(), u8"card { background-color: white; filter: blur(3px); mix-blend-mode: multiply; }");
    vg::VGContext canvas;
    DrawWith(*root.Get(), canvas);
    REQUIRE(canvas.GetBatch().layers.Size() == 1u);
    const vg::VGLayer& layer = canvas.GetBatch().layers[0];
    CHECK(layer.blur == doctest::Approx(6.0f)); // 3 logical units at 2x
    CHECK(layer.blendMode == vg::VGBlendMode::Multiply);
}

TEST_CASE("effects: a backdrop filter blurs what is behind the box")
{
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    auto behind = Box(u8"wall");
    auto glass = Box(u8"glass");
    root->AddChild(behind.Get());
    root->AddChild(glass.Get());
    Apply(*behind.Get(), u8"wall { background-color: blue; }");
    Apply(*glass.Get(), u8"glass { background-color: rgba(255,255,255,0.3); backdrop-filter: blur(5px); }");
    vg::VGContext canvas;
    DrawWith(*root.Get(), canvas);
    bool backdrop = false;
    for (const vg::VGLayer& layer : canvas.GetBatch().layers)
        backdrop = backdrop || layer.backdropBlur == doctest::Approx(5.0f);
    CHECK(backdrop);
}

TEST_CASE("effects: overflow clips the children, to the rounded corners through a clip path")
{
    auto card = Box(u8"card");
    auto inner = Box(u8"inner");
    card->AddChild(inner.Get());
    Apply(*inner.Get(), u8"inner { background-color: red; }");
    Apply(*card.Get(), u8"card { overflow: hidden; border-radius: 12px; }");
    CHECK(card->ClipsChildren());

    vg::VGContext canvas;
    DrawWith(*card.Get(), canvas, true);
    bool stencilClipped = false;
    for (const vg::VGCommand& cmd : canvas.GetBatch().commands)
        stencilClipped = stencilClipped || cmd.clipMode == vg::VGClipMode::Stencil;
    CHECK(stencilClipped);

    // Square corners: a scissor, no stencil.
    Apply(*card.Get(), u8"card { overflow: hidden; }");
    vg::VGContext square;
    DrawWith(*card.Get(), square, true);
    for (const vg::VGCommand& cmd : square.GetBatch().commands)
        CHECK(cmd.clipMode != vg::VGClipMode::Stencil);

    Apply(*card.Get(), u8"card { overflow: visible; }");
    CHECK_FALSE(card->ClipsChildren());
}

TEST_CASE("effects: overflow clips the children inside the border, to the padding box and its smaller corners")
{
    auto card = Box(u8"card");
    Apply(*card.Get(), u8"card { overflow: hidden; border: 4px solid black; border-radius: 22px; }");
    const NodeBox& box = card->GetBox();
    const Rect padding = box.PaddingRect(card->GetLocalBounds());
    CHECK(padding.x == doctest::Approx(4.0f));
    CHECK(padding.y == doctest::Approx(4.0f));
    CHECK(padding.width == doctest::Approx(92.0f));
    CHECK(padding.height == doctest::Approx(42.0f));
    CHECK(box.PaddingRadii().topLeft == doctest::Approx(18.0f)); // 22, less the 4px border

    // Uneven borders: a corner is cut by the wider of its two, and never below zero.
    Apply(*card.Get(), u8"card { overflow: hidden; border-width: 2px 6px 30px 2px; border-style: solid; border-radius: 22px; }");
    CHECK(card->GetBox().PaddingRadii().topRight == doctest::Approx(16.0f));
    CHECK(card->GetBox().PaddingRadii().bottomLeft == doctest::Approx(0.0f));

    // Square corners with a border: the children's scissor is the padding box, not the border box.
    auto inner = Box(u8"inner");
    card->AddChild(inner.Get());
    Apply(*inner.Get(), u8"inner { background-color: red; }");
    Apply(*card.Get(), u8"card { overflow: hidden; border: 4px solid black; }");
    vg::VGContext canvas;
    DrawWith(*card.Get(), canvas);
    bool sawInner = false;
    for (const vg::VGCommand& cmd : canvas.GetBatch().commands)
        if (cmd.clipMode == vg::VGClipMode::Scissor)
        {
            sawInner = true;
            CHECK(cmd.clipRect.x >= 4.0f - 0.01f);
            CHECK(cmd.clipRect.y >= 4.0f - 0.01f);
            CHECK(cmd.clipRect.x + cmd.clipRect.width <= 96.0f + 0.01f);
            CHECK(cmd.clipRect.y + cmd.clipRect.height <= 46.0f + 0.01f);
        }
    CHECK(sawInner);
}

namespace
{
    // A picture that fills its rectangle with one colour.
    struct SolidProbeDrawable : Drawable
    {
        void Draw(DrawContext& ctx, const Rect& dest) override { ctx.VG().FillRect(dest.ToRectangle(), core::Color::White); }
        [[nodiscard]] core::Optional<core::Float2> IntrinsicSize() const override { return core::Float2{100.0f, 50.0f}; }
    };
}

TEST_CASE("effects: an image with rounded corners clips its picture to them, as CSS rounds a replaced element")
{
    auto picture = core::MakeRef<Image>(core::DefaultAllocator());
    picture->SetTag(SV(u8"img"));
    picture->SetSize(core::Float2{100.0f, 50.0f});
    picture->SetDrawable(core::MakeRef<SolidProbeDrawable>(core::DefaultAllocator()));
    Apply(*picture.Get(), u8"img { border-radius: 8px; }");
    vg::VGContext canvas;
    DrawWith(*picture.Get(), canvas, true);
    bool stencilClipped = false;
    for (const vg::VGCommand& cmd : canvas.GetBatch().commands)
        stencilClipped = stencilClipped || cmd.clipMode == vg::VGClipMode::Stencil;
    CHECK(stencilClipped);

    // Square corners: no path clip.
    Apply(*picture.Get(), u8"img { border-radius: 0; }");
    vg::VGContext square;
    DrawWith(*picture.Get(), square, true);
    for (const vg::VGCommand& cmd : square.GetBatch().commands)
        CHECK(cmd.clipMode != vg::VGClipMode::Stencil);
}

TEST_CASE("effects: a transition moves a filter's blur")
{
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    auto card = Box(u8"card");
    root->AddChild(card.Get());
    StyleManager styles(CSSParser::Parse(
        SV(u8"card { filter: blur(0px); transition: filter 1s linear; } card.soft { filter: blur(10px); }")));
    styles.ApplyTree(*root.Get());
    card->AddClass(SV(u8"soft"));
    styles.ApplyTree(*root.Get());
    root->GetContext().Update(core::Duration::FromSeconds(0.5));
    styles.ApplyTree(*root.Get());
    CHECK(card->GetBox().FilterBlur == doctest::Approx(5.0f).epsilon(0.05));
}

namespace
{
    // A widget that records the text effects its draw sees.
    struct EffectProbe : UIWidget
    {
        vg::TextEffects seen{};
        void OnDraw(DrawContext& ctx, const Rect&) override { seen = ctx.VG().GetTextEffects(); }
    };
}

TEST_CASE("effects: text-shadow, text-outline and text-glow reach the text, inherited and overridden")
{
    auto parent = Box(u8"menu");
    auto child = core::MakeRef<EffectProbe>(core::DefaultAllocator());
    child->SetTag(SV(u8"item"));
    child->SetSize(core::Float2{40.0f, 20.0f});
    parent->AddChild(child.Get());
    Apply(*parent.Get(), u8"menu { text-shadow: 1px 2px 3px rgba(0,0,0,0.5); text-glow: 6px #ffcc66; }");
    Apply(*child.Get(), u8"item { text-outline: 2px #101010; text-glow: none; }");
    {
        vg::VGContext canvas;
        DrawWith(*parent.Get(), canvas);
        const vg::TextEffects& e = child->seen;
        CHECK(e.shadowOffset.y == doctest::Approx(2.0f)); // the parent's, inherited
        CHECK(e.shadowBlur == doctest::Approx(3.0f));
        CHECK(e.outlineWidth == doctest::Approx(2.0f));   // its own
        CHECK(e.outlineColor.r == doctest::Approx(16.0f / 255.0f).epsilon(0.01));
        CHECK_FALSE(e.HasGlow());                          // none, since the parent's glow is turned off
    }
    // A text-glow interpolates, as for an animated title.
    StyleValue from, to;
    REQUIRE(ParseStyleValue(StyleGrammar::TextGlow, SV(u8"2px #ffffff"), from));
    REQUIRE(ParseStyleValue(StyleGrammar::TextGlow, SV(u8"10px #ffffff"), to));
    CHECK(InterpolateStyleValue(from, to, 0.5f).Shadows[0].Blur.Value == doctest::Approx(6.0f));
    CHECK(IsTransitionable(SV(u8"text-glow")));
    StyleValue bad;
    CHECK_FALSE(ParseStyleValue(StyleGrammar::TextOutline, SV(u8"#ffffff"), bad)); // no width
}

TEST_CASE("effects: a fading panel's backdrop blur is of what lies behind it, at its opacity")
{
    // A frosted settings panel fading in (opacity 0 to 1, with children). The blur must see the
    // orbs behind it while it fades, not the panel's own empty layer.
    auto root = core::MakeRef<SceneRoot>(core::DefaultAllocator(), core::MakeRef<GUIContext>(core::DefaultAllocator()));
    auto orb = Box(u8"orb");
    auto panel = Box(u8"panel");
    auto row = Box(u8"row");
    root->AddChild(orb.Get());
    root->AddChild(panel.Get());
    panel->AddChild(row.Get());
    Apply(*orb.Get(), u8"orb { background-color: blue; }");
    Apply(*panel.Get(), u8"panel { background-color: rgba(255,255,255,0.1); backdrop-filter: blur(8px); }");
    Apply(*row.Get(), u8"row { background-color: red; }");
    panel->SetAlpha(0.5f); // mid-fade, so it has a layer of its own
    vg::VGContext canvas;
    DrawWith(*root.Get(), canvas);
    const vg::VGBatch& batch = canvas.GetBatch();
    core::i32 backdrop = -1, group = -1;
    for (core::usize i = 0; i < batch.layers.Size(); ++i)
    {
        if (batch.layers[i].backdropBlur > 0.0f)
            backdrop = static_cast<core::i32>(i);
        else if (batch.layers[i].opacity == doctest::Approx(0.5f))
            group = static_cast<core::i32>(i);
    }
    REQUIRE(backdrop >= 0);
    REQUIRE(group >= 0);
    CHECK(batch.layers[static_cast<core::usize>(backdrop)].parent == -1); // the canvas behind, not the panel's layer
    CHECK(batch.layers[static_cast<core::usize>(backdrop)].bounds.width > 0.0f); // the orb is in it
    // The blurred shape is drawn at the panel's opacity.
    bool halfShape = false;
    for (const vg::VGVertex& v : batch.vertices)
        halfShape = halfShape || (v.color.a == doctest::Approx(0.5f) && v.color.r == doctest::Approx(1.0f) && v.color.g == doctest::Approx(1.0f));
    CHECK(halfShape);
}
