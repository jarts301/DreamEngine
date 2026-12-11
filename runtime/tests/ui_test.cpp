#include "dream/runtime/ui.h"

#include "dream/runtime/app.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

const core::Config k_config = core::Config::parse("[app]\nmax_fps = 0").value();

// A renderer inside an App that is never run, so frames are recorded by hand.
struct UiFixture {
    FakeState platform;
    FakeDeviceState device;
    FakeRendererState drawn;
    App app;
    Renderer renderer;

    explicit UiFixture(const core::Config& config = k_config)
        : app(std::make_unique<FakePlatform>(platform), config,
              std::make_unique<FakeDevice>(device)) {
        platform.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        REQUIRE(renderer.initialize(app, std::make_unique<FakeRenderer>(drawn)).has_value());
    }

    // Records one frame of an empty world and returns the game's interface layer, as the
    // renderer module was given it.
    FakeUiLayer frame() {
        rhi::CommandList* const commands = app.device()->begin_frame().value();
        REQUIRE(commands != nullptr);
        const World world;
        renderer.render(world, *commands, platform::SurfaceSize{800, 600});
        REQUIRE(app.device()->end_frame().has_value());
        REQUIRE_FALSE(drawn.frames.empty());
        REQUIRE(drawn.frames.back().ui_layers.size() == static_cast<std::size_t>(UiLayer::Count));
        return drawn.frames.back().ui_layers[static_cast<std::size_t>(UiLayer::Game)];
    }
};

// One quad per command.
ui::DrawList quads(std::vector<ui::DrawCommand> commands, bool premultiplied = false) {
    ui::DrawList list;
    list.premultiplied_alpha = premultiplied;
    for (ui::DrawCommand& command : commands) {
        const auto base = static_cast<std::uint32_t>(list.vertices.size());
        list.vertices.resize(list.vertices.size() + 4);
        command.first_index = static_cast<std::uint32_t>(list.indices.size());
        command.index_count = 6;
        for (const std::uint32_t index : {0u, 1u, 2u, 2u, 1u, 3u}) {
            list.indices.push_back(base + index);
        }
        list.commands.push_back(command);
    }
    return list;
}

class FakeDebugUi final : public debug_ui::DebugUi {
public:
    core::Result<void> initialize(ui::Host& given) override {
        host = &given;
        return {};
    }
    bool handle_event(const platform::Event& event) override {
        events.push_back(event);
        return true;
    }
    void begin_frame(const ui::FrameInfo& info) override {
        frame = info;
    }
    bool begin_window(std::string_view, bool*) override {
        return true;
    }
    void end_window() override {}
    void text(std::string_view) override {}
    bool button(std::string_view) override {
        return false;
    }
    bool checkbox(std::string_view, bool&) override {
        return false;
    }
    bool slider(std::string_view, float&, float, float) override {
        return false;
    }
    bool slider(std::string_view, int&, int, int) override {
        return false;
    }
    void plot(std::string_view, std::span<const float>, float, float) override {}
    void separator() override {}
    void same_line() override {}
    const ui::DrawList& end_frame() override {
        return list;
    }
    bool wants_pointer() const override {
        return true;
    }
    bool wants_keyboard() const override {
        return typing;
    }
    bool wants_text() const override {
        return typing;
    }

    ui::Host* host = nullptr;
    bool typing = false;
    std::vector<platform::Event> events;
    ui::FrameInfo frame;
    ui::DrawList list = quads({ui::DrawCommand{}});
};

class FakeGameUi final : public ui::GameUi {
public:
    core::Result<void> initialize(ui::Host& given) override {
        host = &given;
        return {};
    }
    core::Result<void> load_font(std::string_view) override {
        return {};
    }
    core::Result<ui::DocumentHandle> load_document(std::string_view) override {
        return ui::DocumentHandle{.index = 0, .generation = 1};
    }
    void show(ui::DocumentHandle) override {}
    void hide(ui::DocumentHandle) override {}
    void close(ui::DocumentHandle) override {}
    bool is_visible(ui::DocumentHandle) const override {
        return true;
    }
    core::Result<void> set_text(ui::DocumentHandle, std::string_view, std::string_view) override {
        return {};
    }
    core::Result<void> set_class(ui::DocumentHandle, std::string_view, std::string_view,
                                 bool) override {
        return {};
    }
    std::optional<std::string> value(ui::DocumentHandle, std::string_view) const override {
        return std::nullopt;
    }
    core::Result<void> set_value(ui::DocumentHandle, std::string_view, std::string_view) override {
        return {};
    }
    bool handle_event(const platform::Event& event) override {
        ++events_seen;
        if (const auto* moved = std::get_if<platform::PointerMoved>(&event)) {
            pointer = *moved;
        }
        return false;
    }
    bool navigate(ui::Navigation step) override {
        steps.push_back(step);
        return true;
    }
    bool focus_first() override {
        ++focus_searches;
        return false;
    }
    void update(const ui::FrameInfo& info) override {
        frame = info;
        ++updates;
    }
    std::span<const ui::UiEvent> events() const override {
        return pending;
    }
    bool wants_pointer() const override {
        return false;
    }
    bool wants_text() const override {
        return typing;
    }
    const ui::DrawList& render() override {
        return list;
    }
    core::Result<void> load_fallback_font(std::string_view path) override {
        fallback_fonts.emplace_back(path);
        return {};
    }
    void set_translator(std::function<std::string(std::string_view)> translate) override {
        translator = std::move(translate);
    }
    // Translates the one key each document has.
    void translate_documents() override {
        shown = translator ? translator("menu.start") : std::string();
    }

