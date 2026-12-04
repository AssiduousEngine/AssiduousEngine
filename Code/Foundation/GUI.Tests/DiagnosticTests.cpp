// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// GUI - loader diagnostics: what the markup loader and the CSS parser report, with line numbers
// where they are known, and the check of a sheet's property names against the style table and the
// registered element types, which a cook warns about or fails on.
#include <doctest/doctest.h>
#include "Core/Prelude.h"
import foundation.core;
import foundation.gui;

using namespace foundation::gui;
namespace core = foundation::core;

namespace
{
    core::StringView SV(const char8_t* s) { return core::StringView(s); }
    bool Has(core::StringView text, core::StringView part) { return MarkupLoader::FindFrom(text, part, 0) < text.Size(); }
    bool Says(const core::Array<GuiDiagnostic>& all, const char8_t* part)
    {
        for (const GuiDiagnostic& d : all)
            if (Has(d.Message.AsView(), SV(part)))
                return true;
        return false;
    }
}

TEST_CASE("diagnostics: markup that does not parse is an error with its line; an unknown element and attribute are warnings")
{
    RegisterGuiElements();
    static const ElementSet elements = ElementSet::All();
    core::Array<GuiDiagnostic> said;
    MarkupLoader loader(elements, core::DefaultAllocator());
    loader.SetDiagnostics(&said);
    CHECK_FALSE(loader.LoadFromString(SV(u8"<Panel>\n  <Label text=\"a\">\n</Panel>")));
    REQUIRE(said.Size() == 1);
    CHECK(said[0].Level == GuiDiagnostic::Severity::Error);
    CHECK(said[0].Line >= 2u);

    said.Clear();
    core::RefPtr<Node> made = loader.LoadFromString(SV(u8"<Panel><Lable text=\"typo\"/><Label txet=\"x\"/></Panel>"));
    REQUIRE(made);
    CHECK(made->ChildCount() == 1); // the unknown element left out, the Label kept
    REQUIRE(said.Size() == 2);
    CHECK(said[0].Level == GuiDiagnostic::Severity::Warning);
    CHECK(Says(said, u8"<Lable>"));
    CHECK(Says(said, u8"'txet'"));

    said.Clear();
    CHECK_FALSE(loader.LoadFromString(SV(u8"<?xml version=\"1.0\"?>")));
    CHECK(said.Size() == 1);

    // Each warning names its line: the line of the dropped element, and the line of the unknown
    // attribute itself (on a line of its own here). An editor can then mark it, and a cook's
    // warning says where it is.
    said.Clear();
    REQUIRE(loader.LoadFromString(SV(u8"<Panel>\n  <Lable text=\"typo\"/>\n  <Label text=\"ok\"\n         txet=\"x\"/>\n</Panel>")));
    REQUIRE(said.Size() == 2);
    for (const GuiDiagnostic& d : said)
        if (Has(d.Message.AsView(), SV(u8"<Lable>")))
            CHECK(d.Line == 2u);
        else if (Has(d.Message.AsView(), SV(u8"'txet'")))
            CHECK(d.Line == 4u);
}

TEST_CASE("diagnostics: the CSS parser says what it skips, each with its line")
{
    core::Array<GuiDiagnostic> said;
    const StyleSheet sheet = CSSParser::Parse(SV(u8"@charset \"utf-8\";\n"
                                                 u8".a { color: red; width 10px; }\n"
                                                 u8".b:hovr { color: blue; }\n"
                                                 u8"@unknown { x: y; }\n"
                                                 u8".c { color: green; }\n"
                                                 u8".d"),
                                              SV(u8"test.css"), &said);
    CHECK(sheet.Rules().Size() == 3); // .a, .b (never matching), .c
    CHECK(Says(said, u8"@charset"));
    CHECK(Says(said, u8"width 10px"));
    CHECK(Says(said, u8".b:hovr"));
    CHECK(Says(said, u8"@unknown"));
    CHECK(Says(said, u8".d"));
    for (const GuiDiagnostic& d : said)
        CHECK(d.Level == GuiDiagnostic::Severity::Warning);
    for (const GuiDiagnostic& d : said)
        if (Has(d.Message.AsView(), SV(u8"width 10px")))
            CHECK(d.Line == 2u);
        else if (Has(d.Message.AsView(), SV(u8".b:hovr")))
            CHECK(d.Line == 3u);

    core::Array<GuiDiagnostic> none;
    (void)CSSParser::Parse(SV(u8"@import \"other.css\"; @media (max-width: 600px) { .a { color: red; } } @keyframes k { from { opacity: 0; } }"),
                           SV(u8"ok.css"), &none);
    CHECK(none.IsEmpty());
}

