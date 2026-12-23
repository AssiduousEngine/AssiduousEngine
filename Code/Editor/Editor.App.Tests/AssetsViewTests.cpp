// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// The Assets panel over its markup (Data/Editor/Assets.xml) and a scratch project. The group tree
// and the breadcrumb follow the current group, which lists its subgroups and then its assets, each
// with its name, kind and star. Covers entering a group and opening an asset; the search over every
// group, which shows where each match is, and the type filter, each with an empty state and a way
// back; the tiles or list choice saved with the project; rebuilding when the database changes
// shape; Reveal; dragging the selection, which carries its assets; and the code folders' nodes.

#include <doctest/doctest.h>
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"
#include <initializer_list>

import foundation.core;
import foundation.content;
import foundation.settings;
import foundation.gui;
import foundation.gui.toolkit;
import editor.core;
import editor.app;
import pipeline.core; // AssetCreator
#ifdef HAS_PLUGIN_LUAU
import luau.pipeline; // RegisterLuauScriptCook: a language New Script can write
import luau.foundation; // RegisterLuauScriptBackend
#endif

using namespace foundation::core;
using editor::app::AssetCell;
using editor::app::AssetDrag;
using editor::app::AssetsView;
namespace gui = foundation::gui;
namespace content = foundation::content;

namespace
{
    class BrowserMesh : public ISerializable
    {
        RTTI_OBJECT(BrowserMesh, ISerializable)
    public:
        void Serialize(ISerializer& ar) override { (void)ar; }
    };
    class BrowserSound : public ISerializable
    {
        RTTI_OBJECT(BrowserSound, ISerializable)
    public:
        void Serialize(ISerializer& ar) override { (void)ar; }
    };

    RefPtr<gui::Node> LoadAssets()
    {
        const String path = PathJoin(PathJoin(StringView(reinterpret_cast<const char8_t*>(TEST_SOURCE_DIR)), u8"Data").AsView(), StringView(editor::app::kAssetsViewPath));
        Result<Array<byte>> bytes = ReadFile(path.AsView());
        REQUIRE(bytes.HasValue());
        gui::RegisterGuiElements();
        gui::RegisterToolkitElements();
        static const gui::ElementSet elements = gui::ElementSet::All();
        gui::MarkupLoader loader(elements, DefaultAllocator());
        return loader.LoadFromString(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));
    }

    // Content (Crate, Models (Town (Barrel, Bell)), Sounds).
    struct Bed
    {
        UniquePtr<editor::EditorProject> project;
        editor::EditorContext context{DefaultAllocator()};
        foundation::settings::Settings store{DefaultAllocator()};
        RefPtr<gui::SceneRoot> root = MakeRef<gui::SceneRoot>(DefaultAllocator(), MakeRef<gui::GUIContext>(DefaultAllocator()));
        UniquePtr<editor::app::AssetOperations> ops;
        UniquePtr<AssetsView> view;
        Array<String> created; // what New ran, by its label
        Array<String> createdNames; // and the name each was given
        Array<editor::app::NameRequest> asked; // what asked for a name (the name prompt), in order
        Guid pictured;                     // the asset whose thumbnail is ready (none: nil)
        RefPtr<gui::Drawable> picture;     // what it shows
        content::Group* top = nullptr;
        content::Group* models = nullptr;
        content::Group* town = nullptr;
        content::Instance* crate = nullptr;
        content::Instance* barrel = nullptr;
        Array<Guid> opened;
        editor::CodeTree* code = nullptr; // the code folders shown (none: no code nodes)
        Array<String> codeOpened;          // what the code nodes opened, "<file> builtIn" or "<file>"
        Array<String> pathsOpened;         // what went to the desktop
        bool codeOutside = false;          // the preference names an outside editor

        Bed()
        {
            (void)RemoveDirectoryRecursive(u8"assets_view_project");
            REQUIRE(editor::EditorProject::Create(DefaultAllocator(), u8"assets_view_project", u8"Browse").IsOk());
            project = editor::EditorProject::Open(DefaultAllocator(), u8"assets_view_project");
            REQUIRE(project);
            GlobalTypeRegistry().Register(BrowserMesh::StaticType());
            GlobalTypeRegistry().Register(BrowserSound::StaticType());
            top = project->SourceDb().RootGroup();
            crate = top->CreateInstance(u8"Crate", BrowserMesh::StaticType());
            models = top->CreateGroup(u8"Models");
            town = models->CreateGroup(u8"Town");
            barrel = town->CreateInstance(u8"Barrel", BrowserMesh::StaticType());
            REQUIRE(town->CreateInstance(u8"Bell", BrowserSound::StaticType()) != nullptr);
            REQUIRE(top->CreateGroup(u8"Sounds") != nullptr);
            REQUIRE(crate != nullptr);
            REQUIRE(barrel != nullptr);
            context.SetProject(project.Get());
            context.SetProjectEditorSettings(&store);
            root->SetSize(Float2{900.0f, 600.0f});
            AssetsView::Services services;
            services.context = &context;
            Bed* self = this;
            services.open = [self](content::Instance& instance) { self->opened.PushBack(instance.Id()); };
            editor::app::AssetOperations::Services operations;
            operations.context = &context; // no cook and no deferral, so operations run at once
            ops = MakeUnique<editor::app::AssetOperations>(DefaultAllocator(), Move(operations));
            services.operations = ops.Get();
            services.create = [self](const pipeline::AssetCreator& creator, content::Group*, StringView name)
            {
                self->created.PushBack(creator.label);
                self->createdNames.PushBack(String(name));
            };
            services.askName = [self](editor::app::NameRequest request) { self->asked.PushBack(Move(request)); };
            services.picture = [self](const Guid& id) { return id == self->pictured ? self->picture : RefPtr<gui::Drawable>{}; };
            services.code = [self]() -> const editor::CodeTree* { return self->code; };
            services.openCode = [self](StringView file, bool builtIn) { self->codeOpened.PushBack(builtIn ? Format(u8"{} builtIn", file) : String(file)); };
            services.codeOpensOutside = [self]() { return self->codeOutside; };
            services.openPath = [self](StringView path) { self->pathsOpened.PushBack(String(path)); };
            view = MakeUnique<AssetsView>(DefaultAllocator(), DefaultAllocator(), Move(services), LoadAssets());
            RefPtr<gui::Node> panel = view->Content();
            REQUIRE(panel);
            Cast<gui::UIWidget>(panel.Get())->EditLayoutStyle([](gui::LayoutStyle& s)
            {
                s.Width = gui::LayoutLength::Px(900.0f);
                s.Height = gui::LayoutLength::Px(600.0f);
            });
            root->AddChild(panel.Get());
            // There is no style sheet here, so give the list room of its own (in the editor, the
            // sheet makes it grow).
            view->List()->EditLayoutStyle([](gui::LayoutStyle& s)
            {
                s.Width = gui::LayoutLength::Px(600.0f);
                s.Height = gui::LayoutLength::Px(400.0f);
            });
            view->Rebuild();
            (void)root->UpdateLayout();
        }
        ~Bed()
        {
            view.Reset();
            ops.Reset();
            context.SetProjectEditorSettings(nullptr);
            context.SetProject(nullptr);
            project.Reset();
            (void)RemoveDirectoryRecursive(u8"assets_view_project");
        }
        [[nodiscard]] String Rows() const
        {
            String out;
            for (usize i = 0; i < view->RowCount(); ++i)
            {
                if (!out.IsEmpty())
                    out += u8" ";
                if (view->RowGroup(i) != nullptr)
                    out += u8"/";
                out += view->RowName(i);
            }
            return out;
        }
        [[nodiscard]] i32 RowOf(StringView name) const
        {
            for (usize i = 0; i < view->RowCount(); ++i)
                if (view->RowName(i) == name)
                    return static_cast<i32>(i);
            return -1;
        }
        // The cell that draws a row, after layout.
        AssetCell* Cell(i32 row)
        {
            (void)root->UpdateLayout();
            Array<gui::Node*> pending;
            pending.PushBack(view->List());
            while (!pending.IsEmpty())
            {
                gui::Node* node = pending.Back();
                pending.PopBack();
                if (auto* holder = Cast<gui::ItemRow>(node); holder != nullptr && holder->GetItemIndex() == row)
                    return Cast<AssetCell>(holder->GetContent());
                for (usize i = 0; i < node->ChildCount(); ++i)
                    pending.PushBack(node->GetChildAt(i));
            }
            return nullptr;
        }
    };
}