    std::function<std::string(std::string_view)> translator;
    std::string shown;
    std::vector<std::string> fallback_fonts;
    ui::Host* host = nullptr;
    ui::FrameInfo frame;
    platform::PointerMoved pointer;
    int events_seen = 0;
    int updates = 0;
    int focus_searches = 0;
    std::vector<ui::Navigation> steps;
    bool typing = false;
    std::vector<ui::UiEvent> pending;
    ui::DrawList list = quads({ui::DrawCommand{}}, true);
};

} // namespace

TEST_CASE_FIXTURE(UiFixture, "Renderer draws interface layers with their textures and clips") {
    const std::vector<std::byte> pixels(2 * 2 * 4);
    const ui::TextureId texture =
        renderer.ui_host().create_texture(2, 2, pixels, ui::TextureKind::Coverage).value();
    CHECK(texture != 0);

    renderer.set_ui_layer(UiLayer::Game,
                          quads({ui::DrawCommand{.texture = texture,
                                                 .clip = ui::ClipRect{10, 20, 30, 40}},
                                 ui::DrawCommand{}}));
    const FakeUiLayer layer = frame();
    CHECK(renderer.last_ui_command_count() == 2);
    REQUIRE(layer.commands.size() == 2);
    REQUIRE(layer.commands[0].clip.has_value());
    CHECK(layer.commands[0].clip->x == 10);
    CHECK(layer.commands[0].clip->height == 40);
    CHECK(layer.commands[1].first_index == 6);
    // The id becomes the texture the host made for it, and none for no texture.
    CHECK(layer.textures[0].is_valid());
    CHECK_FALSE(layer.textures[1].is_valid());

    // Layers stay until replaced or cleared.
    CHECK(frame().commands.size() == 2);
    renderer.clear_ui_layer(UiLayer::Game);
    CHECK(frame().commands.empty());
    CHECK(renderer.last_ui_command_count() == 0);
}

TEST_CASE_FIXTURE(UiFixture, "Renderer releases interface textures only when asked") {
    const std::vector<std::byte> pixels(4);
    const ui::TextureId texture =
        renderer.ui_host().create_texture(1, 1, pixels, ui::TextureKind::Color).value();
    renderer.set_ui_layer(UiLayer::Game, quads({ui::DrawCommand{.texture = texture}}));
    const rhi::TextureHandle before = frame().textures.at(0);
    CHECK(before.is_valid());

    renderer.ui_host().release_texture(texture);
    CHECK(frame().textures.at(0) == before);
    renderer.release_ui_textures();
    CHECK_FALSE(frame().textures.at(0).is_valid());
}

TEST_CASE_FIXTURE(UiFixture, "Renderer reports interface files and images that can't be read") {
    CHECK_FALSE(renderer.ui_host().read_file("assets:/missing.rml").has_value());
    CHECK_FALSE(renderer.ui_host().load_texture("assets:/missing.png", true).has_value());
}

