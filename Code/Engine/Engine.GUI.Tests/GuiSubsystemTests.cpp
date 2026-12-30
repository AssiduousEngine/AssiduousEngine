// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine.GUI tests. They cover the resource provider, which answers asset guids (documents,
// sheets, vector images, textures) and follows re-cooks; the subsystem's screen tier (the screen
// stack under the overlay layer) and scene tier (a root per scene); the game's sheets, applied in
// order over the theme and restyled when one is cooked again; pushing a document by its guid;
// drawing both tiers into the engine's overlay passes (on the Null device, with the shaders from
// the data mount); and the domain.
#include <doctest/doctest.h>
#include "Core/Prelude.h"

import foundation.core;
import foundation.vfs;
import foundation.runtime;
import foundation.run;
import foundation.scene;
import engine.scene;
import engine.render; // sprites and cameras (the textures, the panels' ray)
import foundation.content;
import foundation.resource;
import foundation.rhi;
import foundation.rhi.null;
import foundation.image;
import foundation.vg.resource;
import foundation.vg.svg;
import foundation.fonts;          // IFontService
import foundation.fonts.resource; // Font products (the project's fonts)
import foundation.texture.resource;
import foundation.sprites;          // SpriteFrame, SpriteClip
import foundation.sprites.resource; // SpriteAtlasSource, the atlases an image cuts frames from
import foundation.render.api;
import foundation.render;
import foundation.shell;
import foundation.input;
import engine.input;
import engine.domain;
import foundation.script.facades; // the behaviour prelude's names
import foundation.gui;
import foundation.gui.gamekit;
import foundation.gui.resources;
import engine.gui;

using namespace foundation::core;
namespace scene = foundation::scene;
namespace runtime = foundation::runtime;
namespace rhi = foundation::rhi;
using namespace foundation::gui;
using engine::gui::GuiResourceProvider;
using engine::gui::GuiSubsystem;

namespace
{
    // The data mount the subsystem reads its shaders through.
    foundation::vfs::IFileSystem& DataFs()
    {
        static foundation::vfs::NativeFileSystem fs(foundation::vfs::FindDataRoot(), DefaultAllocator());
        return fs;
    }

    // A data mount with nothing in it, as an exported player's holding only the shader pack.
    foundation::vfs::IFileSystem& EmptyDataFs()
    {
        static foundation::vfs::NativeFileSystem fs(u8"gui_tests_empty_data", DefaultAllocator());
        return fs;
    }

    Node* FindById(Node& node, StringView id)
    {
        if (const UIWidget* widget = Cast<UIWidget>(&node); widget != nullptr && widget->GetId() == id)
            return &node;
        for (usize i = 0; i < node.ChildCount(); ++i)
            if (Node* found = FindById(*node.GetChildAt(i), id))
                return found;
        return nullptr;
    }

    String Braced(const Guid& id)
    {
        String braced(u8"{");
        braced.Append(Format(u8"{}", id).AsView());
        braced.Append(StringView(u8"}"));
        return braced;
    }

    // A content database of cooked GUI assets in a scratch folder, and a resource manager over it
    // with their factories.
    struct Project
    {
        rhi::null::NullDevice device{DefaultAllocator()};
        String folder;
        UniquePtr<foundation::vfs::NativeFileSystem> mount;
        UniquePtr<foundation::content::ContentDatabase> db;
        GuiDocumentFactory documents{DefaultAllocator()};
        GuiStyleSheetFactory sheets{DefaultAllocator()};
        foundation::vg::VectorImageFactory vectors{DefaultAllocator()};
        foundation::fonts::FontFactory fonts{DefaultAllocator()};
        UniquePtr<foundation::texture::TextureFactory> textures;
        foundation::sprites::SpriteAtlasFactory atlases{DefaultAllocator()};
        UniquePtr<foundation::resource::ResourceManager> resources;

        explicit Project(StringView name) : folder(name)
        {
            RegisterGuiResource();
            foundation::vg::RegisterVGResource();
            foundation::texture::RegisterTextureResource();
            foundation::fonts::RegisterFontResource();
            foundation::sprites::RegisterSpriteResources();
            Clean();
            mount = MakeUnique<foundation::vfs::NativeFileSystem>(DefaultAllocator(), folder.AsView(), DefaultAllocator());
            db = MakeUnique<foundation::content::ContentDatabase>(DefaultAllocator(), DefaultAllocator(), *mount, BinarySerializerFactory(), u8".rasset");
            textures = MakeUnique<foundation::texture::TextureFactory>(DefaultAllocator(), DefaultAllocator(), device);
            resources = MakeUnique<foundation::resource::ResourceManager>(DefaultAllocator(), DefaultAllocator(), *db);
            resources->AddFactory(&documents);
            resources->AddFactory(&sheets);
            resources->AddFactory(&vectors);
            resources->AddFactory(textures.Get());
            resources->AddFactory(&fonts);
            resources->AddFactory(&atlases);
        }
        ~Project()
        {
            resources.Reset();
            textures.Reset();
            db.Reset();
            mount.Reset();
            Clean();
        }
        void Clean()
        {
            const StringView files[] = {u8"menu", u8"base", u8"game", u8"icon", u8"map", u8"brand", u8"walker"};
            for (const StringView file : files)
                FileDelete(PathJoin(folder.AsView(), Format(u8"{}.rasset", file).AsView()).AsView());
            RemoveDirectory(folder.AsView());
        }
        Guid Document(StringView name, StringView markup)
        {
            auto* instance = db->RootGroup()->CreateInstance(name, GuiDocumentSource::StaticType());
            GuiDocumentSource source;
            source.markup = String(markup);
            REQUIRE(instance->WriteObject(source).IsOk());
            return instance->Id();
        }
        Guid Sheet(StringView name, StringView css)
        {
            auto* instance = db->RootGroup()->CreateInstance(name, GuiStyleSheetSource::StaticType());
            RewriteSheet(instance->Id(), css);
            return instance->Id();
        }
        // Cooks the sheet again with `css` and reloads it, as the editor's re-cook does.
        void RewriteSheet(const Guid& id, StringView css)
        {
            GuiStyleSheetSource source;
            source.css = String(css);
            REQUIRE(db->GetInstance(id)->WriteObject(source).IsOk());
            (void)resources->Reload(id);
        }
        // A font asset of family `family`: one 24 pixel coverage bake of an 'A' over a 2x2 atlas,
        // enough to be bound and chosen.
        Guid Font(StringView name, StringView family)
        {
            auto* instance = db->RootGroup()->CreateInstance(name, foundation::fonts::FontResource::StaticType());
            foundation::fonts::FontResource record;
            record.family = String(family);
            record.pixels = foundation::fonts::FontResourcePixels::Coverage;
            foundation::fonts::FontResourceEntry entry;
            entry.pixelHeight = 24.0f;
            entry.ascent = 19.2f;
            entry.descent = -4.8f;
            entry.lineGap = 1.0f;
            entry.scale = 1.0f;
            foundation::fonts::FontResourceGlyph glyph;
            glyph.codepoint = 'A';
            glyph.info.codepoint = 'A';
            glyph.info.glyphIndex = 1;
            glyph.info.advanceWidth = 12.0f;
            glyph.info.hasBitmap = true;
            entry.glyphs.PushBack(glyph);
            foundation::fonts::FontResourceRegion region;
            region.glyph = 1;
            region.region = foundation::fonts::AtlasRegion(0, 0, 2, 2, 0.0f, -entry.ascent, 12.0f);
            entry.regions.PushBack(region);
            entry.atlasWidth = 2;
            entry.atlasHeight = 2;
            entry.whitePixelU = 0.25f;
            entry.whitePixelV = 0.25f;
            entry.pixelBytes = 4u;
            record.entries.PushBack(Move(entry));
            REQUIRE(instance->WriteObject(record).IsOk());
            const u8 pixels[4] = {0x40, 0x80, 0xC0, 0xFF};
            REQUIRE(instance->WriteData(u8"data", Span<const byte>(reinterpret_cast<const byte*>(pixels), sizeof(pixels))).IsOk());
            return instance->Id();
        }
        Guid Vector(StringView name, StringView svg)
        {
            auto* instance = db->RootGroup()->CreateInstance(name, foundation::vg::VectorImageSource::StaticType());
            foundation::vg::VectorImageSource source;
            source.svg = String(svg);
            REQUIRE(instance->WriteObject(source).IsOk());
            return instance->Id();
        }
        // A sprite atlas on `texture`: frames a and b side by side, a trimmed one (10 by 20 cut
        // from a 32 by 32 frame, centred), a rotated one, and clips walk (a, b) and turned (a and
        // the rotated frame).
        Guid Atlas(StringView name, const Guid& texture)
        {
            auto* instance = db->RootGroup()->CreateInstance(name, foundation::sprites::SpriteAtlasSource::StaticType());
            foundation::sprites::SpriteAtlasSource source;
            source.texture.SetId(texture);
            const auto frame = [&](StringView frameName, i32 x, i32 w, i32 h)
            {
                foundation::sprites::SpriteFrame f;
                f.name = String(frameName);
                f.x = x;
                f.width = w;
                f.height = h;
                f.sourceWidth = w;
                f.sourceHeight = h;
                source.frames.PushBack(f);
                return &source.frames.Back();
            };
            frame(u8"a", 0, 16, 16);
            frame(u8"b", 16, 16, 16);
            foundation::sprites::SpriteFrame* trimmed = frame(u8"trim", 32, 10, 20);
            trimmed->sourceWidth = 32;
            trimmed->sourceHeight = 32;
            frame(u8"turned", 48, 16, 16)->rotated = true;
            foundation::sprites::SpriteClip walk;
            walk.name = String(u8"walk");
            walk.frames.PushBack(String(u8"a"));
            walk.frames.PushBack(String(u8"b"));
            walk.secondsPerFrame = 0.2f;
            walk.loop = false;
            source.clips.PushBack(walk);
            foundation::sprites::SpriteClip turned;
            turned.name = String(u8"turned");
            turned.frames.PushBack(String(u8"a"));
            turned.frames.PushBack(String(u8"turned"));
            source.clips.PushBack(turned);
            REQUIRE(instance->WriteObject(source).IsOk());
            return instance->Id();
        }
        Guid Texture(StringView name, u32 width, u32 height)
        {
            auto* instance = db->RootGroup()->CreateInstance(name, foundation::texture::RenderTextureResource::StaticType());
            foundation::texture::RenderTextureResource record;
            record.width = width;
            record.height = height;
            REQUIRE(instance->WriteObject(record).IsOk());
            return instance->Id();
        }
    };

    // A mouse the test moves and presses. A press or release shows as an edge for one frame.
    struct FakeMouse final : foundation::shell::IMouse
    {
        f32 x = -100.0f;
        f32 y = -100.0f;
        bool down = false;
        bool wasDown = false;
        [[nodiscard]] f32 X() const override { return x; }
        [[nodiscard]] f32 Y() const override { return y; }
        [[nodiscard]] f32 GlobalX() const override { return x; }
        [[nodiscard]] f32 GlobalY() const override { return y; }
        [[nodiscard]] f32 DeltaX() const override { return 0.0f; }
        [[nodiscard]] f32 DeltaY() const override { return 0.0f; }
        [[nodiscard]] f32 ScrollX() const override { return 0.0f; }
        [[nodiscard]] f32 ScrollY() const override { return 0.0f; }
        [[nodiscard]] bool IsButtonDown(foundation::shell::MouseButton b) const override
        {
            return b == foundation::shell::MouseButton::Left && down;
        }
        [[nodiscard]] bool IsButtonPressed(foundation::shell::MouseButton b) const override
        {
            return b == foundation::shell::MouseButton::Left && down && !wasDown;
        }
        [[nodiscard]] bool IsButtonReleased(foundation::shell::MouseButton b) const override
        {
            return b == foundation::shell::MouseButton::Left && !down && wasDown;
        }
        // The frame's steps: those the test wrote out (a slow frame's), else a move to the place
        // and the edge there.
        Array<foundation::shell::MouseStep> written;
        [[nodiscard]] Span<const foundation::shell::MouseStep> Steps() const override
        {
            if (!written.IsEmpty())
                return Span<const foundation::shell::MouseStep>(written.Data(), written.Size());
            derived.Clear();
            derived.PushBack(foundation::shell::MouseStep{foundation::shell::MouseStepKind::Move, foundation::shell::MouseButton::Left, Float2{x, y}});
            if (down != wasDown)
                derived.PushBack(foundation::shell::MouseStep{down ? foundation::shell::MouseStepKind::Down : foundation::shell::MouseStepKind::Up,
                                                              foundation::shell::MouseButton::Left, Float2{x, y}});
            return Span<const foundation::shell::MouseStep>(derived.Data(), derived.Size());
        }
        mutable Array<foundation::shell::MouseStep> derived;
        [[nodiscard]] bool RelativeMode() const override { return false; }
        void SetRelativeMode(bool) override {}
        [[nodiscard]] bool CursorVisible() const override { return true; }
        void SetCursorVisible(bool) override {}
        void SetCursor(foundation::shell::CursorType) override {}
        void SetGlobalCapture(bool) override {}
    };

    // The engine's active input source, driven by the test: the mouse and this frame's events.
    // The test also puts fingers down (normalized over an 800 x 600 screen) and lifts them.
    struct FakeTouch final : foundation::shell::ITouch
    {
        Array<foundation::shell::TouchPoint> points;
        [[nodiscard]] i32 TouchCount() const override { return static_cast<i32>(points.Size()); }
        [[nodiscard]] bool GetTouchPoint(i32 index, foundation::shell::TouchPoint& out) const override
        {
            if (index < 0 || static_cast<usize>(index) >= points.Size())
                return false;
            out = points[static_cast<usize>(index)];
            return true;
        }
        [[nodiscard]] bool HasTouch() const override { return !points.IsEmpty(); }
        void Put(u64 id, f32 x, f32 y)
        {
            points.Clear();
            points.PushBack(foundation::shell::TouchPoint{id, x / 800.0f, y / 600.0f, 1.0f, x, y});
        }
    };