RTTI_DEFINE_OBJECT(BrowserMesh, "rtti::tests::assetsview")
RTTI_DEFINE_OBJECT(BrowserSound, "rtti::tests::assetsview")

TEST_CASE("assets: a group's subgroups then its assets; entering a group moves the breadcrumb and the tree; an asset opens")
{
    Bed bed;
    CHECK(bed.view->CurrentGroup() == bed.top);
    CHECK(bed.Rows() == String(u8"/Models /Sounds Crate"));
    REQUIRE(bed.view->Crumbs() != nullptr);
    CHECK(bed.view->Crumbs()->ItemCount() == 1u);
    CHECK(bed.view->Crumbs()->ItemAt(0).Text == String(u8"Content"));

    bed.view->OpenRow(bed.RowOf(u8"Models")); // as Enter or a double click
    CHECK(bed.view->CurrentGroup() == bed.models);
    bed.view->OpenRow(bed.RowOf(u8"Town"));
    CHECK(bed.Rows() == String(u8"Barrel Bell"));
    REQUIRE(bed.view->Crumbs()->ItemCount() == 3u);
    CHECK(bed.view->Crumbs()->ItemAt(2).Text == String(u8"Town"));
    gui::TreeView& tree = *bed.view->Tree();
    CHECK(tree.GetSelectedItem() >= 0);
    CHECK(tree.GetItemText(tree.GetSelectedItem()) == String(u8"Town"));

    bed.view->OpenRow(bed.RowOf(u8"Barrel"));
    REQUIRE(bed.opened.Size() == 1u);
    CHECK(bed.opened[0] == bed.barrel->Id());

    // The breadcrumb climbs back.
    REQUIRE(bed.view->Crumbs()->Navigate(0));
    CHECK(bed.view->CurrentGroup() == bed.top);
}

TEST_CASE("assets: a search looks in the group shown and under it, saying where each match is, kept as the group changes; nothing matching says so and clears")
{
    Bed bed;
    bed.view->SetTiles(false);
    bed.view->SetSearch(u8"BAR");
    CHECK(bed.Rows() == String(u8"Barrel"));
    AssetCell* cell = bed.Cell(0);
    REQUIRE(cell != nullptr);
    CHECK(cell->Kind() == StringView(u8"BrowserMesh in Content/Models/Town"));

    // The start of a guid finds it too.
    utf8char chars[37];
    bed.crate->Id().ToChars(chars);
    bed.view->SetSearch(StringView(chars, 8));
    CHECK(bed.Rows() == String(u8"Crate"));

    // Another group chosen keeps the search, looking there and under it.
    bed.view->SetSearch(u8"e");
    CHECK(bed.Rows() == String(u8"Crate Barrel Bell"));
    bed.view->Navigate(*bed.models);
    CHECK(bed.view->SearchText() == StringView(u8"e"));
    CHECK(bed.Rows() == String(u8"Barrel Bell"));
    bed.view->SetSearch(u8"crate");
    CHECK(bed.view->StateTitle() == StringView(u8"Nothing matches crate in Content/Models"));
    bed.view->Navigate(*bed.top);
    CHECK(bed.Rows() == String(u8"Crate"));
    // Reveal shows an asset where it lives, so it ends the search.
    REQUIRE(bed.view->Reveal(bed.barrel->Id()));
    CHECK(bed.view->SearchText().IsEmpty());
    CHECK(bed.view->CurrentGroup() == bed.town);
    bed.view->Navigate(*bed.top);

    bed.view->SetSearch(u8"crate4");
    CHECK(bed.view->RowCount() == 0u);
    CHECK(bed.view->ShowsState());
    CHECK(bed.view->StateTitle() == StringView(u8"Nothing matches crate4"));
    bed.view->SetSearch(StringView{});
    CHECK_FALSE(bed.view->ShowsState());
    CHECK(bed.Rows() == String(u8"/Models /Sounds Crate"));
}