TEST_CASE_FIXTURE(UiFixture, "DebugOverlay passes input on and draws over the game") {
    auto backend = std::make_unique<FakeDebugUi>();
    FakeDebugUi& tools = *backend;
    {
        DebugOverlay overlay;
        REQUIRE(overlay.initialize(app, renderer, std::move(backend)).has_value());
        CHECK(tools.host == &renderer.ui_host());

        renderer.set_ui_layer(UiLayer::Game, quads({ui::DrawCommand{}}));
        platform.display_scale = 2.0f;
        overlay.begin_frame(app, 0.5f).text("hello");
        overlay.end_frame();
        CHECK(tools.frame.display_scale == doctest::Approx(2.0f));
        CHECK(tools.frame.delta_seconds == doctest::Approx(0.5f));
        frame();
        CHECK(renderer.last_ui_command_count() == 2);

        app.events().publish(platform::PointerMoved{1.0f, 2.0f});
        app.events().publish(platform::QuitRequested{});
        CHECK(tools.events.size() == 1);
        CHECK(overlay.wants_pointer());

        overlay.set_visible(false);
        app.events().publish(platform::PointerMoved{1.0f, 2.0f});
        CHECK(tools.events.size() == 1);
        CHECK_FALSE(overlay.wants_pointer());
        overlay.begin_frame(app, 0.5f);
        overlay.end_frame();
        frame();
        CHECK(renderer.last_ui_command_count() == 1);
    }
    // Gone with the overlay.
    renderer.clear_ui_layer(UiLayer::Game);
    frame();
    CHECK(renderer.last_ui_command_count() == 0);
}

TEST_CASE_FIXTURE(UiFixture, "DebugOverlay turns text input on while a field is typed in") {
    auto backend = std::make_unique<FakeDebugUi>();
    FakeDebugUi& tools = *backend;
    DebugOverlay overlay;
    REQUIRE(overlay.initialize(app, renderer, std::move(backend)).has_value());
    overlay.begin_frame(app, 0.016f);
    overlay.end_frame();
    CHECK_FALSE(platform.text_input);

    tools.typing = true;
    overlay.begin_frame(app, 0.016f);
    overlay.end_frame();
    CHECK(platform.text_input);
    CHECK(overlay.wants_keyboard());

    // Hidden tools take no typing.
    overlay.set_visible(false);
    overlay.begin_frame(app, 0.016f);
    overlay.end_frame();
    CHECK_FALSE(platform.text_input);
}

TEST_CASE_FIXTURE(UiFixture, "UserInterface publishes events and turns text input on and off") {
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    UserInterface interface;
    REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());

    std::vector<std::string> heard;
    const Subscription subscription = app.events().subscribe<UiEventPublished>(
        [&](const UiEventPublished& published) { heard.push_back(published.event.element_id); });

    game_ui.pending.push_back(ui::UiEvent{.element_id = "play"});
    game_ui.typing = true;
    interface.update(app, 0.016f);
    CHECK(heard == std::vector<std::string>{"play"});
    CHECK(platform.text_input);
    CHECK(game_ui.updates == 1);

    game_ui.typing = false;
    interface.update(app, 0.016f);
    CHECK_FALSE(platform.text_input);

    app.events().publish(platform::KeyChanged{platform::Key::A, true});
    CHECK(game_ui.events_seen == 1);

    frame();
    CHECK(renderer.last_ui_command_count() == 1);
}

// Lines "key=text".
class LinesFormat final : public localization::CatalogFormat {
public:
    std::string_view file_extension() const override {
        return "txt";
    }
    core::Result<localization::Catalog> parse(std::string_view text) const override {
        localization::Catalog catalog;
        catalog.plural_form = [](std::uint64_t count) -> std::size_t { return count != 1 ? 1 : 0; };
        while (!text.empty()) {
            const std::size_t end = std::min(text.find('\n'), text.size());
            const std::string_view line = text.substr(0, end);
            text.remove_prefix(std::min(end + 1, text.size()));
            const std::size_t equals = line.find('=');
            catalog.messages[std::string(line.substr(0, equals))] = {
                std::string(line.substr(equals + 1))};
        }
        return catalog;
    }
};

const core::Config k_localized_config =
    core::Config::parse("[app]\nmax_fps = 0\n[localization]\nlanguages = [\"en\", \"ja\"]\n"
                        "[localization.fonts]\nja = \"assets:/fonts/japanese.ttf\"")
        .value();

struct LocalizedUiFixture : UiFixture {
    LocalizedUiFixture() : UiFixture(k_localized_config) {
        const auto bytes = [](std::string_view text) {
            const auto* const data = reinterpret_cast<const std::byte*>(text.data());
            return std::vector<std::byte>(data, data + text.size());
        };
        platform.assets["localization/en.txt"] = bytes("menu.start=Start");
        platform.assets["localization/ja.txt"] = bytes("menu.start=スタート");
    }
};

