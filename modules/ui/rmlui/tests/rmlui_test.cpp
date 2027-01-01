#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/ui/game_ui.h"
#include "tests/fake_host.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <thread>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_ui_rmlui(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::ui;

namespace {

core::Result<std::unique_ptr<GameUi>> try_make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_ui_rmlui(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"rmlui"};
    auto created = registry.create<GameUi>(preference, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

// A menu with a button at a known place, a slider and a text field.
struct Fixture {
    tests::FakeHost host;
    std::unique_ptr<GameUi> ui;
    DocumentHandle menu;

    Fixture() {
        // A phone running the tests can point at its own copy of the font.
#if defined(_WIN32)
        const char* const font = nullptr;
#else
        const char* const font = std::getenv("DREAM_TEST_FONT");
#endif
        host.add_disk_file("assets:/fonts/lato.ttf", font != nullptr ? font : DREAM_TEST_FONT);
        host.files["assets:/ui/menu.rml"] = R"(<rml>
<head>
  <link type="text/rcss" href="../styles/menu.rcss"/>
  <title>Menu</title>
</head>
<body>
  <div id="score">0</div>
  <button id="play">Play</button>
  <input id="volume" type="range" min="0" max="1" step="0.1" value="0.5"/>
  <input id="name" type="text" value="Ann"/>
</body>
</rml>)";
        host.files["assets:/styles/menu.rcss"] = R"(
body { font-family: LatoLatin; font-size: 20px; color: #ffffff; width: 100%; height: 100%; }
#score { position: absolute; left: 10px; top: 10px; }
#play { display: block; position: absolute; left: 100px; top: 100px; width: 200px; height: 50px;
        background-color: #336699; }
#volume { position: absolute; left: 100px; top: 200px; width: 200px; height: 20px; }
#name { position: absolute; left: 100px; top: 300px; width: 200px; height: 30px; }
)";
        core::Result<std::unique_ptr<GameUi>> made = try_make();
        REQUIRE(made.has_value());
        ui = std::move(made).value();
        REQUIRE(ui->initialize(host).has_value());
        REQUIRE(ui->load_font("assets:/fonts/lato.ttf").has_value());
        core::Result<DocumentHandle> loaded = ui->load_document("assets:/ui/menu.rml");
        REQUIRE(loaded.has_value());
        menu = loaded.value();
    }

    void frame() {
        ui->update(FrameInfo{.size = {800, 600}, .delta_seconds = 1.0f / 60.0f});
    }

    void click(float x, float y) {
        ui->handle_event(platform::PointerMoved{x, y});
        ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Left, true});
        ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Left, false});
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "RmlUi draws a shown document with its font") {
    frame();
    CHECK(ui->render().commands.empty());
    CHECK_FALSE(ui->is_visible(menu));

    ui->show(menu);
    frame();
    const DrawList& list = ui->render();
    CHECK(list.premultiplied_alpha);
    REQUIRE_FALSE(list.commands.empty());
    CHECK_FALSE(host.live.empty());
    for (const DrawCommand& command : list.commands) {
        CHECK(command.first_index + command.index_count <= list.indices.size());
    }
    for (const std::uint32_t index : list.indices) {
        CHECK(index < list.vertices.size());
    }

    ui->hide(menu);
    frame();
    CHECK(ui->render().commands.empty());
}