    struct FakeDevices final : foundation::input::IInputSourceProvider
    {
        FakeMouse mouse;
        FakeTouch touch;
        bool touchPresent = false; // a touch screen; when false, the devices are a desktop's
        [[nodiscard]] foundation::shell::ITouch* Touch() override { return touchPresent ? &touch : nullptr; }
        Array<foundation::shell::InputEvent> events;
        [[nodiscard]] foundation::shell::IKeyboard* Keyboard() override { return nullptr; }
        [[nodiscard]] foundation::shell::IMouse* Mouse() override { return &mouse; }
        [[nodiscard]] i32 GamepadCount() const override { return 0; }
        [[nodiscard]] foundation::shell::IGamepad* Gamepad(i32) override { return nullptr; }
        [[nodiscard]] Span<const foundation::shell::InputEvent> Events() override { return {events.Data(), events.Size()}; }
        [[nodiscard]] Float2 PointerArea() const override { return Float2{0.0f, 0.0f}; }
        void Key(foundation::shell::KeyCode key)
        {
            foundation::shell::InputEvent down;
            down.kind = foundation::shell::InputEventKind::KeyDown;
            down.key = key;
            events.PushBack(down);
            foundation::shell::InputEvent up = down;
            up.kind = foundation::shell::InputEventKind::KeyUp;
            events.PushBack(up);
        }
    };

    // A subsystem that runs earlier in the same lane than the GUI and claims the pointer when told
    // to.
    class ClaimingSubsystem final : public runtime::Subsystem
    {
    public:
        explicit ClaimingSubsystem(engine::input::InputSubsystem& input) noexcept : m_input(input) {}
        [[nodiscard]] i32 UpdateOrder() const noexcept override { return -650; }
        void BeginFrame(f32) override
        {
            if (Claims)
                m_input.Runtime().SetConsumptionMask({true, false});
        }
        bool Claims = false;

    private:
        engine::input::InputSubsystem& m_input;
    };

    // A started context with the scene subsystem, the GUI subsystem, and the input subsystem on
    // fake devices.
    struct TestRun final : foundation::run::RunBase
    {
        TestRun() : RunBase(DefaultAllocator(), u8"test") {}
    };

    struct Engine
    {
        foundation::run::RunRegistry runs{DefaultAllocator()}; // the host's runs (outlives the subsystems)
        runtime::SubsystemManager context{DefaultAllocator()};
        scene::SceneManager scenes{DefaultAllocator()};
        FakeDevices devices;
        engine::input::InputSubsystem* input = nullptr;
        ClaimingSubsystem* claiming = nullptr;
        GuiSubsystem* gui = nullptr;

        explicit Engine(foundation::vfs::IFileSystem& data = DataFs())
        {
            auto* sceneSubsystem = context.AddSubsystem<engine::scene::SceneSubsystem>();
            sceneSubsystem->RegisterManager(&scenes);
            {
                const scene::SceneModule guiModule{u8"gui", &engine::gui::AddGuiSceneManagers, nullptr};
                const scene::SceneModule* modules[] = {&guiModule};
                sceneSubsystem->SetComposition(scene::SceneComposition::Build(modules));
            }
            input = context.AddSubsystem<engine::input::InputSubsystem>(nullptr);
            claiming = context.AddSubsystem<ClaimingSubsystem>(*input);
            gui = context.AddSubsystem<GuiSubsystem>(DefaultAllocator(), data);
            context.SetRunManager(&runs);
            context.Startup();
            input->SetSourceProvider(&devices);
        }
        ~Engine()
        {
            input->SetSourceProvider(nullptr);
            context.Shutdown();
        }
        // Runs a frame as the application does: the end of the last frame (EndFrame), then this
        // frame's BeginFrame lane, where the GUI pumps input. The test reads the results before this
        // frame ends.
        void Frame()
        {
            context.EndFrame();
            context.BeginFrame(1.0f / 60.0f);
            devices.events.Clear();
            devices.mouse.written.Clear();
            devices.mouse.wasDown = devices.mouse.down;
        }
        [[nodiscard]] bool PointerClaimed() const { return input->Runtime().GetConsumptionMask().pointer; }
    };

    RefPtr<Button> MakeButton(StringView id, Float2 at)
    {
        RefPtr<Button> button = MakeRef<Button>(DefaultAllocator());
        button->SetId(id);
        button->SetPosition(at);
        button->SetSize(Float2{100.0f, 40.0f});
        return button;
    }
}

TEST_CASE("engine.gui: the provider answers documents, sheets, vector images and textures by guid, and only as what they are")
{
    Project project(u8"scratch_engine_gui_provider");
    const Guid menu = project.Document(u8"menu", u8"<Panel id=\"menu\"/>");
    const Guid sheet = project.Sheet(u8"game", u8"#menu { width: 10px; }");
    const Guid icon = project.Vector(u8"icon", u8"<svg width='8' height='8'><rect width='8' height='8'/></svg>");
    const Guid map = project.Texture(u8"map", 128, 64);

    GuiResourceProvider provider(DefaultAllocator());
    String text;
    CHECK_FALSE(provider.LoadText(Braced(menu).AsView(), text)); // no resource manager yet
    provider.SetResourceManager(project.resources.Get());
    Array<const foundation::image::ImageData*> told;
    provider.SetTextureSink([&](const foundation::image::ImageData* key, rhi::TextureViewHandle view) { told.PushBack(view.IsValid() ? key : nullptr); });

    REQUIRE(provider.LoadText(Braced(menu).AsView(), text));
    CHECK(text.AsView() == StringView(u8"<Panel id=\"menu\"/>"));
    REQUIRE(provider.LoadText(Format(u8"{}", sheet).AsView(), text)); // the bare guid too
    CHECK(text.AsView() == StringView(u8"#menu { width: 10px; }"));
    CHECK_FALSE(provider.LoadText(u8"menu.xml", text)); // a path is not a guid
    CHECK_FALSE(provider.LoadText(Braced(icon).AsView(), text)); // a vector image is not text

    const foundation::vg::svg::SVGDocument* picture = provider.LoadSvg(Braced(icon).AsView());
    REQUIRE(picture != nullptr);
    CHECK(provider.LoadSvg(Braced(icon).AsView()) == picture); // parsed once
    CHECK(provider.LoadSvg(Braced(sheet).AsView()) == nullptr);

    const foundation::image::ImageData* image = provider.LoadImage(Braced(map).AsView());
    REQUIRE(image != nullptr);
    CHECK(image->Width() == 128u);
    CHECK(image->Height() == 64u);
    CHECK(provider.LoadImage(Braced(map).AsView()) == image); // one key per texture
    REQUIRE(told.Size() == 1u);
    CHECK(told[0] == image); // the renderers are told about the key
    CHECK(provider.LoadImage(Braced(menu).AsView()) == nullptr);

    // Another project: what was bound is released, and the renderers let the key go.
    provider.SetResourceManager(nullptr);
    REQUIRE(told.Size() == 2u);
    CHECK(told[1] == nullptr);
    CHECK_FALSE(provider.LoadText(Braced(menu).AsView(), text));
    CHECK(provider.LoadImage(Braced(map).AsView()) == nullptr);
}

TEST_CASE("engine.gui: the provider cuts a sprite atlas's frames and clips from its sheet's texture")
{
    Project project(u8"scratch_engine_gui_atlas");
    const Guid map = project.Texture(u8"map", 128, 64);
    const Guid walker = project.Atlas(u8"walker", map);
    GuiResourceProvider provider(DefaultAllocator());
    provider.SetResourceManager(project.resources.Get());
    const String atlas = Braced(walker);

    SpriteImage sprite;
    REQUIRE(provider.LoadSprite(atlas.AsView(), u8"b", sprite));
    CHECK(sprite.Sheet == provider.LoadImage(Braced(map).AsView())); // the sheet's own key
    CHECK(sprite.Region.x == doctest::Approx(16.0f));
    CHECK(sprite.Region.width == doctest::Approx(16.0f));
    CHECK(sprite.FrameSize.x == doctest::Approx(0.0f)); // untrimmed

    REQUIRE(provider.LoadSprite(atlas.AsView(), u8"trim", sprite));
    CHECK(sprite.FrameSize.x == doctest::Approx(32.0f));
    CHECK(sprite.FrameOffset.x == doctest::Approx(11.0f));
    CHECK(sprite.FrameOffset.y == doctest::Approx(6.0f));
    CHECK(sprite.Size().y == doctest::Approx(32.0f));

    CHECK_FALSE(provider.LoadSprite(atlas.AsView(), u8"turned", sprite)); // rotated: not drawn
    CHECK_FALSE(provider.LoadSprite(atlas.AsView(), u8"nobody", sprite));
    CHECK_FALSE(provider.LoadSprite(Braced(map).AsView(), u8"a", sprite)); // a texture is no atlas
    CHECK(provider.LoadImage(atlas.AsView()) == nullptr);                  // nor an atlas a texture

    // Through a source, as an Image asks.
    REQUIRE(provider.Picture(Format(u8"{}#a", atlas).AsView(), sprite));
    CHECK(sprite.Region.x == doctest::Approx(0.0f));

    SpriteClipImage clip;
    REQUIRE(provider.LoadSpriteClip(atlas.AsView(), u8"walk", clip));
    REQUIRE(clip.Frames.Size() == 2u);
    CHECK(clip.Frames[1].Region.x == doctest::Approx(16.0f));
    CHECK(clip.SecondsPerFrame == doctest::Approx(0.2f));
    CHECK_FALSE(clip.Loop);
    SpriteClipImage turned;
    CHECK_FALSE(provider.LoadSpriteClip(atlas.AsView(), u8"turned", turned)); // a frame it cannot draw
}

TEST_CASE("engine.gui: a sheet cooked again is seen at the next poll, once")
{
    Project project(u8"scratch_engine_gui_poll");
    const Guid sheet = project.Sheet(u8"game", u8"#a { width: 1px; }");
    GuiResourceProvider provider(DefaultAllocator());
    provider.SetResourceManager(project.resources.Get());
    String text;
    REQUIRE(provider.LoadText(Braced(sheet).AsView(), text));
    CHECK_FALSE(provider.Poll());
    project.RewriteSheet(sheet, u8"#a { width: 2px; }");
    CHECK(provider.Poll());
    REQUIRE(provider.LoadText(Braced(sheet).AsView(), text));
    CHECK(text.AsView() == StringView(u8"#a { width: 2px; }"));
    CHECK_FALSE(provider.Poll());
}

TEST_CASE("engine.gui: the screen tier holds the touch guide under the screen stack under the overlay layer, and each scene a root of its own")
{
    Engine engine;
    SceneRoot* screen = engine.gui->ScreenRoot();
    REQUIRE(screen != nullptr);
    REQUIRE(screen->ChildCount() == 3u);
    CHECK(screen->GetChildAt(0) == engine.gui->TouchGuide());
    CHECK(screen->GetChildAt(1) == engine.gui->Screens());
    CHECK(screen->GetChildAt(2) == engine.gui->OverlayLayer());
    CHECK(engine.gui->Context().GetResourceProvider() == &engine.gui->Resources());
    CHECK(engine.gui->Fonts() != nullptr);

    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    REQUIRE(root != nullptr);
    CHECK(root != screen);
    engine.scenes.DestroyScene(level);
    CHECK(engine.gui->SceneRootFor(*level) == nullptr);
    CHECK(engine.gui->ScreenRoot() == screen); // the screen tier outlives a scene
}

TEST_CASE("engine.gui: the game's sheets apply in order over the theme, restyle when one is cooked again, and a document pushes by its guid")
{
    Project project(u8"scratch_engine_gui_sheets");
    const Guid base = project.Sheet(u8"base", u8"#box { width: 120px; height: 10px; }");
    const Guid game = project.Sheet(u8"game", u8"#box { width: 200px; }");
    const Guid menu = project.Document(u8"menu", u8"<Screen><Panel id=\"box\"/></Screen>");
    Engine engine;
    engine.gui->SetResourceManager(project.resources.Get());
    const Guid sheets[] = {base, game};
    engine.gui->SetStyleSheets(Span<const Guid>(sheets, 2));
    CHECK(engine.gui->StyleSheets().Size() == 2u);

    Screen* pushed = engine.gui->Screens()->PushDocument(Braced(menu).AsView());
    REQUIRE(pushed != nullptr);
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    engine.Frame();
    Node* box = FindById(*engine.gui->ScreenRoot(), u8"box");
    REQUIRE(box != nullptr);
    CHECK(box->GetSize().x == doctest::Approx(200.0f)); // the game's sheet wins over the shared one
    CHECK(box->GetSize().y == doctest::Approx(10.0f));  // the shared sheet supplies what the game's leaves unset

    const u64 generation = engine.gui->SheetGeneration();
    engine.Frame();
    CHECK(engine.gui->SheetGeneration() == generation); // nothing changed, so nothing is re-applied
    project.RewriteSheet(game, u8"#box { width: 150px; }");
    engine.Frame();
    CHECK(engine.gui->SheetGeneration() == generation + 1);
    CHECK(box->GetSize().x == doctest::Approx(150.0f));

    engine.gui->SetResourceManager(nullptr); // before the project goes
}