TEST_CASE("diagnostics: a sheet's property names are checked against the style table and the registered element types")
{
    RegisterGuiElements();
    core::Array<GuiDiagnostic> said;
    const StyleSheet sheet = CSSParser::Parse(SV(u8".a { colour: red; color: red; --accent: #fff; margin: 4px; }\n"
                                                 u8"button { nav-up: #b; }\n"
                                                 u8"@keyframes k { from { opactiy: 0; } to { opacity: 1; } }"));
    CheckStyleSheetNames(sheet, said);
    REQUIRE(said.Size() == 2);
    CHECK(Says(said, u8"'colour'"));
    CHECK(said[0].Line == 1u);
    CHECK(Says(said, u8"'opactiy'"));
    CHECK_FALSE(Says(said, u8"nav-up")); // an element type accepts it by its CSS name
}

TEST_CASE("diagnostics: a shorthand whose value holds var() is known by its name, in a sheet and in markup")
{
    RegisterGuiElements();
    core::Array<GuiDiagnostic> said;
    const StyleSheet sheet = CSSParser::Parse(SV(u8":root { --ink: #2B2350; --lift: 6px; }\n"
                                                 u8".a { border: 4px solid var(--ink); padding: var(--lift) 12px; "
                                                 u8"transition: transform 120ms var(--curve, ease-out); boder: 1px solid var(--ink); }"));
    CheckStyleSheetNames(sheet, said);
    REQUIRE(said.Size() == 1);
    CHECK(Says(said, u8"'boder'")); // a typo stays a typo, var() or not

    said.Clear();
    static const ElementSet elements = ElementSet::All();
    MarkupLoader loader(elements, core::DefaultAllocator());
    loader.SetDiagnostics(&said);
    REQUIRE(loader.LoadFromString(SV(u8"<Panel border=\"4px solid var(--ink)\" padding=\"var(--lift)\"/>")));
    CHECK(said.IsEmpty());
}

TEST_CASE("diagnostics: every shorthand named in the table is one the expansion expands")
{
    // A value each parses: the check knows shorthands by name, so the table and the expansion
    // must agree.
    const auto sample = [](core::StringView name) -> core::StringView
    {
        if (name == SV(u8"transition") || name == SV(u8"animation"))
            return SV(u8"opacity 1s");
        if (name == SV(u8"flex") || name == SV(u8"overflow") || name == SV(u8"gap") || name == SV(u8"padding") ||
            name == SV(u8"margin") || name == SV(u8"inset") || name == SV(u8"border-width") || name == SV(u8"border-radius") ||
            name == SV(u8"padding-inline") || name == SV(u8"margin-inline") || name == SV(u8"inset-inline"))
            return SV(u8"4px");
        if (name == SV(u8"flex-flow"))
            return SV(u8"row wrap");
        if (name == SV(u8"border-color") || name == SV(u8"background"))
            return SV(u8"red");
        if (name == SV(u8"border-style"))
            return SV(u8"solid");
        return SV(u8"1px solid red"); // border and its sides
    };
    for (const char8_t* shorthand : kStyleShorthands)
    {
        INFO(reinterpret_cast<const char*>(shorthand));
        core::Array<StyleLonghand> longhands;
        REQUIRE(ExpandStyleShorthand(SV(shorthand), sample(SV(shorthand)), longhands));
        REQUIRE_FALSE(longhands.IsEmpty());
        CHECK_FALSE((longhands.Size() == 1 && longhands[0].Name.AsView() == SV(shorthand)));
    }
    CHECK_FALSE(IsStyleShorthand(SV(u8"color")));
    CHECK_FALSE(IsStyleShorthand(SV(u8"border-top-width")));
}