TEST_CASE_FIXTURE(LocalizedUiFixture,
                  "UserInterface translates its documents as the language changes") {
    Localization text;
    REQUIRE(text.initialize(app, std::make_unique<LinesFormat>()).has_value());
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    UserInterface interface;
    REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());

    REQUIRE(interface.use_localization(app, text).has_value());
    CHECK(game_ui.shown == "Start");
    CHECK(game_ui.fallback_fonts.empty());

    // A language with a font of its own loads it once, before translating.
    REQUIRE(text.set_language("ja").has_value());
    CHECK(game_ui.shown == "スタート");
    CHECK(game_ui.fallback_fonts == std::vector<std::string>{"assets:/fonts/japanese.ttf"});
    REQUIRE(text.set_language("en").has_value());
    REQUIRE(text.set_language("ja").has_value());
    CHECK(game_ui.fallback_fonts.size() == 1);
    CHECK(game_ui.translator("missing.key") == "missing.key");
}

TEST_CASE_FIXTURE(UiFixture, "UserInterface keeps documents' own text without languages") {
    Localization text;
    REQUIRE(text.initialize(app).has_value());
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    UserInterface interface;
    REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());
    REQUIRE(interface.use_localization(app, text).has_value());
    CHECK_FALSE(game_ui.translator);
    CHECK(game_ui.shown.empty());
}

TEST_CASE_FIXTURE(UiFixture, "UserInterface leaves the focus alone without a gamepad") {
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    UserInterface interface;
    REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());
    interface.update(app, 0.016f);
    CHECK(game_ui.focus_searches == 0);
    CHECK(game_ui.steps.empty());
}

namespace {

using input_device::GamepadButton;
using input_device::GamepadState;

// One frame of a gamepad holding the given buttons, and its left stick as given.
void pad_frame(InputActions& input, std::initializer_list<GamepadButton> buttons,
               float stick_y = 0.0f) {
    GamepadState pad{.id = 1};
    for (const GamepadButton button : buttons) {
        pad.buttons[static_cast<std::size_t>(button)] = true;
    }
    pad.axes[static_cast<std::size_t>(input_device::GamepadAxis::LeftY)] = stick_y;
    input.begin_frame();
    input.apply(std::span<const GamepadState>(&pad, 1));
}

std::vector<ui::Navigation> steps_of(MenuSteps& steps, const InputActions& input, float delta) {
    const std::span<const ui::Navigation> taken = steps.update(input, delta);
    return {taken.begin(), taken.end()};
}

} // namespace

TEST_CASE("Every project has menu actions on the gamepad, unless it binds them itself") {
    InputActions defaults = InputActions::from_config(core::Config::parse("").value()).value();
    pad_frame(defaults, {GamepadButton::DpadDown, GamepadButton::South, GamepadButton::East});
    CHECK(defaults.was_pressed("ui_down"));
    CHECK(defaults.was_pressed("ui_accept"));
    CHECK(defaults.was_pressed("ui_back"));
    CHECK_FALSE(defaults.is_down("ui_up"));
    pad_frame(defaults, {}, 0.9f);
    CHECK(defaults.was_pressed("ui_up"));

    InputActions own = InputActions::from_config(
                           core::Config::parse("[input.actions]\nui_accept = [\"gamepad:west\"]\n"
                                               "ui_back = []\n")
                               .value())
                           .value();
    pad_frame(own, {GamepadButton::South, GamepadButton::East});
    CHECK_FALSE(own.is_down("ui_accept"));
    CHECK_FALSE(own.is_down("ui_back"));
    pad_frame(own, {GamepadButton::West});
    CHECK(own.was_pressed("ui_accept"));
}

TEST_CASE("MenuSteps steps once a press, and again while a direction is held") {
    using ui::Navigation;
    InputActions input = InputActions::from_config(core::Config::parse("").value()).value();
    MenuSteps steps;

    pad_frame(input, {GamepadButton::DpadDown});
    CHECK(steps_of(steps, input, 0.016f) == std::vector{Navigation::Down});
    // Held: nothing until the delay has passed, then a step every interval.
    pad_frame(input, {GamepadButton::DpadDown});
    CHECK(steps_of(steps, input, 0.3f).empty());
    pad_frame(input, {GamepadButton::DpadDown});
    CHECK(steps_of(steps, input, 0.1f) == std::vector{Navigation::Down});
    pad_frame(input, {GamepadButton::DpadDown});
    CHECK(steps_of(steps, input, 0.05f).empty());
    pad_frame(input, {GamepadButton::DpadDown});
    CHECK(steps_of(steps, input, 0.05f) == std::vector{Navigation::Down});
    // A long frame steps once.
    pad_frame(input, {GamepadButton::DpadDown});
    CHECK(steps_of(steps, input, 2.0f) == std::vector{Navigation::Down});

    // Another direction pressed while one is held steps at once, and is the one held.
    pad_frame(input, {GamepadButton::DpadDown, GamepadButton::DpadRight});
    CHECK(steps_of(steps, input, 0.016f) == std::vector{Navigation::Right});
    pad_frame(input, {GamepadButton::DpadDown, GamepadButton::DpadRight});
    CHECK(steps_of(steps, input, 0.45f) == std::vector{Navigation::Right});

    // Let go, nothing; the stick steps as the d-pad does, and Accept comes after a direction.
    pad_frame(input, {});
    CHECK(steps_of(steps, input, 0.5f).empty());
    pad_frame(input, {GamepadButton::South}, -0.9f);
    CHECK(steps_of(steps, input, 0.016f) == std::vector{Navigation::Down, Navigation::Accept});
    pad_frame(input, {GamepadButton::South}, -0.9f);
    CHECK(steps_of(steps, input, 0.016f).empty());
}