TEST_CASE_FIXTURE(Fixture, "RmlUi spreads a document's background over the safe area's margins") {
    const auto lowest_x = [](const DrawList& list) {
        float lowest = 0.0f;
        for (const Vertex& vertex : list.vertices) {
            lowest = std::min(lowest, vertex.position.x);
        }
        return lowest;
    };
    host.files["assets:/ui/dim.rml"] = R"(<rml>
<head><title>Dim</title></head>
<body style="width: 100%; height: 100%; background-color: #00000080;"></body>
</rml>)";
    ui->show(menu);
    const FrameInfo with_margins{.size = {800, 600},
                                 .margins = Margins{.left = 40.0f, .right = 40.0f},
                                 .delta_seconds = 1.0f / 60.0f};

    // Without a background, nothing is drawn outside the area.
    ui->update(with_margins);
    CHECK(lowest_x(ui->render()) == 0.0f);

    // With one, the left band reaches the surface's edge, behind the document's own drawing.
    core::Result<DocumentHandle> dim = ui->load_document("assets:/ui/dim.rml");
    REQUIRE(dim.has_value());
    ui->show(dim.value());
    ui->update(with_margins);
    const DrawList& list = ui->render();
    CHECK(lowest_x(list) == -40.0f);
    REQUIRE_FALSE(list.commands.empty());
    CHECK(list.commands.front().texture == 0);
    CHECK(list.vertices[list.indices[list.commands.front().first_index]].color == 0x80000000U);
}

TEST_CASE_FIXTURE(Fixture, "RmlUi reports clicks and changes by element id") {
    ui->show(menu);
    frame();

    click(150.0f, 120.0f);
    CHECK(ui->wants_pointer());
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].kind == UiEvent::Kind::Click);
    CHECK(ui->events()[0].element_id == "play");
    CHECK(ui->events()[0].document == menu);

    // Events are only kept until the next update.
    frame();
    CHECK(ui->events().empty());

    // Clicking empty space reaches the body, which has no id.
    ui->handle_event(platform::PointerMoved{700.0f, 500.0f});
    CHECK_FALSE(ui->wants_pointer());
    click(700.0f, 500.0f);
    frame();
    CHECK(ui->events().empty());
}

TEST_CASE_FIXTURE(Fixture, "RmlUi sets values without reporting a change") {
    ui->show(menu);
    frame();
    CHECK(ui->set_value(menu, "volume", "0.8").has_value());
    CHECK(ui->set_value(menu, "name", "Bea").has_value());
    CHECK_FALSE(ui->set_value(menu, "missing", "1").has_value());
    frame();
    frame();
    CHECK(ui->events().empty());
    CHECK(std::stof(ui->value(menu, "volume").value()) == doctest::Approx(0.8f));
    CHECK(ui->value(menu, "name") == "Bea");
}

TEST_CASE_FIXTURE(Fixture, "RmlUi changes text, classes and reads values") {
    ui->show(menu);
    CHECK(ui->set_text(menu, "score", "42 <points>").has_value());
    CHECK(ui->set_class(menu, "play", "highlighted", true).has_value());
    CHECK_FALSE(ui->set_text(menu, "missing", "x").has_value());
    CHECK(ui->set_opacity(menu, "play", 0.25f));
    CHECK_FALSE(ui->set_opacity(menu, "missing", 0.25f));
    CHECK(std::stof(ui->value(menu, "volume").value()) == doctest::Approx(0.5f));
    CHECK(ui->value(menu, "name") == "Ann");
    CHECK_FALSE(ui->value(menu, "missing").has_value());
    frame();

    // Typing goes into a focused text field.
    click(150.0f, 315.0f);
    frame();
    CHECK(ui->wants_text());
    ui->handle_event(platform::KeyChanged{platform::Key::End, true});
    ui->handle_event(platform::TextEntered{"e"});
    frame();
    CHECK(ui->value(menu, "name") == "Anne");
}

TEST_CASE_FIXTURE(Fixture, "RmlUi refuses a second interface and missing files") {
    CHECK_FALSE(try_make().has_value());
    CHECK_FALSE(ui->load_document("assets:/ui/missing.rml").has_value());
    CHECK_FALSE(ui->load_font("assets:/fonts/missing.ttf").has_value());

    ui->close(menu);
    ui->close(menu);
    CHECK_FALSE(ui->is_visible(menu));
    CHECK_FALSE(ui->set_text(menu, "score", "1").has_value());
}