TEST_CASE("engine.gui: both tiers draw into the engine's overlay passes, their layers before the pass")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    REQUIRE(engine.gui->IsRenderReady());
    CHECK(engine.gui->Context().GetPictureBaker() != nullptr);

    // A faded group on a screen has its layer drawn before the screen's pass.
    RefPtr<Panel> group = MakeRef<Panel>(DefaultAllocator());
    group->SetSize(Float2{60.0f, 40.0f});
    NodeBox look;
    look.BackgroundColor = Color{1.0f, 0.0f, 0.0f, 1.0f};
    group->SetBox(Move(look));
    group->SetAlpha(0.5f);
    RefPtr<Panel> inner = MakeRef<Panel>(DefaultAllocator());
    inner->SetSize(Float2{20.0f, 20.0f});
    NodeBox innerLook;
    innerLook.BackgroundColor = Color{0.0f, 0.0f, 1.0f, 1.0f};
    inner->SetBox(Move(innerLook));
    group->AddChild(inner.Get());
    REQUIRE(engine.gui->Screens()->Push(*group) != nullptr);
    engine.Frame();

    foundation::render::ScreenOverlayView view;
    view.width = 320;
    view.height = 180;
    view.targetFormat = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::null::NullCommandEncoder encoder;
    engine.gui->PrepareOverlay(encoder, view);
    const u64 layerPasses = encoder.counters->Snapshot().renderPasses;
    CHECK(layerPasses == 1u); // the faded group's layer, before the overlay pass opens
    CHECK(engine.gui->ScreenRoot()->GetViewportSize().x == doctest::Approx(320.0f));
    rhi::RenderPassEncoder* pass = encoder.BeginRenderPass(rhi::RenderPassDesc{});
    REQUIRE(pass != nullptr);
    const u64 drawsBefore = encoder.counters->Snapshot().draws;
    engine.gui->Render(*pass, view);
    CHECK(encoder.counters->Snapshot().draws > drawsBefore);
    CHECK(encoder.counters->Snapshot().renderPasses == layerPasses + 1); // Render opened none
    // For an unprepared view (another view), the tier is still drawn in the pass.
    const u64 drawsUnprepared = encoder.counters->Snapshot().draws;
    engine.gui->Render(*pass, view);
    CHECK(encoder.counters->Snapshot().draws > drawsUnprepared);

    // The scene tier: the view's scene root, laid out at its viewport.
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    REQUIRE(root != nullptr);
    RefPtr<Panel> badge = MakeRef<Panel>(DefaultAllocator());
    badge->SetSize(Float2{30.0f, 30.0f});
    NodeBox badgeLook;
    badgeLook.BackgroundColor = Color{0.0f, 1.0f, 0.0f, 1.0f};
    badge->SetBox(Move(badgeLook));
    {
        // A canvas holds the button, because a scene's GUI draws only while it shows something.
        auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
        const scene::EntityHandle hudEntity = level->CreateEntity(u8"hud");
        RefPtr<GuiDocument> document = MakeRef<GuiDocument>(DefaultAllocator());
        document->markup = String(u8"<Panel/>");
        canvases->Add(hudEntity).document = document;
        engine.Frame();
        REQUIRE(canvases->Get(hudEntity)->root);
        canvases->Get(hudEntity)->root->AddChild(badge.Get());
    }
    foundation::render::SceneOverlayView sceneView;
    sceneView.sceneKey = level->Key();
    sceneView.viewportX = 160;
    sceneView.viewportWidth = 160;
    sceneView.viewportHeight = 180;
    sceneView.targetWidth = 320;
    sceneView.targetHeight = 180;
    sceneView.targetFormat = rhi::TextureFormat::RGBA8Unorm;
    const u64 drawsScene = encoder.counters->Snapshot().draws;
    engine.gui->Render(*pass, sceneView);
    CHECK(encoder.counters->Snapshot().draws > drawsScene);
    CHECK(root->GetViewportSize().x == doctest::Approx(160.0f));
    // A view of no scene of the GUI's draws nothing of this one.
    sceneView.sceneKey = {};
    const u64 drawsOther = encoder.counters->Snapshot().draws;
    engine.gui->Render(*pass, sceneView);
    CHECK(encoder.counters->Snapshot().draws == drawsOther);
    pass->End();

    // A faded group in the scene's GUI: the prepare step draws its layer before the view's pass,
    // as the screen's does, and the pass then only composites it.
    badge->SetAlpha(0.5f);
    RefPtr<Panel> mark = MakeRef<Panel>(DefaultAllocator());
    mark->SetSize(Float2{10.0f, 10.0f});
    NodeBox markLook;
    markLook.BackgroundColor = Color{1.0f, 1.0f, 1.0f, 1.0f};
    mark->SetBox(Move(markLook));
    badge->AddChild(mark.Get());
    sceneView.sceneKey = level->Key();
    rhi::null::NullCommandEncoder sceneEncoder;
    engine.gui->PrepareOverlay(sceneEncoder, sceneView);
    CHECK(sceneEncoder.counters->Snapshot().renderPasses == 1u); // the group's layer
    // Changed after the prepare step: the prepared draw lays nothing out, so the mark stays
    // waiting for layout; a draw that recorded in place instead would lay it out.
    mark->SetSize(Float2{12.0f, 12.0f});
    REQUIRE(mark->IsLayoutDirty());
    rhi::RenderPassEncoder* scenePass = sceneEncoder.BeginRenderPass(rhi::RenderPassDesc{});
    REQUIRE(scenePass != nullptr);
    const u64 drawsPrepared = sceneEncoder.counters->Snapshot().draws;
    engine.gui->Render(*scenePass, sceneView);
    CHECK(sceneEncoder.counters->Snapshot().draws > drawsPrepared);
    CHECK(sceneEncoder.counters->Snapshot().renderPasses == 2u); // Render opened none
    CHECK(mark->IsLayoutDirty()); // drawn from what was prepared
    // Drawn once, what was prepared is gone: the view drawn again records in place.
    const u64 drawsAgain = sceneEncoder.counters->Snapshot().draws;
    engine.gui->Render(*scenePass, sceneView);
    CHECK(sceneEncoder.counters->Snapshot().draws > drawsAgain);
    CHECK_FALSE(mark->IsLayoutDirty()); // laid out where it records
    scenePass->End();
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: the domain brings the documents' and sheets' resource module")
{
    const engine::DomainModule& domain = engine::gui::GuiDomain();
    CHECK(domain.id == StringView(u8"gui"));
    bool documents = false;
    // Compare by id, as the composition tells modules apart. In a shared build the test and
    // Engine.GUI each have their own copy of the module's record, at different addresses.
    for (const foundation::resource::ResourceModule* module : domain.resources)
        documents = documents || module->id == kGuiResourceModule.id;
    CHECK(documents);
    CHECK(domain.HasScene()); // its components
}

TEST_CASE("engine.gui: input goes to the root whose GUI is under the pointer, a click lands, and the action layer hears what the GUI took")
{
    Engine engine;
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    SceneRoot* hud = engine.gui->SceneRootFor(*level);
    REQUIRE(hud != nullptr);
    hud->SetViewportSize(Float2{800.0f, 600.0f});
    RefPtr<Button> button = MakeButton(u8"fire", Float2{20.0f, 20.0f});
    hud->AddChild(button.Get());
    i32 clicks = 0;
    (void)button->AddEventListener(EventType::MouseClick, [&](const Event&) { ++clicks; });
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    engine.Frame();

    // Over the button, the scene's root takes the input and the GUI claims the pointer.
    engine.devices.mouse.x = 50.0f;
    engine.devices.mouse.y = 30.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);
    CHECK(engine.gui->PointerOverGui());
    CHECK(engine.PointerClaimed());
    engine.devices.mouse.down = true;
    engine.Frame();
    engine.devices.mouse.down = false;
    engine.Frame();
    CHECK(clicks == 1);

    // Over empty space, the pointer stays with the game, and the frame's end clears the claim.
    engine.devices.mouse.x = 500.0f;
    engine.Frame();
    CHECK_FALSE(engine.gui->PointerOverGui());
    CHECK_FALSE(engine.PointerClaimed());
    engine.devices.mouse.x = 50.0f;
    engine.Frame();
    CHECK(engine.PointerClaimed());
    engine.context.EndFrame();
    CHECK_FALSE(engine.PointerClaimed());

    // A claim made earlier in the lane stands even though the GUI takes nothing.
    engine.claiming->Claims = true;
    engine.devices.mouse.x = 500.0f;
    engine.Frame();
    CHECK_FALSE(engine.gui->PointerOverGui());
    CHECK(engine.PointerClaimed());
    engine.claiming->Claims = false;
    engine.context.EndFrame();

    // A press stays with the root it began in until it is let go.
    engine.devices.mouse.x = 50.0f;
    engine.devices.mouse.down = true;
    engine.Frame();
    RefPtr<Button> menu = MakeButton(u8"menu", Float2{400.0f, 20.0f});
    RefPtr<UIWidget> screen = MakeRef<UIWidget>(DefaultAllocator());
    screen->AddChild(menu.Get());
    REQUIRE(engine.gui->Screens()->Push(*screen) != nullptr);
    engine.devices.mouse.x = 450.0f; // now over the screen's button, still held
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);
    CHECK(engine.PointerClaimed()); // it began over the GUI
    engine.devices.mouse.down = false;
    engine.Frame();
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == engine.gui->ScreenRoot());
    engine.scenes.DestroyScene(level);
    CHECK(engine.gui->ActiveInputRoot() != hud);
}

TEST_CASE("engine.gui: with no GUI under the pointer the keys go to the screens a game pushed, and Back pops one")
{
    Engine engine;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    RefPtr<UIWidget> title = MakeRef<UIWidget>(DefaultAllocator());
    title->AddChild(MakeButton(u8"play", Float2{20.0f, 20.0f}).Get());
    RefPtr<UIWidget> settings = MakeRef<UIWidget>(DefaultAllocator());
    settings->AddChild(MakeButton(u8"back", Float2{20.0f, 20.0f}).Get());
    REQUIRE(engine.gui->Screens()->Push(*title) != nullptr);
    REQUIRE(engine.gui->Screens()->Push(*settings) != nullptr);
    engine.Frame();
    engine.Frame();
    CHECK(engine.gui->Screens()->Count() == 2u);
    engine.devices.Key(foundation::shell::KeyCode::Escape);
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == engine.gui->ScreenRoot());
    CHECK(engine.gui->Screens()->Count() == 1u);
}

TEST_CASE("engine.gui: a back press nothing handles is unhandled; a screen that pops or a binding handles it")
{
    Engine engine;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    engine.Frame();
    CHECK_FALSE(engine.gui->BackUnhandled());

    // No screen, no binding: nothing handles it (a phone's platform takes it).
    engine.devices.Key(foundation::shell::KeyCode::Back);
    engine.Frame();
    CHECK(engine.gui->BackUnhandled());
    engine.Frame();
    CHECK_FALSE(engine.gui->BackUnhandled()); // only the frame it was pressed in

    // A screen over another backs out with it, as with Escape.
    RefPtr<UIWidget> title = MakeRef<UIWidget>(DefaultAllocator());
    title->AddChild(MakeButton(u8"play", Float2{20.0f, 20.0f}).Get());
    RefPtr<UIWidget> settings = MakeRef<UIWidget>(DefaultAllocator());
    settings->AddChild(MakeButton(u8"back", Float2{20.0f, 20.0f}).Get());
    REQUIRE(engine.gui->Screens()->Push(*title) != nullptr);
    REQUIRE(engine.gui->Screens()->Push(*settings) != nullptr);
    engine.Frame();
    engine.devices.Key(foundation::shell::KeyCode::Back);
    engine.Frame();
    CHECK(engine.gui->Screens()->Count() == 1u);
    CHECK_FALSE(engine.gui->BackUnhandled());
    (void)engine.gui->Screens()->Pop();
    engine.Frame();

    // An action the game binds to it handles it.
    foundation::input::InputMap map;
    foundation::input::ActionSet set;
    set.name = String(u8"Gameplay");
    foundation::input::Action pause;
    pause.name = String(u8"Pause");
    foundation::input::Binding back;
    back.source = foundation::input::BindingSource::Key;
    back.code = static_cast<u32>(foundation::shell::KeyCode::Back);
    pause.bindings.PushBack(back);
    set.actions.PushBack(Move(pause));
    map.sets.PushBack(Move(set));
    engine.input->Runtime().SetMap(map);
    engine.devices.Key(foundation::shell::KeyCode::Back);
    engine.Frame();
    CHECK_FALSE(engine.gui->BackUnhandled());
}

TEST_CASE("engine.gui: a button on a screen a game pushed takes the hover and the click; the empty overlay layer over it takes nothing")
{
    Engine engine;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    RefPtr<UIWidget> menu = MakeRef<UIWidget>(DefaultAllocator());
    RefPtr<Button> play = MakeButton(u8"play", Float2{20.0f, 20.0f});
    menu->AddChild(play.Get());
    i32 clicks = 0;
    (void)play->AddEventListener(EventType::MouseClick, [&](const Event&) { ++clicks; });
    REQUIRE(engine.gui->Screens()->Push(*menu) != nullptr);
    REQUIRE(engine.gui->OverlayLayer() != nullptr);
    CHECK(engine.gui->OverlayCount() == 0u);
    engine.Frame();

    engine.devices.mouse.x = 50.0f;
    engine.devices.mouse.y = 30.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == engine.gui->ScreenRoot());
    CHECK(engine.gui->ScreenRoot()->GetEventDispatcher()->NodeAt(Float2{50.0f, 30.0f}) == play.Get());
    CHECK(play->IsHovered());
    engine.devices.mouse.down = true;
    engine.Frame();
    engine.devices.mouse.down = false;
    engine.Frame();
    CHECK(clicks == 1);
}

TEST_CASE("engine.gui: a source bound to another scene never reaches this scene's GUI")
{
    Engine engine;
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    scene::Scene* other = engine.scenes.CreateScene(u8"other");
    SceneRoot* hud = engine.gui->SceneRootFor(*level);
    hud->SetViewportSize(Float2{800.0f, 600.0f});
    RefPtr<Button> button = MakeButton(u8"fire", Float2{20.0f, 20.0f});
    hud->AddChild(button.Get());
    engine.devices.mouse.x = 50.0f;
    engine.devices.mouse.y = 30.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);
    engine.input->SetSourceProvider(&engine.devices, other->Key()); // an editor Game tab on the other scene
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() != hud);
    CHECK_FALSE(engine.gui->PointerOverGui());
    engine.input->SetSourceProvider(&engine.devices, level->Key());
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);
    engine.scenes.DestroyScene(other);
    engine.scenes.DestroyScene(level);
}

namespace
{
    RefPtr<GuiDocument> MakeDocument(StringView markup)
    {
        RefPtr<GuiDocument> document = MakeRef<GuiDocument>(DefaultAllocator());
        document->markup = String(markup);
        return document;
    }
    // Styles the scene's GUI and lays it out at `size`, as a frame's draw does.
    void LayOut(GuiSubsystem& gui, SceneRoot& root, Float2 size)
    {
        root.SetViewportSize(size);
        gui.Styles().SetMediaContext(root.GetMediaContext());
        gui.Styles().ApplyTree(root);
        root.UpdateLayout();
    }
}