TEST_CASE("assets: the type filter keeps one type, from the types the project has; an empty group says so")
{
    Bed bed;
    bed.view->OpenRow(bed.RowOf(u8"Models"));
    bed.view->OpenRow(bed.RowOf(u8"Town"));
    bed.view->SetTypeFilter(u8"BrowserSound");
    CHECK(bed.Rows() == String(u8"Bell"));
    bed.view->Navigate(*bed.top);
    CHECK(bed.view->RowCount() == 0u); // no sounds, and no groups while filtering
    CHECK(bed.view->StateTitle() == StringView(u8"No BrowserSound here"));
    bed.view->SetTypeFilter(StringView{});
    CHECK(bed.Rows() == String(u8"/Models /Sounds Crate"));

    content::Group* sounds = bed.top->GetGroup(u8"Sounds");
    REQUIRE(sounds != nullptr);
    bed.view->Navigate(*sounds);
    CHECK(bed.view->StateTitle() == StringView(u8"Nothing in Content/Sounds yet"));
}

TEST_CASE("assets: tiles or a list, kept with the project; a favourite starred; a group by its name alone")
{
    Bed bed;
    CHECK(bed.view->ShowsTiles()); // tiles until the project says otherwise
    bed.view->SetTiles(false);
    const editor::app::EditorAssetBrowserSettings* saved = bed.store.Find<editor::app::EditorAssetBrowserSettings>();
    REQUIRE(saved != nullptr);
    CHECK_FALSE(saved->gridMode);
    bed.context.ToggleFavorite(bed.crate->Id());
    bed.view->Rebuild();
    AssetCell* cell = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(cell != nullptr);
    CHECK_FALSE(cell->IsTile());
    CHECK(cell->ShowsStar());
    AssetCell* group = bed.Cell(bed.RowOf(u8"Models"));
    REQUIRE(group != nullptr);
    CHECK(group->Kind().IsEmpty()); // its folder icon marks it as a group, so it has no kind text
}

TEST_CASE("assets: it builds again when the database's shape moves, however it moved; Reveal shows an asset where it lives")
{
    Bed bed;
    REQUIRE(bed.top->CreateInstance(u8"Anvil", BrowserMesh::StaticType()) != nullptr); // as a write from outside the view would
    bed.view->Refresh();
    CHECK(bed.Rows() == String(u8"/Models /Sounds Anvil Crate"));

    REQUIRE(bed.view->Reveal(bed.barrel->Id()));
    CHECK(bed.view->CurrentGroup() == bed.town);
    REQUIRE(bed.view->List()->GetSelectedItem() >= 0);
    CHECK(bed.view->RowName(static_cast<usize>(bed.view->List()->GetSelectedItem())) == StringView(u8"Barrel"));
    CHECK_FALSE(bed.view->Reveal(Guid{9u, 9u}));
}

// Another project's database replaces the one shown (a project opened, or the same one opened
// again): the view lets go of the old rows before it asks its list to reset, since the list reads
// the rows it keeps selected and the old rows point into a database already gone.
TEST_CASE("assets: another project's database shown after the first is gone, with a group selected, builds anew")
{
    Bed bed;
    const i32 models = bed.RowOf(u8"Models");
    REQUIRE(models >= 0);
    bed.view->List()->SetSelectedItem(models);
    REQUIRE(bed.view->List()->GetSelectedItem() == models);

    (void)RemoveDirectoryRecursive(u8"assets_view_second");
    REQUIRE(editor::EditorProject::Create(DefaultAllocator(), u8"assets_view_second", u8"Second").IsOk());
    UniquePtr<editor::EditorProject> second = editor::EditorProject::Open(DefaultAllocator(), u8"assets_view_second");
    REQUIRE(second);
    REQUIRE(second->SourceDb().RootGroup()->CreateGroup(u8"Levels") != nullptr);
    bed.context.SetProject(second.Get());
    bed.project.Reset(); // the first project's groups go with it
    bed.view->Refresh();
    CHECK(bed.RowOf(u8"Levels") >= 0);
    CHECK(bed.RowOf(u8"Models") < 0);

    bed.context.SetProject(nullptr);
    bed.view->Refresh();
    second.Reset();
    (void)RemoveDirectoryRecursive(u8"assets_view_second");
}

TEST_CASE("assets: a drag of the selection carries its assets")
{
    Bed bed;
    bed.view->SetTiles(false);
    bed.view->OpenRow(bed.RowOf(u8"Models"));
    bed.view->OpenRow(bed.RowOf(u8"Town"));
    (void)bed.root->UpdateLayout();
    gui::ListView& list = *bed.view->List();
    list.SelectAll();
    AssetCell* first = bed.Cell(0);
    REQUIRE(first != nullptr);
    const gui::Rect at = first->GetScreenBounds();
    const Float2 press{at.x + 20.0f, at.y + at.height * 0.5f};
    gui::EventDispatcher& d = *bed.root->GetEventDispatcher();
    d.InjectMouseDown(press, gui::MouseButton::Left);
    d.InjectMouseMove(Float2{press.x + 12.0f, press.y + 30.0f});
    d.InjectMouseMove(Float2{press.x + 40.0f, press.y + 80.0f});
    Array<AssetDrag> carried;
    REQUIRE(AssetDrag::ReadAll(d.GetDragPayload(), carried));
    REQUIRE(carried.Size() == 2u);
    CHECK(carried[0].Name == String(u8"Barrel"));
    CHECK(carried[1].Name == String(u8"Bell"));
    CHECK(d.GetDragPayload().Label == String(u8"2 assets"));
    d.InjectMouseUp(Float2{press.x + 40.0f, press.y + 80.0f}, gui::MouseButton::Left);
}