namespace {

// Accepts at the focused element, and returns the id of the element clicked.
std::string clicked(GameUi& ui, Fixture& fixture) {
    CHECK(ui.navigate(Navigation::Accept));
    fixture.frame();
    return ui.events().empty() ? std::string() : ui.events()[0].element_id;
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "RmlUi steps through a menu without a pointer") {
    CHECK_FALSE(ui->focus_first());
    CHECK_FALSE(ui->navigate(Navigation::Down));

    ui->show(menu);
    frame();
    // The first step focuses the first element that takes the focus, a button.
    CHECK(ui->navigate(Navigation::Down));
    CHECK(clicked(*ui, *this) == "play");

    // Down to the slider, which Left and Right change.
    CHECK(ui->navigate(Navigation::Down));
    CHECK(ui->navigate(Navigation::Right));
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].kind == UiEvent::Kind::Change);
    CHECK(ui->events()[0].element_id == "volume");
    CHECK(std::stof(ui->events()[0].value) == doctest::Approx(0.6f));

    // Down to the text field, which keeps typing but not the steps: nothing is below it, and Up
    // leaves it for the slider.
    CHECK(ui->navigate(Navigation::Down));
    frame();
    CHECK(ui->wants_text());
    CHECK_FALSE(ui->navigate(Navigation::Down));
    CHECK(ui->navigate(Navigation::Up));
    CHECK(ui->navigate(Navigation::Up));
    CHECK(clicked(*ui, *this) == "play");

    // Hidden, the menu has nothing to focus.
    ui->hide(menu);
    frame();
    CHECK_FALSE(ui->focus_first());
    CHECK_FALSE(ui->navigate(Navigation::Accept));
}

TEST_CASE_FIXTURE(Fixture, "RmlUi focuses a menu's first element on an arrow key or a gamepad") {
    host.files["assets:/ui/pause.rml"] = R"(<rml>
<head>
  <style>
    body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; }
    button { display: block; height: 40px; }
    #hidden_help { tab-index: none; }
  </style>
</head>
<body>
  <button id="hidden_help">Help</button>
  <button id="resume">Resume</button>
  <button id="quit" autofocus="">Quit</button>
</body>
</rml>)";
    core::Result<DocumentHandle> pause = ui->load_document("assets:/ui/pause.rml");
    REQUIRE(pause.has_value());

    // The frontmost visible document with something to focus, at the element marked autofocus.
    ui->show(menu);
    ui->show(pause.value());
    frame();
    CHECK(ui->focus_first());
    CHECK(clicked(*ui, *this) == "quit");
    CHECK(ui->focus_first());

    // Up skips the button the style sheet takes the focus from.
    CHECK(ui->navigate(Navigation::Up));
    CHECK_FALSE(ui->navigate(Navigation::Up));
    CHECK(clicked(*ui, *this) == "resume");

    // With the pause menu gone, an arrow key focuses the menu below, and is the interface's.
    ui->hide(pause.value());
    frame();
    CHECK(ui->handle_event(platform::KeyChanged{platform::Key::Down, true}));
    CHECK(ui->handle_event(platform::KeyChanged{platform::Key::Down, false}));
    CHECK(clicked(*ui, *this) == "play");
    // Then arrow keys step, and Enter clicks.
    ui->handle_event(platform::KeyChanged{platform::Key::Down, true});
    ui->handle_event(platform::KeyChanged{platform::Key::Down, false});
    ui->handle_event(platform::KeyChanged{platform::Key::Up, true});
    ui->handle_event(platform::KeyChanged{platform::Key::Up, false});
    ui->handle_event(platform::KeyChanged{platform::Key::Enter, true});
    ui->handle_event(platform::KeyChanged{platform::Key::Enter, false});
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].element_id == "play");
}

// A scrolling list: a 100 px box over 300 px of buttons, moved by a transform as menus are.
TEST_CASE_FIXTURE(Fixture, "RmlUi scrolls what doesn't fit by the wheel and by dragging") {
    host.files["assets:/ui/list.rml"] = R"(<rml><head><style>
body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; }
#list { display: block; position: absolute; left: 50%; top: 50%; width: 200px; max-height: 100px;
        overflow-x: hidden; overflow-y: auto; transform: translate(-50%, -50%); }
