#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/ui/game_ui.h"
#include "tests/fake_host.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_ui_markup(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::ui;

namespace {

core::Result<std::unique_ptr<GameUi>> try_make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_ui_markup(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"markup"};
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

TEST_CASE_FIXTURE(Fixture, "markup draws a shown document with its font") {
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

TEST_CASE_FIXTURE(Fixture, "markup reports clicks and changes by element id") {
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

TEST_CASE_FIXTURE(Fixture, "markup sets values without reporting a change") {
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

TEST_CASE_FIXTURE(Fixture, "markup changes text, classes and reads values") {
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

TEST_CASE_FIXTURE(Fixture, "markup allows several interfaces and refuses missing files") {
    core::Result<std::unique_ptr<GameUi>> second = try_make();
    REQUIRE(second.has_value());
    tests::FakeHost other_host;
    CHECK(second.value()->initialize(other_host).has_value());
    CHECK_FALSE(ui->load_document("assets:/ui/missing.rml").has_value());
    CHECK_FALSE(ui->load_font("assets:/fonts/missing.ttf").has_value());

    ui->close(menu);
    ui->close(menu);
    CHECK_FALSE(ui->is_visible(menu));
    CHECK_FALSE(ui->set_text(menu, "score", "1").has_value());
}

TEST_CASE_FIXTURE(Fixture, "markup reports slider and checkbox changes") {
    ui->show(menu);
    frame();
    // The slider spans x = 100 to 300; without styles for its parts, its bar is as wide as it is
    // tall, 20 pixels.
    click(290.0f, 210.0f);
    frame();
    bool changed = false;
    for (const UiEvent& event : ui->events()) {
        changed = changed || (event.kind == UiEvent::Kind::Change && event.element_id == "volume");
    }
    CHECK(changed);
    CHECK(std::stof(ui->value(menu, "volume").value()) == doctest::Approx(1.0f));
}

TEST_CASE_FIXTURE(Fixture, "markup takes taps as clicks") {
    ui->show(menu);
    frame();
    ui->handle_event(platform::PointerMoved{150.0f, 120.0f});
    ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Touch, true});
    ui->handle_event(platform::PointerButtonChanged{platform::PointerButton::Touch, false});
    frame();
    REQUIRE(ui->events().size() == 1);
    CHECK(ui->events()[0].element_id == "play");
}

// A scrolling list: a 100 px box over 300 px of buttons, moved by a transform as menus are.
TEST_CASE_FIXTURE(Fixture, "markup scrolls what doesn't fit by the wheel and by dragging") {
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

    for (int turn = 0; turn < 10; ++turn) {
        ui->handle_event(platform::PointerWheel{0.0f, -3.0f});
        for (int settle = 0; settle < 30; ++settle) {
            frame();
        }
    }
    CHECK(clicked(380.0f, 300.0f) == "three");
}

TEST_CASE_FIXTURE(Fixture, "markup grows text sized in em, not in pixels") {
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

TEST_CASE_FIXTURE(Fixture, "markup lets the pointer through pointer-events: none") {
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

TEST_CASE_FIXTURE(Fixture, "markup says which text field has the focus") {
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