TEST_CASE("assets: under the editor's sheet the toolbar keeps its height however full the body; the type menu opens below its button")
{
    Bed bed;
    String sheet;
    for (const char8_t* file : {u8"Editor/tokens.css", u8"Editor/editor.css", u8"Editor/density-default.css"}) // the tokens first: a parsed string follows no @import
    {
        Result<Array<byte>> bytes = ReadFile(PathJoin(PathJoin(StringView(reinterpret_cast<const char8_t*>(TEST_SOURCE_DIR)), u8"Data").AsView(), StringView(file)).AsView());
        REQUIRE(bytes.HasValue());
        sheet += StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size());
        sheet += u8"\n";
    }
    gui::StyleManager styles;
    styles.SetStyleSheet(gui::CSSParser::Parse(sheet.AsView()));
    // A short panel: the body wants more room than it has.
    Cast<gui::UIWidget>(bed.view->Content().Get())->EditLayoutStyle([](gui::LayoutStyle& s) { s.Height = gui::LayoutLength::Px(120.0f); });
    styles.ApplyTree(*bed.root);
    (void)bed.root->UpdateLayout();
    gui::Node* bar = bed.view->Crumbs()->GetParent();
    REQUIRE(bar != nullptr);
    CHECK(bar->GetSize().y == doctest::Approx(34.0f)); // the density's --bar height, with room above and below the search field

    gui::Node& panel = *bed.view->Content();
    gui::Button* types = nullptr;
    Array<gui::Node*> pending;
    pending.PushBack(&panel);
    while (!pending.IsEmpty() && types == nullptr)
    {
        gui::Node* node = pending.Back();
        pending.PopBack();
        if (auto* widget = Cast<gui::UIWidget>(node); widget != nullptr && widget->GetId() == StringView(u8"assets-types"))
            types = Cast<gui::Button>(node);
        for (usize i = 0; i < node->ChildCount(); ++i)
            pending.PushBack(node->GetChildAt(i));
    }
    REQUIRE(types != nullptr);
    CHECK(types->HandleActivate());
    (void)bed.root->UpdateLayout();
    REQUIRE(bed.view->TypeMenu() != nullptr);
    const gui::Rect button = types->GetScreenBounds();
    const gui::Rect menu = bed.view->TypeMenu()->GetScreenBounds();
    CHECK(menu.y >= button.y + button.height - 1.0f); // below the button, not at the window's corner
    CHECK(menu.x >= button.x - menu.width);
}

TEST_CASE("assets: under the editor's sheet a list row's kind is on its name's baseline and ends where every other row's does")
{
    Bed bed;
    String sheet;
    for (const char8_t* file : {u8"Editor/tokens.css", u8"Editor/editor.css", u8"Editor/density-default.css"}) // the tokens first: a parsed string follows no @import
    {
        Result<Array<byte>> bytes = ReadFile(PathJoin(PathJoin(StringView(reinterpret_cast<const char8_t*>(TEST_SOURCE_DIR)), u8"Data").AsView(), StringView(file)).AsView());
        REQUIRE(bytes.HasValue());
        sheet += StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size());
        sheet += u8"\n";
    }
    gui::StyleManager styles;
    styles.SetStyleSheet(gui::CSSParser::Parse(sheet.AsView()));
    bed.view->SetTiles(false);
    bed.context.ToggleFavorite(bed.barrel->Id()); // one row starred, one not
    bed.ops->ToggleAlwaysExport(bed.barrel->Id()); // and always exported, one not
    bed.view->OpenRow(bed.RowOf(u8"Models"));
    bed.view->OpenRow(bed.RowOf(u8"Town"));
    styles.ApplyTree(*bed.root);
    (void)bed.root->UpdateLayout();
    styles.ApplyTree(*bed.root);
    (void)bed.root->UpdateLayout();
    AssetCell* barrel = bed.Cell(bed.RowOf(u8"Barrel"));
    AssetCell* bell = bed.Cell(bed.RowOf(u8"Bell"));
    REQUIRE(barrel != nullptr);
    REQUIRE(bell != nullptr);
    CHECK(barrel->ShowsStar());
    CHECK_FALSE(bell->ShowsStar());
    const auto kindRight = [](AssetCell& cell)
    {
        const gui::Node* kind = cell.KindLabel();
        const gui::Rect r = kind->GetScreenBounds();
        return r.x + r.width;
    };
    // Every row's Always Export badge and star sit in the same columns, each an icon wide, and a
    // class from another dialog's styles does not stretch them.
    for (usize i = 0; i < barrel->ChildCount() && i < bell->ChildCount(); ++i)
    {
        const gui::Rect a = barrel->GetChildAt(i)->GetScreenBounds();
        const gui::Rect b = bell->GetChildAt(i)->GetScreenBounds();
        CHECK(a.x == doctest::Approx(b.x));
        CHECK(a.width == doctest::Approx(b.width));
    }
    CHECK(barrel->GetChildAt(barrel->ChildCount() - 2)->GetSize().x == doctest::Approx(14.0f)); // Always Export
    CHECK(barrel->ShowsAlwaysExport());
    CHECK_FALSE(bell->ShowsAlwaysExport());
    // When lit, a favourite's star is gold and Always Export is green; both are grey when off. The
    // star's colour token must be defined, or the star shows white.
    const auto starOf = [](AssetCell& cell) { return Cast<gui::Image>(cell.GetChildAt(cell.ChildCount() - 1)); };
    REQUIRE(starOf(*barrel) != nullptr);
    const Color gold = starOf(*barrel)->GetImageColor();
    CHECK(gold.r > gold.b + 0.3f); // yellow: red and green well over blue
    CHECK(gold.g > gold.b + 0.2f);
    CHECK(starOf(*bell)->GetImageColor().r < gold.r);
    CHECK(kindRight(*barrel) == doctest::Approx(kindRight(*bell))); // a row without the star or the badge keeps their columns
    // On one baseline: the name's and the kind's text baselines at the same height.
    const auto baseline = [](const gui::Node& label) { return label.GetScreenBounds().y + label.GetBaseline(); };
    CHECK(baseline(*barrel->NameLabel()) == doctest::Approx(baseline(*barrel->KindLabel())).epsilon(0.02));
}