button { display: block; height: 100px; background-color: #336699; }
scrollbarvertical { width: 10px; }
</style></head><body><div id="list"><button id="one">1</button><button id="two">2</button><button id="three">3</button></div></body></rml>)";
    const core::Result<DocumentHandle> list = ui->load_document("assets:/ui/list.rml");
    REQUIRE(list.has_value());
    ui->show(list.value());
    frame();
    frame();
    // Clipped to the box, 250 to 350.
    bool drawn = false;
    for (const DrawCommand& command : ui->render().commands) {
        REQUIRE(command.clip.has_value());
        CHECK(command.clip->y == 250);
        CHECK(command.clip->height <= 100);
        drawn = true;
    }
    CHECK(drawn);

    const auto clicked = [&](float x, float y) {
        click(x, y);
        frame();
        std::string id;
        for (const UiEvent& event : ui->events()) {
            if (event.kind == UiEvent::Kind::Click) {
                id = event.element_id;
            }
        }
        frame();
        return id;
    };
    CHECK(clicked(380.0f, 300.0f) == "one");
    // What is scrolled out of sight isn't clicked.
    CHECK(clicked(380.0f, 400.0f).empty());

    // A finger dragging up shows what is below, and clicks nothing.
    ui->handle_event(platform::PointerMoved{380.0f, 340.0f});
    ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Left, true});
    ui->handle_event(platform::PointerMoved{380.0f, 300.0f});
    ui->handle_event(platform::PointerMoved{380.0f, 240.0f});
    ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Left, false});
    frame();
    CHECK(ui->events().empty());
    frame();
    CHECK(clicked(380.0f, 300.0f) == "two");

    // The wheel scrolls smoothly, by the clock.
    std::string reached;
    for (int turn = 0; turn < 100 && reached != "three"; ++turn) {
        ui->handle_event(platform::PointerWheel{0.0f, -3.0f});
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        frame();
        reached = clicked(380.0f, 300.0f);
    }
    CHECK(reached == "three");
}

TEST_CASE_FIXTURE(Fixture, "RmlUi draws a box with a shadow around it, wherever the box goes") {
    host.files["assets:/ui/shadow.rml"] = R"(<rml><head><style>
body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; }
div { display: block; position: absolute; left: 100px; top: 100px; width: 200px; height: 100px;
      background-color: #336699; }
#hard { box-shadow: #000000 10px 20px 0px 0px; }
#soft { top: 300px; box-shadow: #000000 0px 0px 10px 0px; }
#turned { left: 500px; transform: rotate(90deg); box-shadow: #000000 0px 50px 0px 0px; }
</style></head><body><div id="hard"></div><div id="soft"></div><div id="turned"></div></body></rml>)";
    const core::Result<DocumentHandle> shown = ui->load_document("assets:/ui/shadow.rml");
    REQUIRE(shown.has_value());
    ui->show(shown.value());
    frame();
    // The first drawing makes the shadows, and the next ones keep them.
    for (int times = 0; times < 2; ++times) {
        const DrawList& list = ui->render();
        // How much covers a pixel, from the last triangle over it, and that triangle's color.
        const auto color_at = [&](float x, float y) {
            std::uint32_t color = 0;
            for (const DrawCommand& command : list.commands) {
                CHECK(command.texture == 0);
                for (std::uint32_t i = 0; i + 2 < command.index_count; i += 3) {
                    const auto corner = [&](std::uint32_t which) -> const Vertex& {
                        return list.vertices[list.indices[command.first_index + i + which]];
                    };
                    const auto side = [&](const Vertex& a, const Vertex& b) {
                        const core::Vec2 from = a.position + command.translation;
                        const core::Vec2 to = b.position + command.translation;
                        return (to.x - from.x) * (y - from.y) - (to.y - from.y) * (x - from.x);
                    };
                    const float one = side(corner(0), corner(1));
                    const float two = side(corner(1), corner(2));
                    const float three = side(corner(2), corner(0));
                    if ((one > 0 && two > 0 && three > 0) || (one < 0 && two < 0 && three < 0)) {
                        color = corner(0).color;
                    }
                }
            }
            return color;
        };
        constexpr std::uint32_t k_box = 0xff996633u;
        constexpr std::uint32_t k_shadow = 0xff000000u;
        CHECK(color_at(150.3f, 150.6f) == k_box);
        CHECK(color_at(299.3f, 199.6f) == k_box);
        CHECK(color_at(305.3f, 150.6f) == k_shadow);
        CHECK(color_at(150.3f, 215.6f) == k_shadow);
        CHECK(color_at(105.3f, 215.6f) == 0);
        // Nothing where RmlUi drew it first, at the screen's corner.
        CHECK(color_at(20.3f, 20.6f) == 0);
        // Fading out from the box, and gone past its radius.
        CHECK(color_at(150.3f, 350.6f) == k_box);
        CHECK((color_at(150.3f, 401.6f) >> 24) > 64);
        CHECK(color_at(150.3f, 411.6f) == 0);
        // Turned a quarter, the shadow below the box is to its left.
        CHECK(color_at(600.3f, 60.6f) == k_box);
        CHECK(color_at(530.3f, 150.6f) == k_shadow);
        CHECK(color_at(670.3f, 150.6f) == 0);
    }
}