TEST_CASE("engine.gui: a canvas shows its document in its scene's GUI, ordered, shown and taking input as it says, rebuilt when its document changes, gone when despawned")
{
    Engine engine;
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
    REQUIRE(canvases != nullptr); // installed by the scene composition
    const scene::EntityHandle hud = level->CreateEntity(u8"hud");
    const scene::EntityHandle pause = level->CreateEntity(u8"pause");
    {
        engine::gui::GuiCanvasComponent& c = canvases->Add(pause);
        c.document = MakeDocument(u8"<Panel id=\"pause-menu\"/>");
        c.order = 5;
    }
    {
        engine::gui::GuiCanvasComponent& c = canvases->Add(hud);
        c.document = MakeDocument(u8"<Panel id=\"score\"/>");
        c.order = 1;
    }
    engine.Frame();
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    REQUIRE(root != nullptr);
    REQUIRE(root->ChildCount() == 3u); // the billboards' layer, then the canvases
    CHECK(Cast<UIWidget>(root->GetChildAt(0))->GetTag() == StringView(u8"billboards"));
    CHECK(FindById(*root->GetChildAt(1), u8"score") != nullptr); // order 1 under order 5
    CHECK(FindById(*root->GetChildAt(2), u8"pause-menu") != nullptr);
    CHECK(Cast<UIWidget>(root->GetChildAt(1))->GetTag() == StringView(u8"canvas"));

    // Reordered.
    canvases->Edit(hud)->order = 9;
    engine.Frame();
    CHECK(FindById(*root->GetChildAt(2), u8"score") != nullptr);

    // Hidden, then with its entity inactive, then not interactive.
    engine::gui::GuiCanvasComponent* c = canvases->Edit(hud);
    Node* tree = c->root.Get();
    REQUIRE(tree != nullptr);
    c->visible = false;
    engine.Frame();
    CHECK_FALSE(tree->IsDisplayed());
    c->visible = true;
    level->SetActive(hud, false);
    engine.Frame();
    CHECK_FALSE(tree->IsDisplayed());
    level->SetActive(hud, true);
    c->interactive = false;
    engine.Frame();
    CHECK(tree->IsDisplayed());
    CHECK(tree->IsTreeInert());

    // A new document product rebuilds the tree.
    c->document = MakeDocument(u8"<Panel id=\"lives\"/>");
    engine.Frame();
    CHECK(FindById(*root, u8"lives") != nullptr);
    CHECK(FindById(*root, u8"score") == nullptr);

    // Despawning the canvas removes its host.
    level->DestroyEntity(hud);
    engine.Frame();
    CHECK(root->ChildCount() == 2u);
    CHECK(FindById(*root, u8"lives") == nullptr);
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: a canvas scaled from a reference resolution fits the view, centred; at constant pixels it fills it")
{
    Engine engine;
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
    const scene::EntityHandle hud = level->CreateEntity(u8"hud");
    engine::gui::GuiCanvasComponent& added = canvases->Add(hud);
    added.document = MakeDocument(u8"<Panel id=\"frame\"/>");
    added.scalerMode = engine::gui::GuiScalerMode::ReferenceResolution;
    added.referenceResolution = Float2{400.0f, 300.0f};
    engine.Frame();
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    Node* tree = canvases->Get(hud)->root.Get();
    REQUIRE(tree != nullptr);

    LayOut(*engine.gui, *root, Float2{1000.0f, 600.0f});
    CHECK(tree->GetSize().x == doctest::Approx(400.0f)); // laid out at the reference resolution
    CHECK(tree->GetSize().y == doctest::Approx(300.0f));
    CHECK(tree->GetScale().x == doctest::Approx(2.0f));  // scaled to fit the height
    CHECK(tree->GetPosition().x == doctest::Approx(100.0f)); // centred across
    CHECK(tree->GetPosition().y == doctest::Approx(0.0f));

    canvases->Edit(hud)->scalerMode = engine::gui::GuiScalerMode::ConstantPixel;
    engine.Frame();
    LayOut(*engine.gui, *root, Float2{1000.0f, 600.0f});
    CHECK(tree->GetSize().x == doctest::Approx(1000.0f));
    CHECK(tree->GetScale().x == doctest::Approx(1.0f));
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: a canvas's own sheet styles its document alone, over the game's")
{
    Engine engine;
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
    const scene::EntityHandle styled = level->CreateEntity(u8"styled");
    const scene::EntityHandle plain = level->CreateEntity(u8"plain");
    RefPtr<GuiStyleSheet> sheet = MakeRef<GuiStyleSheet>(DefaultAllocator());
    sheet->css = String(u8".title { width: 77px; height: 5px; }");
    {
        engine::gui::GuiCanvasComponent& c = canvases->Add(styled);
        c.document = MakeDocument(u8"<Panel><Panel class=\"title\" id=\"a\"/></Panel>"); // the root is the canvas's area
        c.sheet = sheet;
    }
    canvases->Add(plain).document = MakeDocument(u8"<Panel><Panel class=\"title\" id=\"b\"/></Panel>");
    engine.Frame();
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    LayOut(*engine.gui, *root, Float2{800.0f, 600.0f});
    Node* a = FindById(*root, u8"a");
    Node* b = FindById(*root, u8"b");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->GetSize().x == doctest::Approx(77.0f));
    CHECK(b->GetSize().x != doctest::Approx(77.0f));
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: a canvas component round-trips through the scene format")
{
    engine::gui::RegisterGuiComponentReflection(); // versioned payloads read the type's data version
    engine::gui::GuiCanvasComponent a;
    a.document.SetId(Guid{1, 2});
    a.sheet.SetId(Guid{3, 4});
    a.order = 7;
    a.visible = false;
    a.interactive = false;
    a.scalerMode = engine::gui::GuiScalerMode::ReferenceResolution;
    a.referenceResolution = Float2{1280.0f, 800.0f};
    MemoryStream buffer;
    {
        BinarySerializer writer(buffer, SerializeMode::Write);
        BeginVersionedPayload(writer, TypeOf<engine::gui::GuiCanvasComponent>());
        Serialize(writer, a);
        EndVersionedPayload(writer);
    }
    (void)buffer.Seek(0, SeekOrigin::Begin);
    engine::gui::GuiCanvasComponent b;
    {
        BinarySerializer reader(buffer, SerializeMode::Read);
        BeginVersionedPayload(reader, TypeOf<engine::gui::GuiCanvasComponent>());
        Serialize(reader, b);
        EndVersionedPayload(reader);
    }
    CHECK(b.document.id == a.document.id);
    CHECK(b.sheet.id == a.sheet.id);
    CHECK(b.order == 7);
    CHECK_FALSE(b.visible);
    CHECK_FALSE(b.interactive);
    CHECK(b.scalerMode == engine::gui::GuiScalerMode::ReferenceResolution);
    CHECK(b.referenceResolution.x == doctest::Approx(1280.0f));
}

namespace
{
    // A projection that is easy to read in a test: clip = (x, y, z, z), so a point lands on screen
    // at (x / z, y / z) and is behind the camera when z <= 0.
    Float4x4 SimpleProjection()
    {
        Float4x4 m = Float4x4::Identity();
        m.m[2][3] = 1.0f;
        m.m[3][3] = 0.0f;
        return m;
    }
    Float4x4 At(Float3 position)
    {
        Float4x4 m = Float4x4::Identity();
        m.m[3][0] = position.x;
        m.m[3][1] = position.y;
        m.m[3][2] = position.z;
        return m;
    }
}

TEST_CASE("engine.gui: a billboard hangs from its entity's projected point, lifted by its offset, hidden behind the camera, scaled with distance")
{
    engine::gui::GuiBillboardComponent billboard;
    const Float4x4 projection = SimpleProjection();
    const Float2 viewport{200.0f, 100.0f};

    engine::gui::GuiBillboardPlacement placed = engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, 1.0f}), projection, Float3{}, viewport);
    REQUIRE(placed.Shown);
    CHECK(placed.Anchor.x == doctest::Approx(100.0f)); // the view's centre
    CHECK(placed.Anchor.y == doctest::Approx(50.0f));
    CHECK(placed.Scale == doctest::Approx(1.0f));

    billboard.offset = Float3{0.0f, 0.5f, 0.0f}; // lifted half the view's height at that distance
    placed = engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, 1.0f}), projection, Float3{}, viewport);
    CHECK(placed.Anchor.y == doctest::Approx(25.0f));

    // With Screen orientation the offset turns with the entity, so a half turn about z flips the
    // lift.
    billboard.orientation = engine::gui::GuiBillboardOrientation::Screen;
    Float4x4 turned = At(Float3{0.0f, 0.0f, 1.0f});
    turned.m[0][0] = -1.0f;
    turned.m[1][1] = -1.0f;
    placed = engine::gui::PlaceBillboard(billboard, turned, projection, Float3{}, viewport);
    CHECK(placed.Anchor.y == doctest::Approx(75.0f));

    CHECK_FALSE(engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, -1.0f}), projection, Float3{}, viewport).Shown);

    billboard.offset = Float3{};
    billboard.scaleMode = engine::gui::GuiBillboardScale::Distance;
    billboard.referenceDistance = 10.0f;
    CHECK(engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, 20.0f}), projection, Float3{}, viewport).Scale == doctest::Approx(0.5f));
    CHECK(engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, 1.0f}), projection, Float3{}, viewport).Scale == doctest::Approx(2.0f)); // at most maxScale
    CHECK(engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, 100.0f}), projection, Float3{}, viewport).Scale == doctest::Approx(0.3f)); // at least minScale
}

TEST_CASE("engine.gui: a billboard at a reference resolution keeps its share of the view at any resolution, as a canvas does")
{
    engine::gui::GuiBillboardComponent billboard;
    const Float4x4 projection = SimpleProjection();
    const Float4x4 entity = At(Float3{0.0f, 0.0f, 1.0f});

    // ConstantPixel, the default: the same pixels at any resolution.
    CHECK(engine::gui::PlaceBillboard(billboard, entity, projection, Float3{}, Float2{3840.0f, 2160.0f}).Scale == doctest::Approx(1.0f));

    billboard.scalerMode = engine::gui::GuiScalerMode::ReferenceResolution;
    billboard.referenceResolution = Float2{1920.0f, 1080.0f};
    CHECK(engine::gui::PlaceBillboard(billboard, entity, projection, Float3{}, Float2{1920.0f, 1080.0f}).Scale == doctest::Approx(1.0f));
    CHECK(engine::gui::PlaceBillboard(billboard, entity, projection, Float3{}, Float2{3840.0f, 2160.0f}).Scale == doctest::Approx(2.0f));
    // Fitted as a canvas is, by the smaller ratio: 1280 x 800 is 2/3 across and 0.74 down.
    CHECK(engine::gui::PlaceBillboard(billboard, entity, projection, Float3{}, Float2{1280.0f, 800.0f}).Scale == doctest::Approx(1280.0f / 1920.0f));

    // With distance scaling the two multiply: half the size at twice the reference distance, in a
    // view twice the reference.
    billboard.scaleMode = engine::gui::GuiBillboardScale::Distance;
    billboard.referenceDistance = 10.0f;
    CHECK(engine::gui::PlaceBillboard(billboard, At(Float3{0.0f, 0.0f, 20.0f}), projection, Float3{}, Float2{3840.0f, 2160.0f}).Scale ==
          doctest::Approx(1.0f));
}

TEST_CASE("engine.gui: a billboard's scaler round-trips, and a version 1 record reads as ConstantPixel")
{
    engine::gui::RegisterGuiComponentReflection(); // versioned payloads read the type's data version
    const TypeInfo& type = TypeOf<engine::gui::GuiBillboardComponent>();
    CHECK(type.dataVersion == 2u);
    CHECK(type.minReadDataVersion == 1u);

    engine::gui::GuiBillboardComponent a;
    a.maxScale = 3.0f;
    a.visible = false;
    a.scalerMode = engine::gui::GuiScalerMode::ReferenceResolution;
    a.referenceResolution = Float2{1280.0f, 800.0f};
    MemoryStream buffer;
    {
        BinarySerializer writer(buffer, SerializeMode::Write);
        BeginVersionedPayload(writer, type);
        Serialize(writer, a);
        EndVersionedPayload(writer);
    }
    (void)buffer.Seek(0, SeekOrigin::Begin);
    engine::gui::GuiBillboardComponent b;
    {
        BinarySerializer reader(buffer, SerializeMode::Read);
        BeginVersionedPayload(reader, type);
        Serialize(reader, b);
        EndVersionedPayload(reader);
    }
    CHECK(b.maxScale == doctest::Approx(3.0f));
    CHECK_FALSE(b.visible);
    CHECK(b.scalerMode == engine::gui::GuiScalerMode::ReferenceResolution);
    CHECK(b.referenceResolution.x == doctest::Approx(1280.0f));
    CHECK(b.referenceResolution.y == doctest::Approx(800.0f));

    // A record written before the scaler: its fields up to visible, and nothing after.
    MemoryStream old;
    {
        BinarySerializer writer(old, SerializeMode::Write);
        const SerializedDataVersion chain[] = {{type.id, 1}};
        writer.PushVersionScope(chain, 1);
        Serialize(writer, "document", a.document);
        Serialize(writer, "sheet", a.sheet);
        Serialize(writer, "offset", a.offset);
        u8 orientation = static_cast<u8>(a.orientation);
        u8 scale = static_cast<u8>(a.scaleMode);
        Serialize(writer, "orientation", orientation);
        Serialize(writer, "scaleMode", scale);
        Serialize(writer, "referenceDistance", a.referenceDistance);
        Serialize(writer, "minScale", a.minScale);
        Serialize(writer, "maxScale", a.maxScale);
        Serialize(writer, "visible", a.visible);
        writer.PopVersionScope();
    }
    (void)old.Seek(0, SeekOrigin::Begin);
    engine::gui::GuiBillboardComponent c;
    {
        BinarySerializer reader(old, SerializeMode::Read);
        const SerializedDataVersion chain[] = {{type.id, 1}};
        reader.PushVersionScope(chain, 1);
        Serialize(reader, c);
        reader.PopVersionScope();
    }
    CHECK(c.maxScale == doctest::Approx(3.0f));
    CHECK_FALSE(c.visible);
    CHECK(c.scalerMode == engine::gui::GuiScalerMode::ConstantPixel);
    CHECK(old.Tell() == old.Size()); // read exactly what was written
}

