#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/ui/game_ui.h"
#include "tests/fake_host.h"

#include <doctest/doctest.h>

#include <cstdlib>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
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