TEST_CASE_FIXTURE(Fixture, "RmlUi keeps a box's size where its shadow is larger than the screen") {
    // On this screen of 800 by 600, the first shadow is too wide and the second too tall.
    host.files["assets:/ui/large.rml"] = R"(<rml><head><style>
body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; }
div { display: block; position: absolute; box-shadow: #000000 0px 0px 40px 0px; }
#wide { left: 20px; top: 200px; width: 760px; height: 100px; background-color: #336699; }
#tall { left: 300px; top: 10px; width: 100px; height: 580px; background-color: #996633; }
</style></head><body><div id="wide"></div><div id="tall"></div></body></rml>)";
    const core::Result<DocumentHandle> shown = ui->load_document("assets:/ui/large.rml");
    REQUIRE(shown.has_value());
    ui->show(shown.value());
    frame();
    // The first drawing makes the shadows, and the next ones keep them.
    for (int times = 0; times < 2; ++times) {
        const DrawList& list = ui->render();
        const auto check_box = [&](std::uint32_t color, core::Vec2 top_left,
                                   core::Vec2 bottom_right) {
            core::Vec2 low{10000.0f, 10000.0f};
            core::Vec2 high{-10000.0f, -10000.0f};
            for (const DrawCommand& command : list.commands) {
                for (std::uint32_t i = 0; i < command.index_count; ++i) {
                    const Vertex& vertex = list.vertices[list.indices[command.first_index + i]];
                    if (vertex.color == color) {
                        const core::Vec2 at = vertex.position + command.translation;
                        low = core::Vec2{std::min(low.x, at.x), std::min(low.y, at.y)};
                        high = core::Vec2{std::max(high.x, at.x), std::max(high.y, at.y)};
                    }
                }
            }
            CHECK(low.x == doctest::Approx(top_left.x));
            CHECK(low.y == doctest::Approx(top_left.y));
            CHECK(high.x == doctest::Approx(bottom_right.x));
            CHECK(high.y == doctest::Approx(bottom_right.y));
        };
        check_box(0xff996633u, core::Vec2{20.0f, 200.0f}, core::Vec2{780.0f, 300.0f});
        check_box(0xff336699u, core::Vec2{300.0f, 10.0f}, core::Vec2{400.0f, 590.0f});
    }
}