TEST_CASE("engine.gui: billboards live in a layer under the canvases, placed as each view draws, and go when despawned")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    REQUIRE(engine.gui->IsRenderReady());
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    auto* billboards = level->GetSystem<engine::gui::GuiBillboardComponentManager>();
    REQUIRE(billboards != nullptr);
    const scene::EntityHandle guard = level->CreateEntity(u8"guard");
    level->SetLocalPosition(guard, Float3{0.0f, 0.0f, 1.0f});
    level->UpdateTransforms();
    billboards->Add(guard).document = MakeDocument(u8"<Panel width=\"40\" height=\"20\" id=\"plate\"/>");
    engine.Frame();
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    Node* layer = root->GetChildAt(0);
    REQUIRE(layer->ChildCount() == 1u);
    Node* plate = billboards->Get(guard)->root.Get();
    REQUIRE(plate == layer->GetChildAt(0));

    foundation::render::SceneOverlayView view;
    view.sceneKey = level->Key();
    view.viewProjection = SimpleProjection();
    view.viewportWidth = 200;
    view.viewportHeight = 100;
    view.targetWidth = 200;
    view.targetHeight = 100;
    view.targetFormat = rhi::TextureFormat::RGBA8Unorm;
    rhi::null::NullCommandEncoder encoder;
    rhi::RenderPassEncoder* pass = encoder.BeginRenderPass(rhi::RenderPassDesc{});
    REQUIRE(pass != nullptr);
    engine.gui->Render(*pass, view); // its size is known after this draw lays it out
    engine.gui->Render(*pass, view);
    CHECK(plate->GetSize().x == doctest::Approx(40.0f));
    CHECK(plate->GetPosition().x == doctest::Approx(80.0f)); // centred on 100
    CHECK(plate->GetPosition().y == doctest::Approx(30.0f)); // its bottom on 50
    CHECK(plate->IsVisible());

    // A canvas over the whole view (its content passing the pointer through, as a HUD's frame
    // does) leaves the billboard under it reachable: the canvas's host and the billboards' layer
    // take no pointer themselves.
    auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
    const scene::EntityHandle hud = level->CreateEntity(u8"hud");
    canvases->Add(hud).document = MakeDocument(u8"<Panel pointer-events=\"none\"><Label text=\"title\"/></Panel>");
    engine.Frame();
    engine.gui->Render(*pass, view);
    CHECK(root->GetEventDispatcher()->NodeAt(Float2{100.0f, 40.0f}) == plate);
    CHECK_FALSE(root->GetEventDispatcher()->IsPointerOver(Float2{10.0f, 90.0f})); // nothing that takes it there
    // Neither paints, so IsPointerOver passes them either way: the hit itself goes past both.
    CHECK(root->GetEventDispatcher()->NodeAt(Float2{10.0f, 90.0f}) == root);

    level->SetLocalPosition(guard, Float3{0.0f, 0.0f, -1.0f}); // behind the camera
    level->UpdateTransforms();
    engine.gui->Render(*pass, view);
    CHECK_FALSE(plate->IsVisible());
    pass->End();

    level->DestroyEntity(guard);
    engine.Frame();
    CHECK(layer->ChildCount() == 0u);
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: a ray crosses a world panel where it should, from either face, and misses past its edges")
{
    const Float4x4 panel = At(Float3{0.0f, 0.0f, 0.0f}); // in the xy plane, 2 by 1
    engine::gui::GuiPanelHit hit = engine::gui::RayHitGuiPanel(Float3{0.0f, 0.0f, 5.0f}, Float3{0.0f, 0.0f, -1.0f}, panel, Float2{2.0f, 1.0f});
    REQUIRE(hit.Hit);
    CHECK(hit.Distance == doctest::Approx(5.0f));
    CHECK(hit.Uv.x == doctest::Approx(0.5f));
    CHECK(hit.Uv.y == doctest::Approx(0.5f));
    hit = engine::gui::RayHitGuiPanel(Float3{0.5f, 0.25f, -5.0f}, Float3{0.0f, 0.0f, 1.0f}, panel, Float2{2.0f, 1.0f}); // from behind
    REQUIRE(hit.Hit);
    CHECK(hit.Uv.x == doctest::Approx(0.75f));
    CHECK(hit.Uv.y == doctest::Approx(0.25f)); // v down
    CHECK_FALSE(engine::gui::RayHitGuiPanel(Float3{1.5f, 0.0f, 5.0f}, Float3{0.0f, 0.0f, -1.0f}, panel, Float2{2.0f, 1.0f}).Hit); // past the edge
    CHECK_FALSE(engine::gui::RayHitGuiPanel(Float3{0.0f, 0.0f, 5.0f}, Float3{1.0f, 0.0f, 0.0f}, panel, Float2{2.0f, 1.0f}).Hit);  // along the plane
    CHECK_FALSE(engine::gui::RayHitGuiPanel(Float3{0.0f, 0.0f, 5.0f}, Float3{0.0f, 0.0f, 1.0f}, panel, Float2{2.0f, 1.0f}).Hit);  // away from it
}

TEST_CASE("engine.gui: a render-texture canvas draws into a texture of its own, its entity's sprite shows it, and it goes with the canvas")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    REQUIRE(engine.gui->IsRenderReady());
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    level->AddSystem<engine::render::SpriteComponentManager>();
    auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
    const scene::EntityHandle screen = level->CreateEntity(u8"screen");
    engine::render::SpriteComponent& sprite = level->GetSystem<engine::render::SpriteComponentManager>()->Add(screen);
    engine::gui::GuiCanvasComponent& added = canvases->Add(screen);
    added.document = MakeDocument(u8"<Panel id=\"monitor\"/>");
    added.renderMode = engine::gui::GuiCanvasRenderMode::RenderTexture;
    added.renderTextureWidth = 128;
    added.renderTextureHeight = 64;
    engine.Frame();
    engine::gui::GuiCanvasComponent* c = canvases->Edit(screen);
    REQUIRE(c->renderRoot);
    SceneRoot* root = engine.gui->SceneRootFor(*level);
    CHECK(root->ChildCount() == 1u); // only the billboards' layer; the canvas is not in the scene's GUI
    CHECK(FindById(*c->renderRoot, u8"monitor") != nullptr);

    rhi::null::NullCommandEncoder encoder;
    engine.gui->RenderTextures(encoder, 0);
    CHECK(engine.gui->TextureCount() == 1u);
    REQUIRE(c->renderTextureView.IsValid());
    CHECK(sprite.texture == c->renderTextureView);
    CHECK(c->renderRoot->GetViewportSize().x == doctest::Approx(128.0f));
    const u64 passes = encoder.counters->Snapshot().renderPasses;
    CHECK(passes >= 1u);
    engine.gui->RenderTextures(encoder, 0); // once a frame
    CHECK(encoder.counters->Snapshot().renderPasses == passes);

    // Back to drawing over the view: the canvas is in the scene's GUI again, and the texture is
    // released on the next RenderTextures.
    c->renderMode = engine::gui::GuiCanvasRenderMode::ScreenOverlay;
    engine.Frame();
    CHECK(FindById(*root, u8"monitor") != nullptr);
    engine.gui->RenderTextures(encoder, 1);
    CHECK(engine.gui->TextureCount() == 0u);
    CHECK(!sprite.texture.IsValid());

    // Drawn into a texture again, then despawned: the texture is removed.
    c->renderMode = engine::gui::GuiCanvasRenderMode::RenderTexture;
    engine.Frame();
    engine.gui->RenderTextures(encoder, 0);
    CHECK(engine.gui->TextureCount() == 1u);
    level->DestroyEntity(screen);
    engine.Frame();
    engine.gui->RenderTextures(encoder, 1);
    CHECK(engine.gui->TextureCount() == 0u);
    engine.scenes.DestroyScene(level);
}

namespace
{
    // A Null device that counts its waits for the GPU.
    class WaitCountingDevice final : public rhi::null::NullDevice
    {
    public:
        using rhi::null::NullDevice::NullDevice;
        void WaitIdle() override { ++waits; }
        u32 waits = 0;
    };
}

TEST_CASE("engine.gui: removed and resized textures are destroyed through the device, never waited for")
{
    WaitCountingDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    {
        Engine engine;
        engine.gui->EnsureRenderReady(device, 2);
        REQUIRE(engine.gui->IsRenderReady());
        scene::Scene* level = engine.scenes.CreateScene(u8"level");
        level->AddSystem<engine::render::SpriteComponentManager>();
        auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
        scene::EntityHandle screens[3];
        for (scene::EntityHandle& screen : screens)
        {
            screen = level->CreateEntity(u8"screen");
            level->GetSystem<engine::render::SpriteComponentManager>()->Add(screen);
            engine::gui::GuiCanvasComponent& added = canvases->Add(screen);
            added.document = MakeDocument(u8"<Panel/>");
            added.renderMode = engine::gui::GuiCanvasRenderMode::RenderTexture;
            added.renderTextureWidth = 64;
            added.renderTextureHeight = 32;
        }
        engine.Frame();
        rhi::null::NullCommandEncoder encoder;
        engine.gui->RenderTextures(encoder, 0);
        REQUIRE(engine.gui->TextureCount() == 3u);
        const u32 waitsBefore = device.waits;
        const u32 texturesBefore = device.m_textures.Size();

        // A resize remakes the texture and destroys the old one (the device keeps it while the
        // frames in flight sample it).
        canvases->Edit(screens[0])->renderTextureWidth = 128;
        engine.Frame();
        engine.gui->RenderTextures(encoder, 1);
        CHECK(engine.gui->TextureCount() == 3u);
        CHECK(device.m_textures.Size() == texturesBefore); // the old one left the device's table

        // Two removed in one frame: both destroyed.
        level->DestroyEntity(screens[1]);
        level->DestroyEntity(screens[2]);
        engine.Frame();
        engine.gui->RenderTextures(encoder, 0);
        CHECK(engine.gui->TextureCount() == 1u);
        CHECK(device.m_textures.Size() + 2u <= texturesBefore);
        CHECK(device.waits == waitsBefore); // and never a wait for the GPU
        engine.scenes.DestroyScene(level);
    }
}

TEST_CASE("engine.gui: a world panel drives its sprite, and the pointer reaches it by a ray: hovered, clicked, the game told")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    level->AddSystem<engine::render::SpriteComponentManager>();
    level->AddSystem<engine::render::CameraComponentManager>();
    const scene::EntityHandle camera = level->CreateEntity(u8"camera");
    level->SetLocalPosition(camera, Float3{0.0f, 2.0f, 10.0f});
    level->GetSystem<engine::render::CameraComponentManager>()->Add(camera);
    const scene::EntityHandle kiosk = level->CreateEntity(u8"kiosk");
    level->SetLocalPosition(kiosk, Float3{0.0f, 2.0f, 0.0f});
    level->UpdateTransforms();
    auto* panels = level->GetSystem<engine::gui::GuiWorldPanelComponentManager>();
    engine::gui::GuiWorldPanelComponent& added = panels->Add(kiosk);
    added.document = MakeDocument(u8"<Button id=\"tap\" text=\"Tap\"/>");
    added.sizeMeters = Float2{2.0f, 1.0f};
    added.pixelsPerMeter = 100.0f;
    engine.Frame();
    const engine::gui::GuiWorldPanelComponent* c = panels->Get(kiosk);
    REQUIRE(c->renderRoot);
    i32 clicks = 0;
    (void)c->root->AddEventListener(EventType::MouseClick, [&](const Event&) { ++clicks; });

    rhi::null::NullCommandEncoder encoder;
    engine.gui->RenderTextures(encoder, 0);
    const engine::render::SpriteComponent* sprite = level->GetSystem<engine::render::SpriteComponentManager>()->Get(kiosk);
    REQUIRE(sprite != nullptr); // added for the panel
    CHECK(sprite->texture == c->renderTextureView);
    CHECK(sprite->orientation == engine::render::SpriteOrientation::EntityOriented);
    CHECK(sprite->postTonemap);
    CHECK(sprite->size.x == doctest::Approx(2.0f * 204.0f / 200.0f)); // enlarged by the transparent edge's share
    CHECK(c->renderRoot->GetViewportSize().x == doctest::Approx(200.0f));

    // The scene's GUI drew at 800 by 600, so a ray through the middle of its camera meets the
    // panel.
    engine.gui->SceneRootFor(*level)->SetViewportSize(Float2{800.0f, 600.0f});
    engine.devices.mouse.x = 400.0f;
    engine.devices.mouse.y = 300.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == c->renderRoot.Get());
    CHECK(engine.gui->PointerOverGui());
    CHECK(engine.PointerClaimed());
    engine.devices.mouse.down = true;
    engine.Frame();
    engine.devices.mouse.down = false;
    engine.Frame();
    CHECK(clicks == 1);

    // Off the panel, the pointer is the game's.
    engine.devices.mouse.x = 10.0f;
    engine.devices.mouse.y = 10.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() != c->renderRoot.Get());
    CHECK_FALSE(engine.gui->PointerOverGui());
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: the script surface names gui and the components, and a component reaches its tree as a node")
{
    engine::gui::RegisterGuiScriptFacades();
    engine::gui::RegisterGuiScriptFacades(); // idempotent
    const auto named = [](StringView name)
    {
        usize found = 0;
        for (const StringView known : foundation::script::ExtraFacadeNames())
            found += known == name ? 1u : 0u;
        return found;
    };
    CHECK(named(u8"gui") == 1u);
    CHECK(named(u8"GuiCanvasComponent") == 1u);
    CHECK(named(u8"GuiBillboardComponent") == 1u);
    CHECK(named(u8"GuiWorldPanelComponent") == 1u);

    Engine engine;
    CHECK(engine.gui->Screens()->GetId() == StringView(u8"screens")); // what a script finds
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    const scene::EntityHandle hud = level->CreateEntity(u8"hud");
    auto* canvases = level->GetSystem<engine::gui::GuiCanvasComponentManager>();
    engine::gui::GuiCanvasComponent& c = canvases->Add(hud);
    CHECK(c.rootNode().IsEmpty()); // not built yet
    c.document = MakeDocument(u8"<Panel id=\"hud-root\"/>");
    engine.Frame();
    CHECK_FALSE(canvases->Get(hud)->rootNode().IsEmpty());
    engine.scenes.DestroyScene(level);
}

namespace
{
    RefPtr<foundation::fonts::Font> MakeFontProduct(StringView family)
    {
        RefPtr<foundation::fonts::Font> font = MakeRef<foundation::fonts::Font>(DefaultAllocator());
        font->SetFamily(family);
        foundation::fonts::Font::Entry entry;
        entry.pixelHeight = 24.0f;
        font->AddEntry(Move(entry));
        return font;
    }
}