namespace
{
    // Finds a menu item by its text, in the menu or any of its submenus.
    gui::MenuItem* ItemNamed(gui::Node& menu, StringView text)
    {
        for (usize i = 0; i < menu.ChildCount(); ++i)
        {
            if (auto* item = Cast<gui::MenuItem>(menu.GetChildAt(i)); item != nullptr && item->GetText() == text)
                return item;
            if (gui::MenuItem* found = ItemNamed(*menu.GetChildAt(i), text))
                return found;
        }
        return nullptr;
    }
}

TEST_CASE("assets: at a UI scale, a row's menu opens at the point asked, not at that point scaled again")
{
    Bed bed;
    bed.root->SetDisplayScale(1.25f); // world space (a pointer's) is device pixels, the root's units times 1.25
    (void)bed.root->UpdateLayout();
    gui::ListView& list = *bed.view->List();
    const Float2 at = list.ConvertToWorldSpace(Float2{4.0f, 4.0f}); // where ShowMenuFor opens it
    bed.view->ShowMenuFor(bed.RowOf(u8"Crate"));
    gui::Menu* menu = bed.view->OpenMenu();
    REQUIRE(menu != nullptr);
    (void)bed.root->UpdateLayout();
    const gui::Rect bounds = menu->GetScreenBounds();
    CHECK(bounds.x == doctest::Approx(at.x).epsilon(0.01));
    CHECK(bounds.y == doctest::Approx(at.y).epsilon(0.01));
}

TEST_CASE("assets: an asset's menu, a group's, and the shown group's with New; Delete asks naming what goes, then deletes")
{
    Bed bed;
    gui::ListView& list = *bed.view->List();

    // An asset's row.
    const i32 crate = bed.RowOf(u8"Crate");
    list.SetSelectedItem(crate);
    bed.view->ShowMenuFor(crate);
    gui::Menu* menu = bed.view->OpenMenu();
    REQUIRE(menu != nullptr);
    for (const char8_t* verb : {u8"Open", u8"Rename", u8"Duplicate", u8"Copy GUID", u8"Copy Path", u8"Pin as Favourite", u8"Always Export", u8"Cook", u8"Rebuild", u8"Delete..."})
    {
        CAPTURE(reinterpret_cast<const char*>(verb));
        CHECK(ItemNamed(*menu, verb) != nullptr);
    }
    menu->Close();

    // On a group's row, and on the shown group (the empty space), the menu offers New and New Group.
    bed.view->ShowMenuFor(bed.RowOf(u8"Models"));
    menu = bed.view->OpenMenu();
    REQUIRE(menu != nullptr);
    CHECK(ItemNamed(*menu, u8"Delete Group...") != nullptr);
    CHECK(ItemNamed(*menu, u8"Always Export Its Contents") != nullptr);
    menu->Close();
    bed.view->ShowMenuFor(-1);
    menu = bed.view->OpenMenu();
    REQUIRE(menu != nullptr);
    CHECK(ItemNamed(*menu, u8"New") != nullptr);
    gui::MenuItem* newGroup = ItemNamed(*menu, u8"New Group...");
    REQUIRE(newGroup != nullptr);
    CHECK(ItemNamed(*menu, u8"Cook All") != nullptr); // on the top group it cooks everything
    CHECK(ItemNamed(*menu, u8"Delete Group...") == nullptr); // Content is not deleted
    // New Group asks for the name first; a taken one is refused, and the one given is made and shown.
    CHECK(newGroup->HandleActivate());
    REQUIRE(bed.asked.Size() == 1u);
    CHECK(bed.asked[0].title == StringView(u8"New Group in Content"));
    CHECK(bed.asked[0].suggested == StringView(u8"Group"));
    CHECK_FALSE(bed.asked[0].refusal(u8"Models").IsEmpty());
    CHECK(bed.asked[0].refusal(u8"Props").IsEmpty());
    bed.asked[0].accepted(u8"Props");
    CHECK(bed.view->CurrentGroup() != nullptr);
    CHECK(bed.view->CurrentGroup()->Name() == StringView(u8"Props")); // made and shown
    bed.view->Navigate(*bed.top);

    // Delete on the selection asks for confirmation, naming the asset; the Delete button deletes it.
    list.SetSelectedItem(bed.RowOf(u8"Crate"));
    list.RequestFocus();
    bed.root->GetEventDispatcher()->InjectKeyDown(static_cast<u32>(gui::KeyCode::Delete));
    gui::MessageBox* confirm = bed.view->OpenConfirm();
    REQUIRE(confirm != nullptr);
    CHECK(confirm->GetMessage().ContainsIgnoreCase(u8"Delete Crate?"));
    const Guid id = bed.crate->Id();
    REQUIRE(confirm->ButtonAt(1) != nullptr);
    CHECK(confirm->ButtonAt(1)->HandleActivate()); // Delete
    CHECK(bed.project->SourceDb().GetInstance(id) == nullptr);
    bed.view->Refresh();
    CHECK(bed.RowOf(u8"Crate") < 0);
}

TEST_CASE("assets: a row's name and a tree group's edited in place rename them, a refused name saying why and kept")
{
    Bed bed;
    gui::IModel& rows = *bed.view->List()->GetModel();
    const i32 crate = bed.RowOf(u8"Crate");
    CHECK(rows.IsEditable(gui::ModelIndex{crate, 0}));
    CHECK(rows.SetData(gui::ModelIndex{crate, 0}, gui::Variant(StringView(u8"Box"))));
    CHECK(bed.crate->Name() == StringView(u8"Box"));
    CHECK_FALSE(rows.SetData(gui::ModelIndex{crate, 0}, gui::Variant(StringView(u8"a:b")))); // refused: the editor stays
    CHECK(bed.crate->Name() == StringView(u8"Box"));

    gui::TreeView& tree = *bed.view->Tree();
    gui::IModel& groups = *tree.GetModel();
    i32 townItem = -1;
    for (i32 item = 0; item < static_cast<i32>(tree.GetItemCount()); ++item)
        if (tree.GetItemText(item) == String(u8"Town"))
            townItem = item;
    REQUIRE(townItem >= 0);
    CHECK_FALSE(groups.IsEditable(tree.GetItemIndex(0))); // Content
    CHECK(groups.SetData(tree.GetItemIndex(townItem), gui::Variant(StringView(u8"Village"))));
    CHECK(bed.town->Name() == StringView(u8"Village"));
}