TEST_CASE_FIXTURE(Fixture, "RmlUi grows text sized in em, not in pixels") {
    host.files["assets:/ui/sizes.rml"] = R"(<rml><head><style>
body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; }
div { display: block; position: absolute; left: 0px; top: 0px; background-color: #ffffff; }
#em { width: 10em; height: 2em; }
</style></head><body><div id="em"></div></body></rml>)";
    const auto right = [&] {
        float most = 0.0f;
        const DrawList& list = ui->render();
        for (const DrawCommand& command : list.commands) {
            for (std::uint32_t i = 0; i < command.index_count; ++i) {
                most =
                    std::max(most, list.vertices[list.indices[command.first_index + i]].position.x +
                                       command.translation.x);
            }
        }
        return most;
    };
    const core::Result<DocumentHandle> sizes = ui->load_document("assets:/ui/sizes.rml");
    REQUIRE(sizes.has_value());
    ui->show(sizes.value());
    frame();
    CHECK(right() == doctest::Approx(200.0f));
    ui->set_text_scale(1.5f);
    frame();
    CHECK(right() == doctest::Approx(300.0f));
    ui->set_text_scale(2.0f);
    frame();
    CHECK(right() == doctest::Approx(400.0f));
    ui->set_text_scale(1.0f);
    frame();
    CHECK(right() == doctest::Approx(200.0f));

    // Documents loaded later are sized too.
    ui->hide(sizes.value());
    ui->set_text_scale(2.0f);
    const core::Result<DocumentHandle> later = ui->load_document("assets:/ui/sizes.rml");
    REQUIRE(later.has_value());
    ui->show(later.value());
    frame();
    CHECK(right() == doctest::Approx(400.0f));
}

namespace {

// The engine's settings menu on a screen, stepping its text size as runtime::SettingsMenu does.
struct TextSizeMenu : Fixture {
    static constexpr std::array<float, 4> k_scales{1.0f, 1.25f, 1.5f, 2.0f};

    FrameInfo info;
    DocumentHandle settings;
    std::size_t step = 0;
    // What the last tap clicked, by id.
    std::string clicked;

    // Whether the source tree is here to read the menu from, unlike on a phone running the tests.
    bool open(platform::SurfaceSize size, float scale, bool few_rows) {
        host.add_disk_file("assets:/dream/settings_menu.rml", DREAM_TEST_MENU "/settings_menu.rml");
        host.add_disk_file("assets:/dream/settings_menu.rcss",
                           DREAM_TEST_MENU "/settings_menu.rcss");
        if (host.files["assets:/dream/settings_menu.rml"].empty()) {
            return false;
        }
        info = FrameInfo{.size = size, .delta_seconds = 1.0f / 60.0f, .display_scale = scale};
        const core::Result<DocumentHandle> loaded =
            ui->load_document("assets:/dream/settings_menu.rml");
        REQUIRE(loaded.has_value());
        settings = loaded.value();
        // The rows a phone hides.
        std::vector<std::string> hidden{"dream_display_row", "dream_resolution_row"};
        if (few_rows) {
            hidden.insert(hidden.end(),
                          {"dream_vsync_row", "dream_quality_row", "dream_frame_limit_row",
                           "dream_music_row", "dream_effects_row", "dream_interface_row",
                           "dream_color_vision_row", "dream_color_strength_row",
                           "dream_analytics_row", "dream_crash_reports_row",
                           "dream_personalized_ads_row", "dream_controls"});
        }
        for (const std::string& row : hidden) {
            REQUIRE(ui->set_class(settings, row, "dream_hidden", true).has_value());
        }
        ui->show(settings);
        draw();
        draw();
        return true;
    }

    void draw() {
        ui->update(info);
        (void)ui->render();
    }

    void drag(float x, float from, float to) {
        ui->handle_event(platform::PointerMoved{x, from});
        ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Left, true});
        ui->handle_event(platform::PointerMoved{x, to});
        ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Left, false});
        draw();
        draw();
    }

    // Returns whether the tap changed the text size.
    bool tap(float x, float y) {
        click(x, y);
        ui->update(info);
        clicked.clear();
        for (const UiEvent& event : ui->events()) {
            if (event.kind != UiEvent::Kind::Click) {
                continue;
            }
            clicked = event.element_id;
        }
        const bool text_size = clicked == "dream_text_size" || clicked == "dream_text_size_row";
        if (text_size) {
            CHECK(ui->hold_in_place(settings, "dream_text_size_row"));
            step = (step + 1) % k_scales.size();
            ui->set_text_scale(k_scales[step]);
            REQUIRE(ui->set_text(settings, "dream_text_size", "150%").has_value());
            REQUIRE(
                ui->set_class(settings, "dream_panel", "dream_large_text", step != 0).has_value());
            draw();
            draw();
        }
        return text_size;
    }
};

} // namespace