// A game sheet's @font-face names a font asset by its guid, as every url() of a game's sheet does:
// the font joins the project's fonts under the face's name, which a label asking for that family
// and weight chooses. With no project font, the built-in draws and the face waits.
TEST_CASE("engine.gui: a game sheet's @font-face is a font asset the project's fonts take under the face's name")
{
    Project project(u8"scratch_engine_gui_font_face");
    const Guid brand = project.Font(u8"brand", u8"Fredoka");
    const String css = Format(u8"@font-face {{ font-family: Brand; font-weight: 600; src: url(\"{{{}}}\"); }}", brand);
    const Guid game = project.Sheet(u8"game", css.AsView());
    const Guid menu = project.Document(u8"menu", u8"<Screen><Label id=\"title\" text=\"A\"/></Screen>");
    Engine engine;
    engine.gui->SetResourceManager(project.resources.Get());
    engine.gui->SetStyleSheets(Span<const Guid>(&game, 1));
    REQUIRE(engine.gui->Screens()->PushDocument(Braced(menu).AsView()) != nullptr);
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    engine.Frame();
    CHECK_FALSE(engine.gui->Fonts()->HasFamily(u8"Brand SemiBold")); // no project font yet

    RefPtr<foundation::fonts::Font> body = MakeFontProduct(u8"Body");
    engine.gui->SetFonts(body.Get(), {});
    engine.Frame();
    foundation::fonts::IFontService* fonts = engine.gui->Fonts();
    REQUIRE(fonts->HasFamily(u8"Brand SemiBold"));
    foundation::fonts::CachedFont* face = fonts->GetFont(u8"Brand SemiBold", 24.0f);
    REQUIRE(face != nullptr);
    CHECK(face->font->PixelHeight() == doctest::Approx(24.0f));
    CHECK(face != fonts->GetFont(u8"Body", 24.0f));
    const foundation::gui::detail::FaceChoice choice = foundation::gui::detail::ChooseFace(*fonts, u8"Brand", 600, false);
    CHECK(choice.Face == StringView(u8"Brand SemiBold"));
    CHECK_FALSE(choice.SyntheticBold);

    engine.gui->SetResourceManager(nullptr); // before the project goes
}

// The built-in font is the GUI's own, not a data file: with nothing in the data mount it still
// serves, so a project naming no default font draws text in an exported game.
TEST_CASE("engine.gui: the built-in font serves with nothing in the data mount")
{
    Engine engine(EmptyDataFs());
    foundation::fonts::IFontService* fonts = engine.gui->Fonts();
    REQUIRE(fonts != nullptr);
    CHECK(fonts->DefaultFontFamily() == StringView(u8"Roboto"));
    CHECK(fonts->GetFont(u8"Roboto", 24.0f) != nullptr);
}

TEST_CASE("engine.gui: the project's fonts, a default and others each a family, else the built-in font")
{
    Engine engine;
    foundation::fonts::IFontService* builtIn = engine.gui->Fonts();
    REQUIRE(builtIn != nullptr);
    RefPtr<foundation::fonts::Font> body = MakeFontProduct(u8"Body");
    RefPtr<foundation::fonts::Font> title = MakeFontProduct(u8"Title");
    const foundation::fonts::Font* others[] = {title.Get()};

    engine.gui->SetFonts(nullptr, Span<const foundation::fonts::Font* const>(others, 1)); // the others are not used until there is a default
    CHECK(engine.gui->Fonts() == builtIn);

    engine.gui->SetFonts(body.Get(), Span<const foundation::fonts::Font* const>(others, 1));
    foundation::fonts::IFontService* project = engine.gui->Fonts();
    REQUIRE(project != builtIn);
    CHECK(engine.gui->Context().GetFontService() == project); // what text measures and draws with
    CHECK(project->DefaultFontFamily() == StringView(u8"Body"));
    foundation::fonts::CachedFont* bodyFont = project->GetFont(u8"Body", 24.0f);
    foundation::fonts::CachedFont* titleFont = project->GetFont(u8"Title", 24.0f);
    REQUIRE(bodyFont != nullptr);
    REQUIRE(titleFont != nullptr);
    CHECK(titleFont != bodyFont); // a label naming the title family gets the title face

    engine.gui->SetFonts(nullptr, {});
    CHECK(engine.gui->Fonts() == builtIn);
    CHECK(engine.gui->Context().GetFontService() == builtIn);
}

// The editor sets the fonts again when the project's content changes (a sheet's cook). A label
// keeps the font it was styled with until it is styled again. Input lays a root out (a hit test)
// before the frame's style pass, which would otherwise measure text with a freed font, and a
// scene tier is styled only when its scene draws, which may not happen for many frames. Setting
// the same fonts keeps their service; new fonts leave the old service alive until the GUI goes.
TEST_CASE("engine.gui: the same fonts keep their service; a replaced one lives until the GUI goes")
{
    Engine engine;
    RefPtr<foundation::fonts::Font> body = MakeFontProduct(u8"Body");
    RefPtr<foundation::fonts::Font> title = MakeFontProduct(u8"Title");
    const foundation::fonts::Font* others[] = {title.Get()};
    engine.gui->SetFonts(body.Get(), Span<const foundation::fonts::Font* const>(others, 1));
    foundation::fonts::IFontService* first = engine.gui->Fonts();
    CHECK(engine.gui->RetiredFontServices() == 0u); // the built-in font is not a project service

    // Setting the same fonts again (the editor after a cook that changed none) replaces nothing.
    engine.gui->SetFonts(body.Get(), Span<const foundation::fonts::Font* const>(others, 1));
    CHECK(engine.gui->Fonts() == first);
    CHECK(engine.gui->RetiredFontServices() == 0u);

    // Another font (or changed others) makes a new service, and the first is kept for good.
    RefPtr<foundation::fonts::Font> again = MakeFontProduct(u8"Body");
    engine.gui->SetFonts(again.Get(), Span<const foundation::fonts::Font* const>(others, 1));
    CHECK(engine.gui->Fonts() != first);
    CHECK(engine.gui->RetiredFontServices() == 1u);
    engine.gui->SetFonts(again.Get(), {});
    CHECK(engine.gui->RetiredFontServices() == 2u);
    for (int i = 0; i < 5; ++i)
        engine.Frame();
    CHECK(engine.gui->RetiredFontServices() == 2u); // frames later, a tier not yet styled is still safe
}

// A window drawn pre-rotated (a phone held landscape, its display presenting a quarter turn): the
// screen is placed in the window's space, where the pointer is, and drawn onto the target turned
// with the window, so it lands where the display shows it upright.
TEST_CASE("engine.gui: a screen placed in the window is drawn onto a pre-rotated target turned with it")
{
    using engine::gui::GuiSubsystem;
    const Float2 window{2400.0f, 1080.0f};
    // A plain draw becomes the whole window, turned: the target is the window's sides swapped.
    const engine::gui::GuiScreenPlacement plain = GuiSubsystem::PlaceScreen(Float2{}, FitMode::Letterbox, ScreenOrientation::Any, window);
    REQUIRE_FALSE(plain.Fitted);
    const engine::gui::GuiScreenPlacement onTarget = GuiSubsystem::PlaceOnTarget(plain, window, ContentRotation::Quarter);
    REQUIRE(onTarget.Fitted);
    CHECK(onTarget.Turn == ContentRotation::Quarter);
    CHECK(onTarget.Rect.width == doctest::Approx(1080.0f));
    CHECK(onTarget.Rect.height == doctest::Approx(2400.0f));
    CHECK(onTarget.DrawSize.x == doctest::Approx(2400.0f)); // laid out as the window stands
    CHECK(onTarget.DrawSize.y == doctest::Approx(1080.0f));
    // The root's top-left lands at the target's top-right, its x running down the target.
    CHECK(onTarget.Transform.m[3][0] == doctest::Approx(1080.0f));
    CHECK(onTarget.Transform.m[3][1] == doctest::Approx(0.0f));
    CHECK(onTarget.Transform.m[0][0] == doctest::Approx(0.0f));
    CHECK(onTarget.Transform.m[0][1] == doctest::Approx(1.0f));

    // A fitted screen inside a safe area keeps its place, turned with the window.
    const Rectangle safe{100.0f, 0.0f, 2300.0f, 1080.0f};
    const engine::gui::GuiScreenPlacement fitted =
        GuiSubsystem::PlaceScreen(Float2{1920.0f, 1080.0f}, FitMode::Letterbox, ScreenOrientation::Any, window, safe);
    const engine::gui::GuiScreenPlacement turned = GuiSubsystem::PlaceOnTarget(fitted, window, ContentRotation::ThreeQuarter);
    const Rectangle expected = TurnRectangle(fitted.Rect, ContentRotation::ThreeQuarter, window);
    CHECK(turned.Rect.x == doctest::Approx(expected.x));
    CHECK(turned.Rect.y == doctest::Approx(expected.y));
    CHECK(turned.Rect.width == doctest::Approx(expected.width));
    CHECK(turned.Rect.height == doctest::Approx(expected.height));
    CHECK(turned.DpiScale == doctest::Approx(fitted.DpiScale));

    // A landscape game turned for a window held upright, on a display turned the other way: the
    // turns cancel, and nothing is turned on the target.
    const Float2 upright{1080.0f, 2400.0f};
    const engine::gui::GuiScreenPlacement own = GuiSubsystem::PlaceScreen(Float2{}, FitMode::Letterbox, ScreenOrientation::Landscape, upright);
    REQUIRE(own.Turn == ContentRotation::ThreeQuarter);
    CHECK(GuiSubsystem::PlaceOnTarget(own, upright, ContentRotation::Quarter).Turn == ContentRotation::None);

    // Nothing turned: the placement as it was.
    const engine::gui::GuiScreenPlacement same = GuiSubsystem::PlaceOnTarget(fitted, window, ContentRotation::None);
    CHECK(same.Rect.x == doctest::Approx(fitted.Rect.x));
    CHECK(same.Turn == fitted.Turn);
}

// A slow frame on a screen drawn at its own resolution: the press and release were over Play, and
// the pointer had moved off it by the frame's end. Each is mapped into the tier's pixels from where
// it happened, so the click lands on Play.
TEST_CASE("engine.gui: at a render resolution a click lands on the button it was made over, wherever the pointer ended the frame")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    engine.gui->SetScreenResolution(400, 300, FitMode::Letterbox);
    RefPtr<UIWidget> menu = MakeRef<UIWidget>(DefaultAllocator());
    RefPtr<Button> play = MakeButton(u8"play", Float2{20.0f, 20.0f}); // 20..120 by 20..60 in the tier's pixels
    menu->AddChild(play.Get());
    REQUIRE(engine.gui->Screens()->Push(*menu) != nullptr);
    i32 clicks = 0;
    (void)play->AddEventListener(EventType::MouseClick, [&](const Event&) { ++clicks; });
    foundation::render::ScreenOverlayView view;
    view.width = 800;
    view.height = 600;
    view.targetFormat = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::null::NullCommandEncoder encoder;
    engine.gui->PrepareOverlay(encoder, view); // the tier is placed: twice its pixels on the target
    engine.Frame();

    using foundation::shell::MouseStep;
    using foundation::shell::MouseStepKind;
    engine.devices.mouse.x = 700.0f; // where the frame ended: off Play
    engine.devices.mouse.y = 500.0f;
    engine.devices.mouse.written.PushBack(MouseStep{MouseStepKind::Down, foundation::shell::MouseButton::Left, Float2{100.0f, 60.0f}});
    engine.devices.mouse.written.PushBack(MouseStep{MouseStepKind::Up, foundation::shell::MouseButton::Left, Float2{104.0f, 60.0f}});
    engine.devices.mouse.written.PushBack(MouseStep{MouseStepKind::Move, foundation::shell::MouseButton::Left, Float2{700.0f, 500.0f}});
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == engine.gui->ScreenRoot());
    CHECK(clicks == 1);
    engine.gui->SetScreenResolution(0, 0, FitMode::Letterbox);
}

// With a screen reference the tier lays out as if at it, scaled by how many times it fits the
// target on its tighter axis, the rest of the longer axis widening the layout; a click in the
// window's pixels lands on what was written at the reference. Under a render resolution the
// reference scales against the render resolution instead.
TEST_CASE("engine.gui: a screen reference scales the screen tier with the window, and the click follows")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    engine.gui->SetScreenReference(400, 300);
    RefPtr<UIWidget> menu = MakeRef<UIWidget>(DefaultAllocator());
    RefPtr<Button> play = MakeButton(u8"play", Float2{20.0f, 20.0f}); // 20..120 by 20..60 as written
    menu->AddChild(play.Get());
    REQUIRE(engine.gui->Screens()->Push(*menu) != nullptr);
    i32 clicks = 0;
    (void)play->AddEventListener(EventType::MouseClick, [&](const Event&) { ++clicks; });
    foundation::render::ScreenOverlayView view;
    view.width = 800;
    view.height = 600;
    view.targetFormat = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::null::NullCommandEncoder encoder;
    engine.gui->PrepareOverlay(encoder, view);
    SceneRoot* root = engine.gui->ScreenRoot();
    CHECK(root->GetDisplayScale() == doctest::Approx(2.0f)); // twice the reference fits
    CHECK(root->GetSize().x == doctest::Approx(400.0f));
    CHECK(root->GetSize().y == doctest::Approx(300.0f));

    // Play at (40, 25) as written is at (80, 50) in the window.
    engine.Frame();
    using foundation::shell::MouseStep;
    using foundation::shell::MouseStepKind;
    engine.devices.mouse.x = 80.0f;
    engine.devices.mouse.y = 50.0f;
    engine.devices.mouse.written.PushBack(MouseStep{MouseStepKind::Down, foundation::shell::MouseButton::Left, Float2{80.0f, 50.0f}});
    engine.devices.mouse.written.PushBack(MouseStep{MouseStepKind::Up, foundation::shell::MouseButton::Left, Float2{80.0f, 50.0f}});
    engine.Frame();
    CHECK(clicks == 1);

    // A wider window: the height decides, and the width left over widens the layout.
    view.width = 1000;
    engine.gui->PrepareOverlay(encoder, view);
    CHECK(root->GetDisplayScale() == doctest::Approx(2.0f));
    CHECK(root->GetSize().x == doctest::Approx(500.0f));
    CHECK(root->GetSize().y == doctest::Approx(300.0f));

    // Under a render resolution of 400 x 300 drawn twice over, a 200 x 150 reference fits it twice:
    // four target pixels to a unit.
    view.width = 800;
    engine.gui->SetScreenResolution(400, 300, FitMode::Letterbox);
    engine.gui->SetScreenReference(200, 150);
    engine.gui->PrepareOverlay(encoder, view);
    CHECK(root->GetDisplayScale() == doctest::Approx(4.0f));
    CHECK(root->GetSize().x == doctest::Approx(200.0f));
    CHECK(root->GetSize().y == doctest::Approx(150.0f));

    // None: the target's own pixels again.
    engine.gui->SetScreenResolution(0, 0, FitMode::Letterbox);
    engine.gui->SetScreenReference(0, 0);
    CHECK(engine.gui->ScreenReference().x == 0.0f);
    engine.gui->PrepareOverlay(encoder, view);
    CHECK(root->GetDisplayScale() == doctest::Approx(1.0f));
    CHECK(root->GetSize().x == doctest::Approx(800.0f));
}