TEST_CASE("assets: assets dropped on a group's row or a group in the tree move into it; one already there or taken there is refused, saying why")
{
    Bed bed;
    gui::IModel& rows = *bed.view->List()->GetModel();
    const gui::DragPayload crate = AssetDrag::Payload(bed.crate->Id(), u8"BrowserMesh", u8"Crate");

    // Onto the Models row: moved.
    gui::ModelDrop drop;
    drop.Payload = &crate;
    drop.Index = gui::ModelIndex{bed.RowOf(u8"Models"), 0};
    drop.Place = gui::DropPlace::On;
    String why;
    CHECK(rows.CanDrop(drop, why) == gui::DropEffect::Move);
    CHECK(why == String(u8"Move into Models"));
    drop.Place = gui::DropPlace::After; // between rows: not a move
    CHECK(rows.CanDrop(drop, why) == gui::DropEffect::None);
    drop.Place = gui::DropPlace::On;
    CHECK(rows.Drop(drop));
    CHECK(&bed.crate->OwningGroup() == bed.models);
    CHECK(bed.crate->Path() == String(u8"Models/Crate"));

    // Into Town through the tree; then back where it is: refused.
    gui::TreeView& tree = *bed.view->Tree();
    gui::IModel& groups = *tree.GetModel();
    i32 townItem = -1, modelsItem = -1;
    for (i32 item = 0; item < static_cast<i32>(tree.GetItemCount()); ++item)
    {
        if (tree.GetItemText(item) == String(u8"Town"))
            townItem = item;
        if (tree.GetItemText(item) == String(u8"Models"))
            modelsItem = item;
    }
    REQUIRE(townItem >= 0);
    gui::ModelDrop onto;
    onto.Payload = &crate;
    onto.Index = tree.GetItemIndex(townItem);
    onto.Place = gui::DropPlace::On;
    CHECK(groups.Drop(onto));
    CHECK(&bed.crate->OwningGroup() == bed.town);
    CHECK(groups.CanDrop(onto, why) == gui::DropEffect::None);
    CHECK(why == String(u8"Already in Models/Town"));

    // A name taken where it would go: refused, saying so.
    REQUIRE(bed.models->CreateInstance(u8"Barrel", BrowserMesh::StaticType()) != nullptr);
    const gui::DragPayload barrel = AssetDrag::Payload(bed.barrel->Id(), u8"BrowserMesh", u8"Barrel");
    onto.Payload = &barrel;
    onto.Index = tree.GetItemIndex(modelsItem);
    CHECK(groups.CanDrop(onto, why) == gui::DropEffect::None);
    CHECK(why == String(u8"Barrel is already in Models"));
}

TEST_CASE("assets: a tile shows its type's glyph until its thumbnail is ready, then the thumbnail; a row, small")
{
    Bed bed;
    CHECK(bed.view->ShowsTiles());
    AssetCell* crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK_FALSE(crate->ShowsPicture());
    bed.picture = RefPtr<gui::Drawable>(gui::SvgDrawable::FromText(DefaultAllocator(), u8"<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8'><rect width='8' height='8'/></svg>").Get());
    REQUIRE(bed.picture);
    bed.pictured = bed.crate->Id();
    bed.context.NotifyThumbnailReady(bed.crate->Id()); // as the thumbnail service tells it
    crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK(crate->ShowsPicture());
    bed.view->SetTiles(false);
    (void)bed.root->UpdateLayout();
    crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK_FALSE(crate->IsTile());
    CHECK(crate->ShowsPicture()); // in its icon's place
}

TEST_CASE("assets: a right click on a group in the tree opens its menu; a browser with no verbs opens none (a crash, 2026-10-25)")
{
    Bed bed;
    gui::TreeView& tree = *bed.view->Tree();
    i32 town = -1;
    for (i32 item = 0; item < static_cast<i32>(tree.GetItemCount()); ++item)
        if (tree.GetItemText(item) == String(u8"Town"))
            town = item;
    REQUIRE(town >= 0);
    tree.EditLayoutStyle([](gui::LayoutStyle& s)
    {
        s.Width = gui::LayoutLength::Px(200.0f);
        s.Height = gui::LayoutLength::Px(300.0f);
    });
    (void)bed.root->UpdateLayout();
    const gui::Rect box = tree.GetScreenBounds();
    const auto rightClick = [&](f32 y)
    {
        gui::EventDispatcher& d = *bed.root->GetEventDispatcher();
        const Float2 at{box.x + 40.0f, y};
        d.InjectMouseMove(at);
        d.InjectMouseDown(at, gui::MouseButton::Right);
        d.InjectMouseUp(at, gui::MouseButton::Right);
    };
    // Each row is one row height tall; Town is the third row (Content, Models, Town).
    const f32 rowHeight = tree.GetRowHeight() > 0.0f ? tree.GetRowHeight() : 26.0f;
    rightClick(box.y + rowHeight * (static_cast<f32>(town) + 0.5f));
    REQUIRE(bed.view->OpenMenu() != nullptr);
    CHECK(bed.view->CurrentGroup() == bed.town);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Delete Group...") != nullptr);
    bed.view->OpenMenu()->Close();

    // The same browser with no verbs: no menu, and no crash.
    AssetsView::Services bare;
    bare.context = &bed.context;
    AssetsView plain(DefaultAllocator(), Move(bare), LoadAssets());
    RefPtr<gui::Node> panel = plain.Content();
    REQUIRE(panel);
    bed.root->RemoveChild(bed.view->Content().Get());
    Cast<gui::UIWidget>(panel.Get())->EditLayoutStyle([](gui::LayoutStyle& s)
    {
        s.Width = gui::LayoutLength::Px(900.0f);
        s.Height = gui::LayoutLength::Px(600.0f);
    });
    bed.root->AddChild(panel.Get());
    plain.Rebuild();
    plain.Tree()->EditLayoutStyle([](gui::LayoutStyle& s)
    {
        s.Width = gui::LayoutLength::Px(200.0f);
        s.Height = gui::LayoutLength::Px(300.0f);
    });
    (void)bed.root->UpdateLayout();
    const gui::Rect plainBox = plain.Tree()->GetScreenBounds();
    gui::EventDispatcher& d = *bed.root->GetEventDispatcher();
    const Float2 at{plainBox.x + 40.0f, plainBox.y + rowHeight * 0.5f};
    d.InjectMouseMove(at);
    d.InjectMouseDown(at, gui::MouseButton::Right);
    d.InjectMouseUp(at, gui::MouseButton::Right);
    CHECK(plain.OpenMenu() == nullptr);
    bed.root->RemoveChild(panel.Get());
}