TEST_CASE("Tapping one place goes through every text size of the settings menu") {
    struct Screen {
        platform::SurfaceSize size;
        float scale;
    };
    // An iPhone on its side and upright, and a tablet, where the menu fits.
    for (const Screen& screen :
         {Screen{{2622, 1206}, 3.0f}, Screen{{1206, 2622}, 3.0f}, Screen{{2048, 2732}, 2.0f}}) {
        for (const bool few_rows : {false, true}) {
            CAPTURE(screen.size.width);
            CAPTURE(few_rows);
            const float middle = static_cast<float>(screen.size.width) * 0.5f;
            const auto height = static_cast<float>(screen.size.height);
            TextSizeMenu menu;
            if (!menu.open(screen.size, screen.scale, few_rows)) {
                return;
            }
            // Taps one place through all the sizes twice, which leaves the menu as it was.
            // Returns whether the text size's row was there.
            const auto tap_through = [&](float x, float y) {
                CAPTURE(x);
                CAPTURE(y);
                if (!menu.tap(x, y)) {
                    return false;
                }
                for (int tap = 1; tap < 8; ++tap) {
                    CAPTURE(tap);
                    const bool found_again = menu.tap(x, y);
                    CHECK(found_again);
                    if (!found_again) {
                        break;
                    }
                }
                return true;
            };
            int places = 0;
            // With the menu scrolled from its top to its end.
            for (int drags = 0; drags < 4; ++drags) {
                CAPTURE(drags);
                // Where every size has the button, then the row's name.
                const float button = middle + 90.0f * screen.scale;
                const float name = middle - 110.0f * screen.scale;
                for (float y = 4.0f * screen.scale; y < height; y += 20.0f * screen.scale) {
                    if (!tap_through(button, y)) {
                        continue;
                    }
                    ++places;
                    for (float down = 3.0f; down < 32.0f; down += 9.0f) {
                        (void)tap_through(button, y + down * screen.scale);
                        (void)tap_through(name, y + down * screen.scale);
                    }
                    break;
                }
                // From the panel's edge, beside the rows.
                menu.drag(middle - 160.0f * screen.scale, height * 0.6f,
                          height * 0.6f - 140.0f * screen.scale);
            }
            CHECK(places > 0);
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "RmlUi holds an element in place only inside a box that scrolls") {
    ui->show(menu);
    frame();
    CHECK_FALSE(ui->hold_in_place(menu, "play"));
    CHECK_FALSE(ui->hold_in_place(menu, "missing"));
}

TEST_CASE_FIXTURE(Fixture, "RmlUi lets the pointer through pointer-events: none") {
    host.files["assets:/ui/over.rml"] = R"(<rml><head><style>
body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; pointer-events: none; }
div { display: block; position: absolute; left: 0px; top: 0px; width: 100%; height: 100%; }
</style></head><body><div id="cover"></div></body></rml>)";
    ui->show(menu);
    const core::Result<DocumentHandle> over = ui->load_document("assets:/ui/over.rml");
    REQUIRE(over.has_value());
    ui->show(over.value());
    frame();
    click(700.0f, 500.0f);
    CHECK_FALSE(ui->wants_pointer());
}