TEST_CASE("engine.gui: the screen is placed as the game's image is: fitted at its resolution, turned for its orientation")
{
    using engine::gui::GuiSubsystem;
    // With no resolution and any orientation, it is a plain draw.
    CHECK_FALSE(GuiSubsystem::PlaceScreen(Float2{}, FitMode::Letterbox, ScreenOrientation::Any, Float2{1280.0f, 720.0f}).Fitted);

    // 320 by 180 fitted into 1280 by 800 is letterboxed, laid out at 320 by 180 at four times
    // the scale.
    engine::gui::GuiScreenPlacement place =
        GuiSubsystem::PlaceScreen(Float2{320.0f, 180.0f}, FitMode::Letterbox, ScreenOrientation::Any, Float2{1280.0f, 800.0f});
    REQUIRE(place.Fitted);
    CHECK(place.Rect.x == doctest::Approx(0.0f));
    CHECK(place.Rect.y == doctest::Approx(40.0f));
    CHECK(place.Rect.width == doctest::Approx(1280.0f));
    CHECK(place.Rect.height == doctest::Approx(720.0f));
    CHECK(place.DrawSize.x == doctest::Approx(1280.0f));
    CHECK(place.DpiScale == doctest::Approx(4.0f)); // 1280 / 4 = 320 laid out

    // A landscape game on a portrait target is rotated a quarter turn and laid out in its own
    // shape.
    place = GuiSubsystem::PlaceScreen(Float2{}, FitMode::Letterbox, ScreenOrientation::Landscape, Float2{720.0f, 1280.0f});
    REQUIRE(place.Fitted);
    CHECK(place.Turn != ContentRotation::None);
    CHECK(place.DrawSize.x == doctest::Approx(1280.0f)); // the target's sides swapped
    CHECK(place.DrawSize.y == doctest::Approx(720.0f));
    CHECK(place.Transform.m[0][0] == doctest::Approx(0.0f)); // x runs down the target

    // Inside a safe area (a phone's status bar over the top 62 pixels of 2400 by 1080), a 16:9
    // game is letterboxed into what is left, and a game with no resolution lays out at its size.
    const Rectangle safe{0.0f, 62.0f, 2400.0f, 1018.0f};
    place = GuiSubsystem::PlaceScreen(Float2{1920.0f, 1080.0f}, FitMode::Letterbox, ScreenOrientation::Any, Float2{2400.0f, 1080.0f}, safe);
    REQUIRE(place.Fitted);
    CHECK(place.Rect.y == doctest::Approx(62.0f));
    CHECK(place.Rect.height == doctest::Approx(1018.0f));
    CHECK(place.Rect.width == doctest::Approx(1018.0f * 16.0f / 9.0f));
    CHECK(place.Rect.x == doctest::Approx((2400.0f - 1018.0f * 16.0f / 9.0f) * 0.5f));
    place = GuiSubsystem::PlaceScreen(Float2{}, FitMode::Letterbox, ScreenOrientation::Any, Float2{2400.0f, 1080.0f}, safe);
    REQUIRE(place.Fitted);
    CHECK(place.Rect.y == doctest::Approx(62.0f));
    CHECK(place.DrawSize.x == doctest::Approx(2400.0f));
    CHECK(place.DrawSize.y == doctest::Approx(1018.0f));
    CHECK(place.DpiScale == doctest::Approx(1.0f));
    // A safe area that is the whole target changes nothing.
    CHECK_FALSE(GuiSubsystem::PlaceScreen(Float2{}, FitMode::Letterbox, ScreenOrientation::Any, Float2{2400.0f, 1080.0f},
                                          Rectangle{0.0f, 0.0f, 2400.0f, 1080.0f})
                    .Fitted);
}

TEST_CASE("engine.gui: at a render resolution the screen tier lays out at it, draws fitted, and takes the pointer in render space")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    engine.gui->SetScreenResolution(400, 300, FitMode::Letterbox);
    CHECK(engine.gui->HasScreenResolution());
    RefPtr<UIWidget> menu = MakeRef<UIWidget>(DefaultAllocator());
    menu->AddChild(MakeButton(u8"play", Float2{20.0f, 20.0f}).Get());
    REQUIRE(engine.gui->Screens()->Push(*menu) != nullptr);

    foundation::render::ScreenOverlayView view;
    view.width = 800;
    view.height = 600;
    view.targetFormat = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::null::NullCommandEncoder encoder;
    engine.gui->PrepareOverlay(encoder, view);
    SceneRoot* root = engine.gui->ScreenRoot();
    CHECK(root->GetSize().x == doctest::Approx(400.0f)); // laid out at the game's resolution
    CHECK(root->GetSize().y == doctest::Approx(300.0f));
    CHECK(root->GetDisplayScale() == doctest::Approx(2.0f)); // drawn crisp at the target's resolution
    rhi::RenderPassEncoder* pass = encoder.BeginRenderPass(rhi::RenderPassDesc{});
    const u64 draws = encoder.counters->Snapshot().draws;
    engine.gui->Render(*pass, view);
    CHECK(encoder.counters->Snapshot().draws > draws);
    pass->End();

    // The pointer arrives in render space (the game's fitted source), and the tier maps it into its
    // pixels.
    engine.devices.mouse.x = 50.0f;
    engine.devices.mouse.y = 30.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == root);
    CHECK(root->GetEventDispatcher()->GetMousePosition().x == doctest::Approx(100.0f));
    CHECK(root->GetEventDispatcher()->GetMousePosition().y == doctest::Approx(60.0f));

    engine.gui->SetScreenResolution(0, 0, FitMode::Letterbox); // back to the target's own size
    CHECK_FALSE(engine.gui->HasScreenResolution());
    engine.gui->PrepareOverlay(encoder, view);
    CHECK(root->GetSize().x == doctest::Approx(800.0f));
    CHECK(root->GetDisplayScale() == doctest::Approx(1.0f));
}

TEST_CASE("engine.gui: the subsystem is an application service of its own type, while it is registered")
{
    {
        Engine engine;
        CHECK(engine.context.GetService<GuiSubsystem>() == engine.gui);
        CHECK(engine.context.GetService<GuiScriptBinding>() != nullptr);
    }
}

TEST_CASE("engine.gui: with run screens on each run has its own screen tier, drawn for its tab and gone with its run")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    TestRun runA;
    TestRun runB;
    engine.runs.Add(runA);
    engine.runs.Add(runB);
    runA.Start();
    runB.Start();
    CHECK(engine.gui->ScreensFor(&runA) == engine.gui->Screens()); // off: one tier for every run
    engine.gui->SetRunScreens(true);
    ScreenStack* a = engine.gui->ScreensFor(&runA);
    ScreenStack* b = engine.gui->ScreensFor(&runB);
    REQUIRE(a != nullptr);
    CHECK(a != b);
    CHECK(a != engine.gui->Screens());
    CHECK(engine.gui->ScreensFor(&runA) == a); // made once
    CHECK(engine.gui->ScreensFor(nullptr) == engine.gui->Screens());
    CHECK(engine.gui->RunScreenCount() == 2u);
    CHECK(a->GetId() == StringView(u8"screens")); // what its scripts find under their root

    // A's tab draws A's screens beneath the shared tier, and each run has its own resolution.
    RefPtr<UIWidget> menu = MakeRef<UIWidget>(DefaultAllocator());
    menu->AddChild(MakeButton(u8"play", Float2{20.0f, 20.0f}).Get());
    REQUIRE(a->Push(*menu) != nullptr);
    engine.gui->SetScreenResolution(&runA, 320, 180, FitMode::Letterbox);
    CHECK_FALSE(engine.gui->HasScreenResolution()); // the shared tier is untouched
    foundation::render::ScreenOverlayView view;
    view.width = 640;
    view.height = 360;
    view.targetFormat = rhi::TextureFormat::RGBA8UnormSrgb;
    rhi::null::NullCommandEncoder encoder;
    engine.gui->SetRenderRun(&runA);
    engine.gui->PrepareOverlay(encoder, view);
    CHECK(engine.gui->ScreenRootFor(&runA)->GetSize().x == doctest::Approx(320.0f));
    rhi::RenderPassEncoder* pass = encoder.BeginRenderPass(rhi::RenderPassDesc{});
    const u64 draws = encoder.counters->Snapshot().draws;
    engine.gui->Render(*pass, view);
    CHECK(encoder.counters->Snapshot().draws > draws);
    pass->End();
    engine.gui->SetRenderRun(nullptr);

    // When the run's session ends (the tab's Stop), its tier goes without any call to the GUI. A
    // run that goes away without a stop takes its tier with it too.
    runA.Stop();
    CHECK(engine.gui->RunScreenCount() == 1u);
    runB.Dispose();
    CHECK(engine.gui->RunScreenCount() == 0u);
    // A's next session starts with a new tier, which its stop ends in turn.
    runA.Start();
    REQUIRE(engine.gui->ScreensFor(&runA) != nullptr);
    CHECK(engine.gui->RunScreenCount() == 1u);
    runA.Stop();
    CHECK(engine.gui->RunScreenCount() == 0u);
}

TEST_CASE("engine.gui: a document on the overlay layer shows above every screen, modal, until it is taken off")
{
    Engine engine;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    scene::Scene* level = engine.scenes.CreateScene(u8"level");
    SceneRoot* hud = engine.gui->SceneRootFor(*level);
    hud->SetViewportSize(Float2{800.0f, 600.0f});
    RefPtr<Button> fire = MakeButton(u8"fire", Float2{20.0f, 20.0f});
    hud->AddChild(fire.Get());
    engine.devices.mouse.x = 50.0f;
    engine.devices.mouse.y = 30.0f;
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);

    RefPtr<GuiDocument> loading = MakeDocument(u8"<Panel id=\"loading\"/>");
    RefPtr<Node> splash = engine.gui->PushOverlay(*loading);
    REQUIRE(splash);
    CHECK(engine.gui->OverlayCount() == 1u);
    CHECK(FindById(*engine.gui->OverlayLayer(), u8"loading") != nullptr);
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == engine.gui->ScreenRoot()); // modal while it shows

    engine.gui->RemoveOverlay(*splash);
    CHECK(engine.gui->OverlayCount() == 0u);
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);

    // A passive overlay (a watermark, with pointer-events none on its root) takes no input.
    RefPtr<Node> badge = engine.gui->PushOverlay(*MakeDocument(u8"<Panel pointer-events=\"none\"><Label text=\"badge\"/></Panel>"));
    REQUIRE(badge);
    CHECK_FALSE(badge->IsHitTestVisible());
    engine.Frame();
    CHECK(engine.gui->ActiveInputRoot() == hud);
    engine.gui->RemoveOverlay(*badge);

    RefPtr<GuiDocument> empty = MakeDocument(u8"");
    CHECK_FALSE(engine.gui->PushOverlay(*empty)); // nothing to build
    engine.scenes.DestroyScene(level);
}

TEST_CASE("engine.gui: an editor's preview builds in the GUI's context, a sheet over it alone, and draws into the editor's target")
{
    rhi::null::NullDevice device{DefaultAllocator()}; // outlives the GUI that draws on it
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    Array<GuiDiagnostic> found;
    CHECK_FALSE(engine.gui->CreatePreview(u8"<NoSuchElement/>", {}, &found)); // nothing builds
    CHECK_FALSE(found.IsEmpty());

    RefPtr<SceneRoot> preview =
        engine.gui->CreatePreview(u8"<Panel><Panel class=\"title\" id=\"t\"/></Panel>", u8".title { width: 66px; height: 4px; }");
    REQUIRE(preview);
    CHECK(engine.gui->ScreenRoot()->ChildCount() == 3u); // the preview is not in a tier; the root holds only the guide, the stack and the overlays

    rhi::TextureHandle texture{};
    rhi::TextureViewHandle target{};
    REQUIRE(device.CreateTexture(rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8UnormSrgb, 320, 200), texture).IsOk());
    REQUIRE(device.CreateTextureView(texture, rhi::TextureViewDesc{}, target).IsOk());
    rhi::null::NullCommandEncoder encoder;
    const u64 passes = encoder.counters->Snapshot().renderPasses;
    engine.gui->RenderPreview(*preview, encoder, target, rhi::TextureFormat::RGBA8UnormSrgb, 320, 200, 0);
    CHECK(encoder.counters->Snapshot().renderPasses == passes + 1); // its own pass
    CHECK(preview->GetViewportSize().x == doctest::Approx(320.0f));
    Node* title = FindById(*preview, u8"t");
    REQUIRE(title != nullptr);
    CHECK(title->GetSize().x == doctest::Approx(66.0f)); // the sheet styled it

    preview = nullptr;
    device.DestroyTextureView(target);
    device.DestroyTexture(texture);
}

namespace
{
    // A null encoder that keeps the stencil attachment of each pass begun on it.
    struct StencilRecordingEncoder : rhi::null::NullCommandEncoder
    {
        Array<rhi::TextureViewHandle> stencils{DefaultAllocator()};
        rhi::RenderPassEncoder* BeginRenderPass(const rhi::RenderPassDesc& desc) override
        {
            stencils.PushBack(desc.depthStencilAttachment.HasValue() ? desc.depthStencilAttachment.Value().view : rhi::TextureViewHandle{});
            return NullCommandEncoder::BeginRenderPass(desc);
        }
    };
}