TEST_CASE_FIXTURE(UiFixture, "Interfaces are laid out inside the safe area") {
    platform.safe_area = platform::SurfaceRect{20, 100, 760, 450};
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    game_ui.list = quads({ui::DrawCommand{.clip = ui::ClipRect{0, 0, 50, 60}}}, true);

    UserInterface interface;
    REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());
    interface.update(app, 0.016f);
    CHECK(game_ui.frame.size == platform::SurfaceSize{760, 450});

    // Pointer positions are given relative to the safe area.
    app.events().publish(platform::PointerMoved{30.0f, 110.0f});
    CHECK(game_ui.pointer.x == doctest::Approx(10.0f));
    CHECK(game_ui.pointer.y == doctest::Approx(10.0f));

    // The layer moves to the safe area, with its clips.
    const FakeUiLayer layer = frame();
    CHECK(layer.offset.x == doctest::Approx(20.0f));
    CHECK(layer.offset.y == doctest::Approx(100.0f));
    CHECK(layer.premultiplied);
}

TEST_CASE("The reticle is rings around the cursor, as large as the display scale makes it") {
    ui::DrawList list;
    dream::runtime::append_reticle(list, core::Vec2{100.0f, 50.0f}, 2.0f);
    REQUIRE(list.commands.size() == 1);
    CHECK(list.commands[0].first_index == 0);
    CHECK(list.commands[0].index_count == list.indices.size());
    CHECK(list.commands[0].texture == 0);
    float farthest = 0.0f;
    for (const ui::Vertex& vertex : list.vertices) {
        const core::Vec2 offset = vertex.position - core::Vec2{100.0f, 50.0f};
        farthest = std::max(farthest, std::sqrt(offset.x * offset.x + offset.y * offset.y));
    }
    CHECK(farthest == doctest::Approx(32.0f));
    for (const std::uint32_t index : list.indices) {
        CHECK(index < list.vertices.size());
    }
}

TEST_CASE_FIXTURE(UiFixture, "UserInterface aims with the cursor, not steps, and draws a reticle") {
    platform.safe_area = platform::SurfaceRect{20, 10, 760, 580};
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    UserInterface interface;
    REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());
    const auto cursor_layer = [&] {
        (void)frame();
        return drawn.frames.back().ui_layers[static_cast<std::size_t>(UiLayer::Cursor)];
    };

    // An App that never ran has no actions yet.
    app.input() = InputActions::from_config(core::Config::parse("").value()).value();
    InputActions& input = app.input();
    input.set_cursor_enabled(true);
    pad_frame(input, {GamepadButton::DpadDown}, 0.9f);
    input.move_cursor(0.1f, platform::SurfaceSize{800, 600});
    interface.update(app, 0.016f);
    // The stick aimed: no steps through a menu, and the interface heard where the cursor is.
    CHECK(game_ui.steps.empty());
    CHECK(game_ui.focus_searches == 0);
    const float aimed_y = input.pointer_position().y;
    CHECK(aimed_y < 300.0f);
    CHECK(game_ui.pointer.x == doctest::Approx(400.0f - 20.0f));
    CHECK(game_ui.pointer.y == doctest::Approx(aimed_y - 10.0f));
    CHECK(cursor_layer().commands.size() == 1);

    // Unmoved, the interface isn't told again.
    const int events = game_ui.events_seen;
    interface.update(app, 0.016f);
    CHECK(game_ui.events_seen == events);

    // Off, the reticle goes and the d-pad steps again.
    input.set_cursor_enabled(false);
    pad_frame(input, {GamepadButton::DpadUp});
    interface.update(app, 0.016f);
    CHECK(game_ui.steps == std::vector{ui::Navigation::Up});
    CHECK(cursor_layer().commands.empty());
}