TEST_CASE("assets: an asset or a group always exported is marked: a tile's corner mark, a row's badge; the menu's toggle redraws it")
{
    Bed bed;
    CHECK(bed.view->ShowsTiles());
    AssetCell* crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK_FALSE(crate->ShowsAlwaysExport());

    // Through the asset's menu, as a user does: the cell redraws with its mark.
    bed.view->ShowMenuFor(bed.RowOf(u8"Crate"));
    REQUIRE(bed.view->OpenMenu() != nullptr);
    gui::MenuItem* always = ItemNamed(*bed.view->OpenMenu(), u8"Always Export");
    REQUIRE(always != nullptr);
    CHECK(always->HandleActivate());
    crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK(crate->ShowsAlwaysExport());

    // A group's contents, and the list's badge.
    bed.ops->ToggleAlwaysExport(*bed.models);
    bed.view->SetTiles(false);
    AssetCell* models = bed.Cell(bed.RowOf(u8"Models"));
    REQUIRE(models != nullptr);
    CHECK_FALSE(models->IsTile());
    CHECK(models->ShowsAlwaysExport());
    crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK(crate->ShowsAlwaysExport());

    bed.ops->ToggleAlwaysExport(bed.crate->Id()); // off again
    bed.view->Rebuild();
    crate = bed.Cell(bed.RowOf(u8"Crate"));
    REQUIRE(crate != nullptr);
    CHECK_FALSE(crate->ShowsAlwaysExport());
}

namespace
{
    i32 TreeItemNamed(gui::TreeView& tree, StringView text)
    {
        for (i32 item = 0; item < static_cast<i32>(tree.GetItemCount()); ++item)
            if (tree.GetItemText(item) == String(text))
                return item;
        return -1;
    }
    void WriteProjectFile(StringView path)
    {
        const String full = PathJoin(u8"assets_view_project", path);
        REQUIRE(CreateDirectories(PathParent(full.AsView())));
        const StringView text = u8"x";
        REQUIRE(WriteFile(full.AsView(), Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size())).IsOk());
    }
}

// The code folders are in the tree as folders: Code first, then Content, then Plugins, each top open
// the first time, a folder within closed until opened and kept as it was when the folders change on
// disk. A code folder shows like a group: its folders, then its files, with the breadcrumb following
// and the type filter hidden; a folder's row opens it, a file's opens where the preference says, and
// its menu offers the other editor, the file manager and its path. Code rows rename and delete
// nothing, and the search looks in the folder shown and under it.
TEST_CASE("assets: the project's code is a folder browser, Code first, its files opening where the preference says")
{
    Bed bed;
    WriteProjectFile(u8"Code/Enemies/Boss.luau");
    WriteProjectFile(u8"Code/Enemies/Waves/Wave1.luau");
    WriteProjectFile(u8"Code/Player.luau");
    WriteProjectFile(u8"Code/.luaurc");
    WriteProjectFile(u8"Plugins/Weather/Plugin.xml");
    editor::CodeTree code(bed.project->Directory(), DefaultAllocator());
    code.Load({});
    bed.code = &code;
    bed.view->Refresh(); // the code folders appeared
    gui::TreeView& tree = *bed.view->Tree();
    const i32 content = TreeItemNamed(tree, u8"Content");
    const i32 codeTop = TreeItemNamed(tree, u8"Code");
    const i32 plugins = TreeItemNamed(tree, u8"Plugins");
    REQUIRE(codeTop >= 0);
    REQUIRE(plugins >= 0);
    CHECK(codeTop < content);
    CHECK(content < plugins);
    CHECK(tree.IsItemExpanded(codeTop));
    // Folders only: a file is a row on the right, never a node.
    CHECK(TreeItemNamed(tree, u8"Player.luau") < 0);
    const i32 enemies = TreeItemNamed(tree, u8"Enemies");
    REQUIRE(enemies >= 0);
    CHECK_FALSE(tree.IsItemExpanded(enemies));

    // Selecting Code shows its folders, then its files (the hidden .luaurc left out).
    tree.FocusItemFromAccess(codeTop); // as the keyboard selects it
    CHECK(bed.view->CodeFolder() == StringView(u8"Code"));
    REQUIRE(bed.view->RowCount() == 2u);
    CHECK(bed.view->RowName(0) == StringView(u8"Enemies"));
    CHECK(bed.view->RowName(1) == StringView(u8"Player.luau"));
    REQUIRE(bed.view->Crumbs() != nullptr);
    CHECK(bed.view->Crumbs()->ItemCount() == 1u);
    CHECK_FALSE(bed.view->ShowsTypeFilter());

    // A folder's row opens it: the breadcrumb and the tree follow.
    bed.view->OpenRow(0);
    CHECK(bed.view->CodeFolder() == StringView(u8"Code/Enemies"));
    REQUIRE(bed.view->Crumbs()->ItemCount() == 2u);
    CHECK(bed.view->Crumbs()->ItemAt(1).Text == StringView(u8"Enemies"));
    CHECK(bed.view->Crumbs()->ItemAt(1).Id == StringView(u8"Code/Enemies"));
    REQUIRE(bed.view->RowCount() == 2u);
    CHECK(bed.view->RowCodePath(0) == StringView(u8"Code/Enemies/Waves"));
    CHECK(bed.view->RowCodePath(1) == StringView(u8"Code/Enemies/Boss.luau"));
    CHECK(tree.IsItemExpanded(TreeItemNamed(tree, u8"Code")));

    // A file's row opens where the preference says.
    bed.view->OpenRow(1);
    REQUIRE(bed.codeOpened.Size() == 1u);
    CHECK(bed.codeOpened[0] == PathJoin(bed.project->Directory(), u8"Code/Enemies/Boss.luau"));

    // The search looks in the folder shown and under it, saying where each match is.
    bed.view->SetSearch(u8"wave");
    REQUIRE(bed.view->RowCount() == 1u);
    CHECK(bed.view->RowCodePath(0) == StringView(u8"Code/Enemies/Waves/Wave1.luau"));
    bed.view->SetSearch(u8"player");
    CHECK(bed.view->RowCount() == 0u);
    CHECK(bed.view->StateTitle() == StringView(u8"Nothing matches player in Code/Enemies"));
    bed.view->SetSearch(StringView{});

    // A file's menu: the preference is the built-in editor, so the other way is the desktop's program.
    bed.view->ShowMenuFor(1);
    REQUIRE(bed.view->OpenMenu() != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Open") != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Rename") == nullptr); // a file's name names its behavior
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Delete...") == nullptr);
    REQUIRE(ItemNamed(*bed.view->OpenMenu(), u8"Open in Outside Editor") != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Open in Outside Editor")->HandleActivate());
    REQUIRE(bed.pathsOpened.Size() == 1u);
    CHECK(bed.pathsOpened[0] == PathJoin(bed.project->Directory(), u8"Code/Enemies/Boss.luau"));
    // An outside editor preferred: the other way is the built-in one.
    bed.codeOutside = true;
    bed.view->ShowMenuFor(1);
    REQUIRE(ItemNamed(*bed.view->OpenMenu(), u8"Open in Built-in Editor") != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Open in Built-in Editor")->HandleActivate());
    REQUIRE(bed.codeOpened.Size() == 2u);
    CHECK(bed.codeOpened[1] == Format(u8"{} builtIn", PathJoin(bed.project->Directory(), u8"Code/Enemies/Boss.luau")));
    // The empty area's menu is the folder's: Reveal shows it.
    bed.view->ShowMenuFor(-1);
    REQUIRE(bed.view->OpenMenu() != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"New Group...") == nullptr);
    REQUIRE(ItemNamed(*bed.view->OpenMenu(), u8"Reveal in File Manager") != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"Reveal in File Manager")->HandleActivate());
    REQUIRE(bed.pathsOpened.Size() == 2u);
    CHECK(bed.pathsOpened[1] == PathJoin(bed.project->Directory(), u8"Code/Enemies"));

    // A file new on disk shows in the folder shown; Enemies, opened, stays open in the tree.
    tree.SetIdExpanded(tree.GetItemIndex(TreeItemNamed(tree, u8"Enemies")).InternalId, true);
    WriteProjectFile(u8"Code/Enemies/Grunt.luau");
    const String found(u8"Code/Enemies/Grunt.luau");
    REQUIRE(code.Apply(Span<const String>{&found, 1}, {}));
    bed.view->Refresh();
    CHECK(bed.view->RowCount() == 3u);
    CHECK(tree.IsItemExpanded(TreeItemNamed(tree, u8"Enemies")));

    // The breadcrumb goes back up; a group leaves the code.
    bed.view->NavigateCode(u8"Code");
    CHECK(bed.view->RowCount() == 2u);
    bed.view->Navigate(*bed.top);
    CHECK_FALSE(bed.view->ShowsCode());
    CHECK(bed.view->ShowsTypeFilter());

    bed.code = nullptr;
    bed.view->Refresh();
    CHECK(TreeItemNamed(tree, u8"Code") < 0);
}