TEST_CASE("engine.gui: a preview draws with a stencil attachment, as the game's overlay does, one per size it draws at")
{
    rhi::null::NullDevice device{DefaultAllocator()};
    Engine engine;
    engine.gui->EnsureRenderReady(device, 2);
    RefPtr<SceneRoot> preview = engine.gui->CreatePreview(
        u8"<Panel width=\"200px\" height=\"100px\" overflow=\"hidden\" border-radius=\"20px\"><Panel width=\"300px\" height=\"150px\" background-color=\"#ff0000\"/></Panel>",
        {});
    REQUIRE(preview);
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle target{};
    REQUIRE(device.CreateTexture(rhi::TextureDesc::RenderTarget(rhi::TextureFormat::RGBA8UnormSrgb, 320, 200), texture).IsOk());
    REQUIRE(device.CreateTextureView(texture, rhi::TextureViewDesc{}, target).IsOk());

    StencilRecordingEncoder encoder;
    engine.gui->RenderPreview(*preview, encoder, target, rhi::TextureFormat::RGBA8UnormSrgb, 320, 200, 0);
    REQUIRE(encoder.stencils.Size() == 1u);
    const rhi::TextureViewHandle first = encoder.stencils[0];
    CHECK(first.IsValid()); // a rounded clip is then a stencil clip, not a square scissor

    engine.gui->RenderPreview(*preview, encoder, target, rhi::TextureFormat::RGBA8UnormSrgb, 320, 200, 1);
    CHECK(encoder.stencils[1] == first); // the same size keeps its attachment
    engine.gui->RenderPreview(*preview, encoder, target, rhi::TextureFormat::RGBA8UnormSrgb, 160, 100, 2);
    CHECK(encoder.stencils[2].IsValid());
    CHECK(encoder.stencils[2] != first); // another size has its own

    preview = nullptr;
    device.DestroyTextureView(target);
    device.DestroyTexture(texture);
}

TEST_CASE("engine.gui: a game's text draws in the default family with no sheet naming one, and a sheet still chooses its own")
{
    // The style applier gives text a font only where a family is declared. The GUI's own sheet
    // declares the default family on every tree's top elements, so a document's preview shows its
    // text.
    Engine engine;
    REQUIRE(engine.gui->Fonts() != nullptr);
    REQUIRE_FALSE(engine.gui->Fonts()->DefaultFontFamily().IsEmpty()); // the built-in font loaded
    RefPtr<SceneRoot> preview = engine.gui->CreatePreview(
        u8"<Panel flex-direction=\"column\" align-items=\"center\" padding=\"24\">"
        u8"<Label id=\"title\" text=\"New document\"/><Button id=\"ok\" text=\"OK\"/></Panel>");
    REQUIRE(preview);
    preview->SetViewportSize(Float2{800.0f, 500.0f});
    engine.gui->Styles().SetMediaContext(preview->GetMediaContext());
    engine.gui->Styles().ApplyTree(*preview);
    preview->UpdateLayout();
    Node* title = FindById(*preview, u8"title");
    Node* ok = FindById(*preview, u8"ok");
    REQUIRE(title != nullptr);
    REQUIRE(ok != nullptr); // width unchecked: a Button with no width fills its line, the Button's concern
    CHECK(title->GetSize().x > 0.0f); // its text measured
    CHECK(title->GetSize().y > 0.0f);
    CHECK(ok->GetSize().y > 0.0f);
    CHECK(Cast<UINode>(title)->GetTextStyle().FontFamily.AsView() == engine.gui->Fonts()->DefaultFontFamily());
}

TEST_CASE("engine.gui: a prompt names the game's binding with no host wiring, and follows a rebinding and the runtime named")
{
    Engine engine;
    const auto mapWith = [](u32 key)
    {
        foundation::input::InputMap map;
        foundation::input::ActionSet set;
        set.name = String(u8"Gameplay");
        foundation::input::Action deliver;
        deliver.name = String(u8"Deliver");
        foundation::input::Binding binding;
        binding.source = foundation::input::BindingSource::Key;
        binding.code = key;
        deliver.bindings.PushBack(binding);
        set.actions.PushBack(deliver);
        map.sets.PushBack(set);
        return map;
    };
    // The input subsystem's runtime by default.
    engine.input->SetMap(mapWith(static_cast<u32>(foundation::shell::KeyCode::E)));
    RefPtr<Prompt> prompt = MakeRef<Prompt>(DefaultAllocator());
    prompt->SetAction(String(u8"Deliver"));
    engine.gui->ScreenRoot()->AddChild(prompt.Get());
    engine.Frame();
    (void)engine.gui->ScreenRoot()->UpdateLayout();
    CHECK(engine.gui->PromptRuntime() == &engine.input->Runtime());
    CHECK(prompt->GetText() == StringView(u8"E"));

    // A rebinding (a map installed again) shows at the next frame.
    engine.input->SetMap(mapWith(static_cast<u32>(foundation::shell::KeyCode::F)));
    engine.Frame();
    (void)engine.gui->ScreenRoot()->UpdateLayout();
    CHECK(prompt->GetText() == StringView(u8"F"));

    // The runtime the host names (an application run's) replaces it.
    foundation::input::ActionRuntime game;
    game.SetMap(mapWith(static_cast<u32>(foundation::shell::KeyCode::G)));
    engine.gui->SetPromptRuntime(&game);
    engine.Frame();
    (void)engine.gui->ScreenRoot()->UpdateLayout();
    CHECK(prompt->GetText() == StringView(u8"G"));
    engine.gui->SetPromptRuntime(nullptr);
    engine.Frame();
}

TEST_CASE("engine.gui: a prompt follows the input subsystem's kind of input, the one a script's Input.describe reads")
{
    Engine engine;
    foundation::input::InputMap map;
    foundation::input::ActionSet set;
    set.name = String(u8"Gameplay");
    foundation::input::Action deliver;
    deliver.name = String(u8"Deliver");
    foundation::input::Binding key;
    key.source = foundation::input::BindingSource::Key;
    key.code = static_cast<u32>(foundation::shell::KeyCode::E);
    deliver.bindings.PushBack(key);
    foundation::input::Binding pad;
    pad.source = foundation::input::BindingSource::GamepadButton;
    pad.code = static_cast<u32>(foundation::shell::GamepadButton::South);
    deliver.bindings.PushBack(pad);
    set.actions.PushBack(deliver);
    map.sets.PushBack(set);
    engine.input->SetMap(map);
    RefPtr<Prompt> prompt = MakeRef<Prompt>(DefaultAllocator());
    prompt->SetAction(String(u8"Deliver"));
    engine.gui->ScreenRoot()->AddChild(prompt.Get());
    engine.Frame();
    (void)engine.gui->ScreenRoot()->UpdateLayout();
    CHECK(prompt->GetText() == StringView(u8"E")); // the pointer: the keyboard's control

    // A pad picked up, as the input subsystem tracks it (the GUI keeps no tracker of its own).
    engine.input->InputKinds().SetKind(foundation::input::InputKind::Pad);
    engine.Frame();
    (void)engine.gui->ScreenRoot()->UpdateLayout();
    CHECK(prompt->GetText() == StringView(u8"Pad South"));
    engine.input->InputKinds().SetKind(foundation::input::InputKind::Keyboard);
    engine.Frame();
    (void)engine.gui->ScreenRoot()->UpdateLayout();
    CHECK(prompt->GetText() == StringView(u8"E"));
}

TEST_CASE("engine.gui: the default loading screen is the logo over a bar and \"Loading\", on the overlay layer, its bar the player's to drive")
{
    constexpr StringView kSvg = u8R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 931 200"><rect width="931" height="200"/></svg>)";
    engine::gui::DefaultLoadingScreen screen = engine::gui::BuildDefaultLoadingScreen(DefaultAllocator(), kSvg);
    REQUIRE(screen.Root);
    REQUIRE(screen.Progress != nullptr);
    REQUIRE(screen.Root->ChildCount() == 3u); // the logo, the bar, the status
    CHECK(Cast<Image>(screen.Root->GetChildAt(0)) != nullptr);
    CHECK(screen.Root->GetChildAt(1) == screen.Progress);
    const Label* status = Cast<Label>(screen.Root->GetChildAt(2));
    REQUIRE(status != nullptr);
    CHECK(status->GetText() == StringView(u8"Loading"));
    screen.Progress->SetValue(0.5);
    CHECK(screen.Progress->GetValue() == doctest::Approx(0.5));

    // With no readable logo, only the bar and the status line.
    CHECK(engine::gui::BuildDefaultLoadingScreen(DefaultAllocator(), StringView{}).Root->ChildCount() == 2u);
    CHECK(engine::gui::BuildDefaultLoadingScreen(DefaultAllocator(), StringView(u8"not svg")).Root->ChildCount() == 2u);

    Engine engine;
    const usize before = engine.gui->OverlayCount();
    engine.gui->PushOverlay(*screen.Root);
    CHECK(engine.gui->OverlayCount() == before + 1);
    engine.gui->RemoveOverlay(*screen.Root);
    CHECK(engine.gui->OverlayCount() == before);
}

TEST_CASE("engine.gui: the touch guide shows the game's touch controls once a finger has touched the screen")
{
    Engine engine;
    engine.devices.touchPresent = true;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    foundation::input::InputMap map;
    foundation::input::ActionSet set;
    set.name = String(u8"Gameplay");
    {
        foundation::input::Action move;
        move.name = String(u8"Move");
        move.kind = foundation::input::ActionKind::Axis2D;
        foundation::input::Binding stick;
        stick.source = foundation::input::BindingSource::TouchStick;
        stick.regionW = 0.5f;
        move.bindings.PushBack(stick);
        set.actions.PushBack(Move(move));
        foundation::input::Action jump;
        jump.name = String(u8"Jump");
        foundation::input::Binding zone;
        zone.source = foundation::input::BindingSource::TouchButton;
        zone.regionX = 0.5f;
        zone.regionW = 0.5f;
        jump.bindings.PushBack(zone);
        set.actions.PushBack(Move(jump));
    }
    map.sets.PushBack(Move(set));
    engine.input->Runtime().SetMap(map);

    engine::gui::GuiTouchGuide* guide = engine.gui->TouchGuide();
    REQUIRE(guide != nullptr);
    CHECK(guide->GetParent() == engine.gui->ScreenRoot());
    CHECK(guide->GetParent()->GetChildAt(0) == guide); // beneath the screens and the overlays
    CHECK_FALSE(guide->IsHitTestVisible());
    // With no finger yet (a desktop player), nothing is shown.
    engine.Frame();
    CHECK(guide->ControlCount() == 0u);
    CHECK_FALSE(guide->IsVisible());
    // After a finger touches, both controls show, and they stay after it lifts.
    engine.devices.touch.Put(1, 600.0f, 300.0f);
    engine.Frame();
    CHECK(guide->ControlCount() == 2u);
    CHECK(guide->IsVisible());
    engine.devices.touch.points.Clear();
    engine.Frame();
    CHECK(guide->ControlCount() == 2u);
    // It covers the screen, and the Jump button's name is shown, sized by its button.
    CHECK(guide->GetSize().x == doctest::Approx(800.0f));
    CHECK(guide->GetSize().y == doctest::Approx(600.0f));
    bool jump = false;
    for (usize i = 0; i < guide->ChildCount(); ++i)
        if (const Label* label = Cast<Label>(guide->GetChildAt(i)); label != nullptr && label->GetText() == StringView(u8"Jump"))
            jump = label->IsVisible();
    CHECK(jump);
}

TEST_CASE("engine.gui: the touch guide shows after a tap that lands and lifts within one frame")
{
    Engine engine;
    engine.devices.touchPresent = true;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    foundation::input::InputMap map;
    foundation::input::ActionSet set;
    set.name = String(u8"Gameplay");
    foundation::input::Action jump;
    jump.name = String(u8"Jump");
    foundation::input::Binding zone;
    zone.source = foundation::input::BindingSource::TouchButton;
    zone.regionW = 1.0f;
    jump.bindings.PushBack(zone);
    set.actions.PushBack(Move(jump));
    map.sets.PushBack(Move(set));
    engine.input->Runtime().SetMap(map);

    engine::gui::GuiTouchGuide* guide = engine.gui->TouchGuide();
    REQUIRE(guide != nullptr);
    engine.Frame();
    CHECK(guide->ControlCount() == 0u);
    // A slow frame: the finger's down and up both arrive in it, so no finger is down when the GUI
    // looks, and the touch shows only in the frame's events.
    foundation::shell::InputEvent down;
    down.kind = foundation::shell::InputEventKind::TouchDown;
    down.touchId = 1;
    down.x = 0.5f;
    down.y = 0.5f;
    engine.devices.events.PushBack(down);
    foundation::shell::InputEvent up = down;
    up.kind = foundation::shell::InputEventKind::TouchUp;
    engine.devices.events.PushBack(up);
    engine.Frame();
    CHECK(guide->ControlCount() == 1u);
    CHECK(guide->IsVisible());
}

TEST_CASE("engine.gui: the GUI says it wants text input while a text field input reaches has the focus")
{
    Engine engine;
    engine.gui->ScreenRoot()->SetViewportSize(Float2{800.0f, 600.0f});
    RefPtr<UIWidget> form = MakeRef<UIWidget>(DefaultAllocator());
    RefPtr<TextField> name = MakeRef<TextField>(DefaultAllocator());
    name->SetSize(Float2{200.0f, 30.0f});
    form->AddChild(name.Get());
    REQUIRE(engine.gui->Screens()->Push(*form) != nullptr); // a pushed screen focuses its first field
    engine.Frame();
    CHECK(engine.gui->WantsTextInput()); // the editor's Game tab starts the window's text input when this is true
    engine.gui->ScreenRoot()->GetEventDispatcher()->SetFocusNode(nullptr);
    engine.Frame();
    CHECK_FALSE(engine.gui->WantsTextInput());
    engine.gui->ScreenRoot()->GetEventDispatcher()->SetFocusNode(name.Get());
    engine.Frame();
    CHECK(engine.gui->WantsTextInput());
}