TEST_CASE_FIXTURE(Fixture, "RmlUi says which text field has the focus") {
    ui->show(menu);
    frame();
    CHECK_FALSE(ui->text_field().has_value());
    CHECK_FALSE(ui->focus(menu, "missing"));
    REQUIRE(ui->focus(menu, "name"));
    frame();
    std::optional<TextField> field = ui->text_field();
    REQUIRE(field.has_value());
    CHECK(field->document == menu);
    CHECK(field->element_id == "name");
    CHECK(field->input.kind == platform::TextInput::Kind::Text);
    CHECK(field->input.area.x == 100);
    CHECK(field->input.area.y == 300);
    CHECK(field->input.area.width == 200);
    CHECK(field->input.area.height == 30);

    // Enter sends the field.
    ui->handle_event(platform::KeyChanged{platform::Key::Enter, true});
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].kind == UiEvent::Kind::Submit);
    CHECK(ui->events()[0].element_id == "name");

    ui->clear_focus();
    CHECK_FALSE(ui->wants_text());
    CHECK_FALSE(ui->text_field().has_value());
}

// As the engine's on-screen keyboard does with a gamepad (ADR 0104).
TEST_CASE_FIXTURE(Fixture, "Keys in a document in front type in a field of another") {
    host.files["assets:/ui/keys.rml"] = R"(<rml>
<head><style>
body { font-family: LatoLatin; font-size: 20px; width: 100%; height: 100%; z-index: 1000;
       pointer-events: none; }
button { display: block; position: absolute; top: 250px; width: 100px; height: 150px;
         pointer-events: auto; }
#key_1 { left: 100px; }
#key_2 { left: 220px; }
</style></head>
<body><button id="key_1" value="&quot; A">a</button><button id="key_2">b</button></body>
</rml>)";
    const DocumentHandle keys = ui->load_document("assets:/ui/keys.rml").value();
    CHECK(ui->value(keys, "key_1") == "\" A");
    ui->show(menu);
    ui->show(keys);
    REQUIRE(ui->focus(keys, "key_1"));
    frame();
    CHECK_FALSE(ui->text_field().has_value());

    // Typing gives the field the focus for a moment.
    REQUIRE(ui->focus(menu, "name"));
    ui->handle_event(platform::TextEntered{"e"});
    REQUIRE(ui->focus(keys, "key_1"));
    frame();
    CHECK(ui->value(menu, "name") == "Anne");

    // The keys are still stepped through, and clicked.
    CHECK(ui->navigate(Navigation::Right));
    CHECK(ui->navigate(Navigation::Accept));
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].element_id == "key_2");

    // They stay in front of the field's document, so a pointer presses them over the field.
    REQUIRE(ui->focus(menu, "name"));
    frame();
    click(150.0f, 315.0f);
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].element_id == "key_1");
}

TEST_CASE_FIXTURE(Fixture, "RmlUi runs lines right to left when the language does") {
    host.files["assets:/ui/line.rml"] = R"(<rml>
<head><style>body { font-family: LatoLatin; font-size: 20px; color: #ffffff; width: 100%; }
#line { display: block; text-align: left; } .dream_rtl #line { text-align: right; }</style></head>
<body><div id="line">W!</div></body>
</rml>)";
    ui->close(menu);
    const DocumentHandle document = ui->load_document("assets:/ui/line.rml").value();
    ui->show(document);
    // The left edges of the line's characters, as drawn, and how far apart the two are.
    const auto edges = [&] {
        frame();
        const DrawList& list = ui->render();
        REQUIRE(list.vertices.size() == 8);
        REQUIRE(list.commands.size() == 1);
        const auto left = [&](std::size_t first) {
            float x = list.vertices[first].position.x;
            for (std::size_t index = first; index < first + 4; ++index) {
                x = std::min(x, list.vertices[index].position.x);
            }
            return x + list.commands[0].translation.x;
        };
        return std::pair{left(0), left(4)};
    };
    const auto [first, second] = edges();
    CHECK(first < 5.0f);
    // The W, then the narrow mark.
    CHECK(second - first > 12.0f);

    // Aligned right through the class, with the mark to the W's left.
    ui->set_right_to_left(true);
    const auto [mark, letter] = edges();
    CHECK(mark > 700.0f);
    CHECK(letter - mark < 12.0f);

    ui->set_right_to_left(false);
    CHECK(edges() == std::pair{first, second});
}