#ifdef HAS_PLUGIN_LUAU
// New Script on a code folder makes one there from its language's starter, by kind, its name asked
// first (refused when the file is there), then opens it. Plugins, which is no Code folder, offers none.
TEST_CASE("assets: New Script on a code folder writes the language's starter there and opens it")
{
    luau::RegisterLuauScriptBackend();
    luau::RegisterLuauScriptCook();
    Bed bed;
    WriteProjectFile(u8"Code/Enemies/Boss.luau");
    WriteProjectFile(u8"Plugins/Weather/Plugin.xml");
    editor::CodeTree code(bed.project->Directory(), DefaultAllocator());
    code.Load({});
    bed.code = &code;
    bed.view->Refresh();
    REQUIRE(bed.view->NavigateCode(u8"Code/Enemies"));
    bed.view->ShowMenuFor(-1);
    REQUIRE(bed.view->OpenMenu() != nullptr);
    auto* scripts = Cast<gui::MenuSubItem>(ItemNamed(*bed.view->OpenMenu(), u8"New Script"));
    REQUIRE(scripts != nullptr);
    REQUIRE(scripts->GetSubMenu() != nullptr);
    auto* luauItem = Cast<gui::MenuSubItem>(ItemNamed(*scripts->GetSubMenu(), u8"Luau"));
    REQUIRE(luauItem != nullptr);
    REQUIRE(luauItem->GetSubMenu() != nullptr);
    gui::MenuItem* entity = ItemNamed(*luauItem->GetSubMenu(), u8"Entity Behavior...");
    REQUIRE(entity != nullptr);
    CHECK(entity->HandleActivate());
    REQUIRE(bed.asked.Size() == 1u);
    const editor::app::NameRequest& request = bed.asked[0];
    CHECK(request.suggested == StringView(u8"Behavior"));
    CHECK_FALSE(request.refusal(u8"Boss").IsEmpty()); // Boss.luau is there
    CHECK_FALSE(request.refusal(u8"a/b").IsEmpty());
    CHECK(request.refusal(u8"Grunt").IsEmpty());
    request.accepted(u8"Grunt");
    const String file = PathJoin(bed.project->Directory(), u8"Code/Enemies/Grunt.luau");
    CHECK(FileExists(file.AsView()));
    REQUIRE(bed.codeOpened.Size() == 1u);
    CHECK(bed.codeOpened[0] == file);

    REQUIRE(bed.view->NavigateCode(u8"Plugins"));
    bed.view->ShowMenuFor(-1);
    REQUIRE(bed.view->OpenMenu() != nullptr);
    CHECK(ItemNamed(*bed.view->OpenMenu(), u8"New Script") == nullptr);
}
#endif

