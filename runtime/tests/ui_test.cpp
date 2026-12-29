#include "dream/runtime/ui.h"

#include "dream/core/module_project.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/consent.h"
#include "dream/runtime/display.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/graphics_quality.h"
#include "dream/runtime/settings_menu.h"
#include "dream/runtime/subtitles.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <set>
#include <span>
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

    explicit UiFixture(const core::Config& config = k_config,
                       const core::ModuleProject* modules = nullptr)
        : app(std::make_unique<FakePlatform>(platform), config,
              std::make_unique<FakeDevice>(device), modules) {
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
    void set_right_to_left(bool enabled) override {
        right_to_left = enabled;
    }
    bool right_to_left = false;

    core::Result<void> initialize(ui::Host& given) override {
        host = &given;
        return {};
    }
    core::Result<void> load_font(std::string_view path) override {
        fonts.emplace_back(path);
        return {};
    }
    core::Result<ui::DocumentHandle> load_document(std::string_view path) override {
        documents.emplace_back(path);
        return ui::DocumentHandle{.index = static_cast<std::uint32_t>(documents.size() - 1),
                                  .generation = 1};
    }
    void show(ui::DocumentHandle document) override {
        hidden.erase(document.index);
    }
    void hide(ui::DocumentHandle document) override {
        hidden.insert(document.index);
    }
    void close(ui::DocumentHandle) override {}
    bool is_visible(ui::DocumentHandle document) const override {
        return !hidden.contains(document.index);
    }
    core::Result<void> set_text(ui::DocumentHandle, std::string_view element_id,
                                std::string_view text) override {
        texts[std::string(element_id)] = text;
        return {};
    }
    core::Result<void> set_class(ui::DocumentHandle, std::string_view element_id,
                                 std::string_view name, bool enabled) override {
        const std::string entry = std::format("{}.{}", element_id, name);
        if (enabled) {
            classes.insert(entry);
        } else {
            classes.erase(entry);
        }
        return {};
    }
    std::optional<std::string> value(ui::DocumentHandle,
                                     std::string_view element_id) const override {
        const auto found = values.find(std::string(element_id));
        return found == values.end() ? std::nullopt : std::optional(found->second);
    }
    core::Result<void> set_value(ui::DocumentHandle, std::string_view element_id,
                                 std::string_view value) override {
        values[std::string(element_id)] = value;
        return {};
    }
    bool handle_event(const platform::Event& event) override {
        ++events_seen;
        if (const auto* moved = std::get_if<platform::PointerMoved>(&event)) {
            pointer = *moved;
        }
        if (const auto* text = std::get_if<platform::TextEntered>(&event)) {
            typed += focused + ":" + text->text + " ";
        }
        if (const auto* key = std::get_if<platform::KeyChanged>(&event);
            key != nullptr && key->pressed) {
            typed += focused + (key->key == platform::Key::Enter ? ":enter " : ":key ");
        }
        return false;
    }
    std::optional<ui::TextField> text_field() const override {
        const auto found = fields.find(focused);
        return found == fields.end() ? std::nullopt : std::optional(found->second);
    }
    bool focus(ui::DocumentHandle, std::string_view element_id) override {
        focused = element_id;
        return true;
    }
    void clear_focus() override {
        focused.clear();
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
    void set_text_scale(float scale) override {
        text_scale = scale;
    }
    bool hold_in_place(ui::DocumentHandle, std::string_view element_id) override {
        held.push_back({std::string(element_id), text_scale});
        return true;
    }
    // Translates the one key each document has.
    void translate_documents() override {
        shown = translator ? translator("menu.start") : std::string();
    }

    std::function<std::string(std::string_view)> translator;
    std::string shown;
    float text_scale = 0.0f;
    // What hold_in_place was asked to hold, and the text's scale by then.
    std::vector<std::pair<std::string, float>> held;
    std::vector<std::string> fonts;
    std::vector<std::string> documents;
    std::set<std::uint32_t> hidden;
    std::map<std::string, std::string> texts;
    std::set<std::string> classes;
    std::map<std::string, std::string> values;
    std::vector<std::string> fallback_fonts;
    ui::Host* host = nullptr;
    ui::FrameInfo frame;
    platform::PointerMoved pointer;
    int events_seen = 0;
    int updates = 0;
    int focus_searches = 0;
    std::vector<ui::Navigation> steps;
    bool typing = false;
    // The text fields there are, by id, the element with the focus, and what was typed in each.
    std::map<std::string, ui::TextField> fields;
    std::string focused;
    std::string typed;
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

namespace {

// An interface with two fields, and the engine's keyboard, as document 1, with three keys.
struct KeyboardFixture : UiFixture {
    FakeGameUi* game_ui = nullptr;
    UserInterface interface;

    explicit KeyboardFixture(const core::Config& config = k_config) : UiFixture(config) {
        auto backend = std::make_unique<FakeGameUi>();
        game_ui = backend.get();
        REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());
        game_ui->documents.emplace_back("game");
        std::uint64_t id = 1;
        for (const auto& [name, y] : {std::pair{"name", 20}, std::pair{"motto", 400}}) {
            ui::TextField field{.document = {.index = 0, .generation = 1}, .element_id = name};
            field.input.area = platform::SurfaceRect{10, y, 200, 30};
            field.input.field = id++;
            game_ui->fields[name] = field;
        }
        game_ui->values = {{"dream_key_1", "a A"}, {"dream_key_2", "1 !"}, {"dream_key_3", "@"}};
    }

    void press(const std::string& key) {
        game_ui->pending = {ui::UiEvent{.document = {.index = 1, .generation = 1},
                                        .element_id = key}};
        interface.update(app, 0.016f);
        game_ui->pending.clear();
    }
};

const core::Config k_always =
    core::Config::parse("[app]\nmax_fps = 0\n[on_screen_keyboard]\nuse = \"always\"").value();

struct AlwaysKeyboardFixture : KeyboardFixture {
    AlwaysKeyboardFixture() : KeyboardFixture(k_always) {}
};

} // namespace

TEST_CASE_FIXTURE(KeyboardFixture, "A phone's keyboard is told which field is typed in") {
    platform.screen_keyboard = true;
    platform.safe_area = platform::SurfaceRect{5, 40, 600, 400};
    interface.update(app, 0.016f);
    CHECK_FALSE(platform.text_input);
    CHECK_FALSE(interface.is_typing());

    game_ui->focused = "name";
    game_ui->fields["name"].input.kind = platform::TextInput::Kind::Email;
    interface.update(app, 0.016f);
    CHECK(platform.text_input);
    CHECK(interface.is_typing());
    CHECK(platform.text_field.kind == platform::TextInput::Kind::Email);
    // On the surface, rather than in the safe area.
    CHECK(platform.text_field.area.x == 15);
    CHECK(platform.text_field.area.y == 60);

    // Typing moves on to another field.
    game_ui->focused = "motto";
    interface.update(app, 0.016f);
    CHECK(platform.text_input);
    CHECK(platform.text_field.field == 2);

    // Enter finishes it, once the field has had it.
    app.events().publish(platform::KeyChanged{platform::Key::Enter, true});
    CHECK(game_ui->typed == "motto:enter ");
    CHECK(game_ui->focused.empty());
    interface.update(app, 0.016f);
    CHECK_FALSE(platform.text_input);
    // Still this frame, so the key isn't the game's as well.
    CHECK(interface.is_typing());
    interface.update(app, 0.016f);
    CHECK_FALSE(interface.is_typing());
    // The engine's keyboard was never needed.
    CHECK(game_ui->documents.size() == 1);
}

TEST_CASE_FIXTURE(KeyboardFixture, "Putting a phone's keyboard away takes the focus from the field") {
    platform.screen_keyboard = true;
    game_ui->focused = "name";
    interface.update(app, 0.016f);
    REQUIRE(platform.text_input);

    app.events().publish(platform::TextInputClosed{});
    CHECK(game_ui->focused.empty());
    // So touching it again asks for the keyboard again.
    interface.update(app, 0.016f);
    game_ui->focused = "name";
    interface.update(app, 0.016f);
    CHECK(platform.text_input);

    // Leaving the app does the same, as not every phone brings the keyboard back.
    app.events().publish(platform::AppPaused{});
    CHECK_FALSE(platform.text_input);
    CHECK(game_ui->focused.empty());
    game_ui->focused = "name";
    interface.update(app, 0.016f);
    CHECK(platform.text_input);

    // Enter starts a new line in a field of several.
    game_ui->fields["name"].input.multiline = true;
    interface.update(app, 0.016f);
    app.events().publish(platform::KeyChanged{platform::Key::Enter, true});
    CHECK(game_ui->focused == "name");
    app.events().publish(platform::KeyChanged{platform::Key::Escape, true});
    CHECK(game_ui->focused.empty());
}

TEST_CASE_FIXTURE(KeyboardFixture, "On a desktop Enter keeps the field and Escape leaves it") {
    game_ui->focused = "name";
    interface.update(app, 0.016f);
    CHECK(platform.text_input);
    app.events().publish(platform::KeyChanged{platform::Key::Enter, true});
    CHECK(game_ui->focused == "name");
    app.events().publish(platform::KeyChanged{platform::Key::Escape, true});
    CHECK(game_ui->focused.empty());
    // The engine's keyboard is for gamepads unless the project says otherwise.
    CHECK(game_ui->documents.size() == 1);
}

TEST_CASE_FIXTURE(AlwaysKeyboardFixture, "The engine's keyboard types into the field") {
    platform.screen_keyboard = true;
    std::vector<std::string> heard;
    const Subscription subscription = app.events().subscribe<UiEventPublished>(
        [&](const UiEventPublished& published) { heard.push_back(published.event.element_id); });

    game_ui->focused = "name";
    interface.update(app, 0.016f);
    REQUIRE(game_ui->documents.size() == 2);
    CHECK(game_ui->documents[1] == OnScreenKeyboard::k_document);
    CHECK(game_ui->texts["dream_key_1"] == "a");
    CHECK(game_ui->texts["dream_key_3"] == "@");
    CHECK_FALSE(game_ui->classes.contains("dream_keyboard.dream_top"));
    // Instead of the system's.
    CHECK_FALSE(platform.text_input);
    CHECK(interface.is_typing());

    press("dream_key_1");
    press("dream_shift");
    CHECK(game_ui->texts["dream_key_1"] == "A");
    press("dream_key_1");
    // Shift was for one character.
    press("dream_key_1");
    press("dream_space");
    press("dream_backspace");
    CHECK(game_ui->typed == "name:a name:A name:a name:  name:key ");
    CHECK(game_ui->focused == "name");

    press("dream_page_symbols");
    CHECK(game_ui->classes.contains("dream_letters.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_symbols.dream_hidden"));
    press("dream_page_symbols");
    CHECK_FALSE(game_ui->classes.contains("dream_letters.dream_hidden"));
    // Its keys aren't the game's events.
    CHECK(heard.empty());

    game_ui->typed.clear();
    press("dream_done");
    CHECK(game_ui->typed == "name:enter ");
    CHECK(game_ui->hidden.contains(1));
    CHECK(game_ui->focused.empty());
    CHECK(interface.is_typing());
    interface.update(app, 0.016f);
    CHECK_FALSE(interface.is_typing());

    // A field of the lower half gets it at the top.
    game_ui->focused = "motto";
    interface.update(app, 0.016f);
    CHECK_FALSE(game_ui->hidden.contains(1));
    CHECK(game_ui->classes.contains("dream_keyboard.dream_top"));
    // Android's Back puts it away.
    app.events().publish(platform::KeyChanged{platform::Key::Back, true});
    CHECK(game_ui->hidden.contains(1));
    interface.update(app, 0.016f);
    game_ui->focused = "motto";
    interface.update(app, 0.016f);
    CHECK_FALSE(game_ui->hidden.contains(1));
    // It goes with the field's document.
    game_ui->hidden.insert(0);
    interface.update(app, 0.016f);
    CHECK(game_ui->hidden.contains(1));
}

TEST_CASE("on_screen_keyboard.use is checked") {
    for (const OnScreenKeyboardUse use : {OnScreenKeyboardUse::Auto, OnScreenKeyboardUse::Always,
                                          OnScreenKeyboardUse::Never}) {
        CHECK(parse_on_screen_keyboard_use(to_string(use)) == use);
    }
    const core::Config config =
        core::Config::parse("[app]\nmax_fps = 0\n[on_screen_keyboard]\nuse = \"maybe\"").value();
    UiFixture fixture(config);
    UserInterface interface;
    CHECK_FALSE(interface
                    .initialize(fixture.app, fixture.renderer, std::make_unique<FakeGameUi>())
                    .has_value());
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

TEST_CASE_FIXTURE(UiFixture, "UserInterface turns its documents with the language's direction") {
    platform.assets["localization/en.txt"] = {};
    platform.assets["localization/ar.txt"] = {};
    const core::Config config =
        core::Config::parse("[localization]\nlanguages = [\"en\", \"ar\"]").value();
    App arabic(std::make_unique<FakePlatform>(platform), config);
    Localization text;
    REQUIRE(text.initialize(arabic, std::make_unique<LinesFormat>()).has_value());
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    UserInterface interface;
    REQUIRE(interface.initialize(arabic, renderer, std::move(backend)).has_value());
    REQUIRE(interface.use_localization(arabic, text).has_value());
    CHECK_FALSE(game_ui.right_to_left);
    REQUIRE(text.set_language("ar").has_value());
    CHECK(game_ui.right_to_left);
    REQUIRE(text.set_language("en").has_value());
    CHECK_FALSE(game_ui.right_to_left);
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

namespace {

// Keeps the bus volumes it is given.
class VolumesAudio final : public audio::AudioDevice {
public:
    core::Result<audio::SoundHandle> create_sound(std::span<const std::byte>, bool) override {
        return core::Error{core::ErrorCode::InvalidArgument, "no sounds"};
    }
    void destroy_sound(audio::SoundHandle) override {}
    std::optional<float> sound_length(audio::SoundHandle) const override {
        return std::nullopt;
    }
    core::Result<audio::VoiceHandle> play(audio::SoundHandle, const audio::PlayDesc&) override {
        return core::Error{core::ErrorCode::InvalidArgument, "no sounds"};
    }
    void stop(audio::VoiceHandle) override {}
    bool is_playing(audio::VoiceHandle) const override {
        return false;
    }
    void set_volume(audio::VoiceHandle, float) override {}
    void set_pitch(audio::VoiceHandle, float) override {}
    void set_position(audio::VoiceHandle, core::Vec3) override {}
    void set_listener(core::Vec3, core::Vec3, core::Vec3) override {}
    void set_bus_volume(audio::Bus bus, float volume) override {
        volumes[static_cast<std::size_t>(bus)] = volume;
    }
    float bus_volume(audio::Bus bus) const override {
        return volumes[static_cast<std::size_t>(bus)];
    }
    void suspend() override {}
    void resume() override {}
    void update() override {}
    std::size_t voice_count() const override {
        return 0;
    }

    std::array<float, static_cast<std::size_t>(audio::Bus::Count)> volumes{1.0f, 1.0f, 1.0f};
};

const core::Config k_menu_config =
    core::Config::parse("[app]\nmax_fps = 0\n[localization]\nlanguages = [\"en\", \"es\"]").value();

struct SettingsMenuFixture : UiFixture {
    SettingsMenuFixture() : UiFixture(k_menu_config) {
        put("localization/en.txt", "title=Title");
        put("localization/es.txt", "title=Título");
        // The engine's text, under the game's.
        put("dream/localization/en.txt", "dream.settings.back=Back\ntitle=Engine title");
        put("dream/localization/es.txt", "dream.settings.back=Volver");
    }

    void put(const std::string& path, std::string_view contents) {
        const auto bytes = std::as_bytes(std::span(contents));
        platform.assets[path] = std::vector<std::byte>(bytes.begin(), bytes.end());
    }

    std::string saved() const {
        const auto found = platform.user_files.find("settings/preferences.toml");
        if (found == platform.user_files.end()) {
            return {};
        }
        return {reinterpret_cast<const char*>(found->second.data()), found->second.size()};
    }

    // Starts the parts and the menu over a fake interface, as a game's on_start does.
    void start(bool with_display = false, bool with_accessibility = false,
               bool with_graphics = false) {
        if (with_graphics) {
            drawn.takes_quality = true;
            REQUIRE(quality.initialize(app, renderer, nullptr).has_value());
        }
        if (with_display) {
            REQUIRE(display.initialize(app).has_value());
        }
        REQUIRE(audio.initialize(app, std::make_unique<VolumesAudio>()).has_value());
        REQUIRE(text.initialize(app, std::make_unique<LinesFormat>()).has_value());
        auto backend = std::make_unique<FakeGameUi>();
        game_ui = backend.get();
        REQUIRE(interface.initialize(app, renderer, std::move(backend)).has_value());
        if (with_accessibility) {
            REQUIRE(subtitles.initialize(app, interface).has_value());
        }
        REQUIRE(menu.initialize(app, interface,
                                {.audio = &audio,
                                 .display = with_display ? &display : nullptr,
                                 .text = &text,
                                 .subtitles = with_accessibility ? &subtitles : nullptr,
                                 .text_size = with_accessibility,
                                 .renderer = with_accessibility ? &renderer : nullptr,
                                 .quality = with_graphics ? &quality : nullptr,
                                 .frame_limit = with_graphics,
                                 .controls = with_display})
                    .has_value());
    }

    void send(ui::UiEvent::Kind kind, std::string_view id, std::string_view value = {}) {
        app.events().publish(UiEventPublished{ui::UiEvent{.kind = kind,
                                                          .document = menu.document(),
                                                          .element_id = std::string(id),
                                                          .value = std::string(value)}});
    }

    Display display;
    Audio audio;
    Localization text;
    UserInterface interface;
    Subtitles subtitles;
    GraphicsQuality quality;
    SettingsMenu menu;
    FakeGameUi* game_ui = nullptr;
};

} // namespace

TEST_CASE("SettingsMenu reads and writes the player's preferences") {
    SettingsMenu::Preferences preferences;
    preferences.volumes[static_cast<std::size_t>(audio::Bus::Music)] = 0.25f;
    preferences.language = "es";
    preferences.text_scale = 1.25f;
    preferences.subtitles = false;
    preferences.subtitle_size = SubtitleSize::Large;
    const auto read = SettingsMenu::parse(SettingsMenu::format(preferences));
    REQUIRE(read.has_value());
    CHECK(read.value().volumes[static_cast<std::size_t>(audio::Bus::Music)] ==
          doctest::Approx(0.25f));
    CHECK_FALSE(read.value().volumes[static_cast<std::size_t>(audio::Bus::Effects)].has_value());
    CHECK(read.value().language == "es");
    CHECK(read.value().text_scale == doctest::Approx(1.25f));
    CHECK(read.value().subtitles == false);
    CHECK(read.value().subtitle_size == SubtitleSize::Large);

    CHECK_FALSE(SettingsMenu::parse("[audio]\nmusic = 2.0").has_value());
    CHECK_FALSE(SettingsMenu::parse("[localization]\nlanguage = 3").has_value());
    CHECK_FALSE(SettingsMenu::parse("[accessibility]\ntext_scale = 30.0").has_value());
    CHECK_FALSE(SettingsMenu::parse("[accessibility]\nsubtitles = \"yes\"").has_value());
    CHECK_FALSE(SettingsMenu::parse("[accessibility]\nsubtitle_size = \"huge\"").has_value());
    CHECK_FALSE(SettingsMenu::parse("[accessibility]\ncolor_vision = \"x-ray\"").has_value());
    CHECK_FALSE(SettingsMenu::parse("[accessibility]\ncolor_strength = 2.0").has_value());
    CHECK_FALSE(SettingsMenu::parse("[graphics]\nframe_limit = -1").has_value());
    CHECK(SettingsMenu::parse("").has_value());
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu changes and keeps volumes and the language") {
    start();
    CHECK(game_ui->fonts.size() == 2);
    CHECK(game_ui->documents == std::vector<std::string>{std::string(SettingsMenu::k_document)});
    CHECK_FALSE(menu.is_open());
    // Without a Display, its rows are hidden; with two languages, the language row shows.
    CHECK(game_ui->classes.contains("dream_display_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_vsync_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_controls.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_language_row.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_music_row.dream_hidden"));
    CHECK(game_ui->texts["dream_music_amount"] == "100%");
    CHECK(game_ui->texts["dream_language"] == "English");

    menu.open();
    CHECK(menu.is_open());
    send(ui::UiEvent::Kind::Change, "dream_music", "0.35");
    CHECK(audio.bus_volume(audio::Bus::Music) == doctest::Approx(0.35f));
    CHECK(game_ui->texts["dream_music_amount"] == "35%");
    CHECK(saved().find("music = 0.35") != std::string::npos);

    send(ui::UiEvent::Kind::Click, "dream_language");
    CHECK(text.language() == "es");
    CHECK(game_ui->texts["dream_language"] == "Español");
    CHECK(saved().find("language = \"es\"") != std::string::npos);
    // The engine's text is read under the game's, which wins.
    CHECK(text.text("dream.settings.back") == "Volver");
    CHECK(text.text("title") == "Título");
    REQUIRE(text.set_language("en").has_value());
    CHECK(text.text("title") == "Title");
    CHECK(text.has("dream.settings.back"));
    CHECK_FALSE(text.has("dream.settings.nothing"));

    // An event of another document isn't the menu's.
    app.events().publish(UiEventPublished{ui::UiEvent{.kind = ui::UiEvent::Kind::Click,
                                                      .document = {.index = 7, .generation = 1},
                                                      .element_id = "dream_back"}});
    CHECK(menu.is_open());
    int closed = 0;
    const Subscription listening =
        app.events().subscribe<SettingsMenuClosed>([&](const SettingsMenuClosed&) { ++closed; });
    send(ui::UiEvent::Kind::Click, "dream_back");
    CHECK_FALSE(menu.is_open());
    CHECK(closed == 1);
}

TEST_CASE("SettingsMenu offers the player's answers about the data the game uses") {
    const core::ModuleProject project =
        core::ModuleProject::load(
            core::ModuleProjectDefinition{
                "test", "[modules.test]\nanalytics = [\"fake\"]\ncrash_upload = [\"fake\"]\n",
                [](core::ModuleRegistry&) { return core::Result<void>{}; }})
            .value();
    UiFixture fixture(project.config(), &project);
    App& app = fixture.app;
    Consent consent;
    REQUIRE(consent.initialize(app, nullptr).has_value());
    UserInterface interface;
    auto backend = std::make_unique<FakeGameUi>();
    FakeGameUi& game_ui = *backend;
    REQUIRE(interface.initialize(app, fixture.renderer, std::move(backend)).has_value());
    SettingsMenu menu;
    REQUIRE(menu.initialize(app, interface, {.consent = &consent}).has_value());

    CHECK_FALSE(game_ui.classes.contains("dream_analytics_row.dream_hidden"));
    CHECK_FALSE(game_ui.classes.contains("dream_crash_reports_row.dream_hidden"));
    // The game lists no ads.
    CHECK(game_ui.classes.contains("dream_personalized_ads_row.dream_hidden"));
    CHECK(game_ui.values["dream_analytics"].empty());
    app.events().publish(UiEventPublished{ui::UiEvent{.kind = ui::UiEvent::Kind::Change,
                                                      .document = menu.document(),
                                                      .element_id = "dream_analytics",
                                                      .value = "1"}});
    CHECK(consent.allowed(consent::Purpose::Analytics));
    CHECK(game_ui.values["dream_analytics"] == "1");
    // An answer given elsewhere shows too.
    consent.set(consent::Purpose::CrashReports, true);
    CHECK(game_ui.values["dream_crash_reports"] == "1");
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu applies the choices kept by an earlier run") {
    const std::string kept =
        "[audio]\nmusic = 0.2\neffects = 0.5\n[localization]\nlanguage = \"es\"\n";
    const auto bytes = std::as_bytes(std::span(kept));
    platform.user_files["settings/preferences.toml"] =
        std::vector<std::byte>(bytes.begin(), bytes.end());
    start();
    CHECK(audio.bus_volume(audio::Bus::Music) == doctest::Approx(0.2f));
    CHECK(audio.bus_volume(audio::Bus::Effects) == doctest::Approx(0.5f));
    CHECK(audio.bus_volume(audio::Bus::Interface) == doctest::Approx(1.0f));
    CHECK(text.language() == "es");
    CHECK(game_ui->values["dream_effects"] == "0.50");
    CHECK(menu.language_name("pl") == "Polski");
    CHECK(menu.language_name("xx") == "xx");
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu ignores kept choices it can't read") {
    const std::string kept = "[audio]\nmusic = \"loud\"\n";
    const auto bytes = std::as_bytes(std::span(kept));
    platform.user_files["settings/preferences.toml"] =
        std::vector<std::byte>(bytes.begin(), bytes.end());
    start();
    CHECK(audio.bus_volume(audio::Bus::Music) == doctest::Approx(1.0f));
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu steps through display modes and resolutions") {
    platform.display_modes = true;
    platform.resolutions = {{.width = 2560, .height = 1440, .refresh_rate = 70.0f},
                            {.width = 2560, .height = 1440, .refresh_rate = 60.0f},
                            {.width = 1920, .height = 1080, .refresh_rate = 60.0f}};
    start(true);
    CHECK_FALSE(game_ui->classes.contains("dream_display_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_resolution_row.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_vsync_row.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_controls.dream_hidden"));
    CHECK(game_ui->values["dream_vsync"] == "1");
    // In the language in use, from the engine's text if the game has none.
    CHECK(game_ui->texts["dream_display_mode"] == "Windowed");

    send(ui::UiEvent::Kind::Click, "dream_display_mode");
    CHECK(display.settings().mode == platform::DisplayMode::Borderless);
    CHECK(game_ui->texts["dream_display_mode"] == "Borderless");
    send(ui::UiEvent::Kind::Click, "dream_display_mode");
    CHECK(display.settings().mode == platform::DisplayMode::Fullscreen);
    CHECK_FALSE(game_ui->classes.contains("dream_resolution_row.dream_hidden"));
    // The largest, for an unset size; then each size once, wrapping round.
    CHECK(game_ui->texts["dream_resolution"] == "2560 × 1440");
    send(ui::UiEvent::Kind::Click, "dream_resolution");
    CHECK(display.settings().width == 1920);
    CHECK(game_ui->texts["dream_resolution"] == "1920 × 1080");
    send(ui::UiEvent::Kind::Click, "dream_resolution");
    CHECK(display.settings().width == 2560);
    send(ui::UiEvent::Kind::Click, "dream_display_mode");
    CHECK(display.settings().mode == platform::DisplayMode::Windowed);
    CHECK(game_ui->classes.contains("dream_resolution_row.dream_hidden"));

    // The system's own controls change the mode while the menu is open.
    platform.display_mode = platform::DisplayMode::Borderless;
    app.events().publish(platform::DisplayModeChanged{platform::DisplayMode::Borderless});
    CHECK(game_ui->texts["dream_display_mode"] == "Borderless");

    send(ui::UiEvent::Kind::Change, "dream_vsync", "");
    CHECK_FALSE(display.settings().vsync);
    send(ui::UiEvent::Kind::Change, "dream_vsync", "on");
    CHECK(display.settings().vsync);
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu on phones shows vsync but no display modes") {
    start(true);
    CHECK(game_ui->classes.contains("dream_display_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_resolution_row.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_vsync_row.dream_hidden"));
    send(ui::UiEvent::Kind::Click, "dream_display_mode");
    CHECK(display.settings().mode == platform::DisplayMode::Windowed);
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu sizes the text and the subtitles") {
    start(false, true);
    // Both documents use the engine's fonts, loaded once.
    CHECK(game_ui->fonts.size() == 2);
    CHECK(game_ui->text_scale == doctest::Approx(1.0f));
    CHECK_FALSE(game_ui->classes.contains("dream_text_size_row.dream_hidden"));
    CHECK_FALSE(game_ui->classes.contains("dream_subtitles_row.dream_hidden"));
    CHECK(game_ui->texts["dream_text_size"] == "100%");
    CHECK(game_ui->texts["dream_subtitle_size"] == "Medium");

    menu.open();
    send(ui::UiEvent::Kind::Click, "dream_text_size");
    CHECK(game_ui->text_scale == doctest::Approx(1.25f));
    // The row stays where it was pressed, asked for before anything moves it.
    REQUIRE(game_ui->held.size() == 1);
    CHECK(game_ui->held[0].first == "dream_text_size_row");
    CHECK(game_ui->held[0].second == doctest::Approx(1.0f));
    CHECK(game_ui->texts["dream_text_size"] == "125%");
    CHECK(game_ui->classes.contains("dream_panel.dream_large_text"));
    CHECK(saved().find("text_scale = 1.25") != std::string::npos);
    // The row's name does the same, as larger text puts the button under it.
    send(ui::UiEvent::Kind::Click, "dream_text_size_row");
    CHECK(game_ui->text_scale == doctest::Approx(1.5f));
    // Round to the first after the largest.
    for (int click = 0; click < 2; ++click) {
        send(ui::UiEvent::Kind::Click, "dream_text_size");
    }
    CHECK(interface.text_scale() == doctest::Approx(1.0f));
    CHECK_FALSE(game_ui->classes.contains("dream_panel.dream_large_text"));

    send(ui::UiEvent::Kind::Click, "dream_subtitle_size");
    CHECK(subtitles.size() == SubtitleSize::Large);
    CHECK(saved().find("subtitle_size = \"large\"") != std::string::npos);
    send(ui::UiEvent::Kind::Change, "dream_show_subtitles", "");
    CHECK_FALSE(subtitles.enabled());
    CHECK(saved().find("subtitles = false") != std::string::npos);
    // Their size means nothing while they are off.
    CHECK(game_ui->classes.contains("dream_subtitle_size_row.dream_hidden"));
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu applies the accessibility choices it kept") {
    const std::string kept = "[accessibility]\ntext_scale = 1.5\nsubtitles = false\n"
                             "subtitle_size = \"small\"\n";
    const auto bytes = std::as_bytes(std::span(kept));
    platform.user_files["settings/preferences.toml"] =
        std::vector<std::byte>(bytes.begin(), bytes.end());
    start(false, true);
    CHECK(game_ui->text_scale == doctest::Approx(1.5f));
    CHECK_FALSE(subtitles.enabled());
    CHECK(subtitles.size() == SubtitleSize::Small);
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu steps through the filters for color-blind players") {
    start(false, true);
    CHECK_FALSE(game_ui->classes.contains("dream_color_vision_row.dream_hidden"));
    // A strength means nothing without a filter.
    CHECK(game_ui->classes.contains("dream_color_strength_row.dream_hidden"));
    CHECK(game_ui->texts["dream_color_vision"] == "As they are");

    send(ui::UiEvent::Kind::Click, "dream_color_vision");
    CHECK(renderer.color_filter().vision == ColorVision::Protanopia);
    CHECK(game_ui->texts["dream_color_vision"] == "For protanopia");
    CHECK_FALSE(game_ui->classes.contains("dream_color_strength_row.dream_hidden"));
    send(ui::UiEvent::Kind::Change, "dream_color_strength", "0.6");
    CHECK(renderer.color_filter().strength == doctest::Approx(0.6f));
    CHECK(game_ui->texts["dream_color_strength_amount"] == "60%");
    send(ui::UiEvent::Kind::Change, "dream_color_strength", "lots");
    CHECK(renderer.color_filter().strength == doctest::Approx(0.6f));
    CHECK(saved().find("color_vision = \"protanopia\"") != std::string::npos);
    CHECK(saved().find("color_strength = 0.60") != std::string::npos);

    // Round to none.
    for (int click = 0; click < 3; ++click) {
        send(ui::UiEvent::Kind::Click, "dream_color_vision");
    }
    CHECK(renderer.color_filter().vision == ColorVision::Typical);
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu applies the color filter it kept") {
    const std::string kept =
        "[accessibility]\ncolor_vision = \"tritanopia\"\ncolor_strength = 0.4\n";
    const auto bytes = std::as_bytes(std::span(kept));
    platform.user_files["settings/preferences.toml"] =
        std::vector<std::byte>(bytes.begin(), bytes.end());
    start(false, true);
    CHECK(renderer.color_filter() ==
          ColorFilter{.vision = ColorVision::Tritanopia, .strength = 0.4f});
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu steps through quality and frame limits") {
    start(false, false, true);
    CHECK_FALSE(game_ui->classes.contains("dream_quality_row.dream_hidden"));
    CHECK(game_ui->texts["dream_quality"].starts_with("Auto ("));
    send(ui::UiEvent::Kind::Click, "dream_quality");
    CHECK(quality.chosen() == QualityPreset::Low);
    CHECK(game_ui->texts["dream_quality"] == "Low");
    send(ui::UiEvent::Kind::Click, "dream_quality");
    CHECK(game_ui->texts["dream_quality"] == "Medium");
    send(ui::UiEvent::Kind::Click, "dream_quality");
    CHECK(quality.preset() == QualityPreset::High);
    send(ui::UiEvent::Kind::Click, "dream_quality");
    CHECK_FALSE(quality.chosen().has_value());
    // From elsewhere, such as a first run's measurement ending.
    quality.choose(QualityPreset::Medium);
    CHECK(game_ui->texts["dream_quality"] == "Medium");

    CHECK(game_ui->texts["dream_frame_limit"] == "No limit");
    for (const std::uint32_t limit : {30u, 60u, 120u}) {
        send(ui::UiEvent::Kind::Click, "dream_frame_limit");
        CHECK(app.frame_limit() == limit);
        CHECK(game_ui->texts["dream_frame_limit"] == std::format("{} FPS", limit));
    }
    CHECK(saved().find("frame_limit = 120") != std::string::npos);
    send(ui::UiEvent::Kind::Click, "dream_frame_limit");
    CHECK(app.frame_limit() == 0);
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "SettingsMenu applies the frame limit it kept") {
    const std::string kept = "[graphics]\nframe_limit = 30\n";
    const auto bytes = std::as_bytes(std::span(kept));
    platform.user_files["settings/preferences.toml"] =
        std::vector<std::byte>(bytes.begin(), bytes.end());
    start(false, false, true);
    CHECK(app.frame_limit() == 30);
    CHECK(game_ui->texts["dream_frame_limit"] == "30 FPS");
}

TEST_CASE_FIXTURE(SettingsMenuFixture,
                  "SettingsMenu offers neither text size nor subtitles unasked") {
    start();
    CHECK(game_ui->classes.contains("dream_quality_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_frame_limit_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_text_size_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_subtitles_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_color_vision_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_color_strength_row.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_subtitle_size_row.dream_hidden"));
    send(ui::UiEvent::Kind::Click, "dream_text_size");
    send(ui::UiEvent::Kind::Click, "dream_subtitle_size");
    CHECK(interface.text_scale() == doctest::Approx(1.0f));
}

TEST_CASE_FIXTURE(SettingsMenuFixture, "Subtitles show lines for a while, the newest last") {
    start(false, true);
    CHECK(game_ui->classes.contains("dream_subtitles.dream_hidden"));
    subtitles.show("");
    CHECK(subtitles.line_count() == 0);

    subtitles.show("one", {.speaker = "Ana", .seconds = 1.0f});
    subtitles.show("two", {.seconds = 3.0f});
    CHECK_FALSE(game_ui->classes.contains("dream_subtitles.dream_hidden"));
    CHECK(game_ui->texts["dream_speaker_1"] == "Ana:");
    CHECK(game_ui->texts["dream_text_1"] == "one");
    CHECK(game_ui->classes.contains("dream_speaker_2.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_line_3.dream_hidden"));

    subtitles.update(1.5f);
    CHECK(subtitles.line_count() == 1);
    CHECK(game_ui->texts["dream_text_1"] == "two");
    CHECK(game_ui->classes.contains("dream_speaker_1.dream_hidden"));
    CHECK(game_ui->classes.contains("dream_line_2.dream_hidden"));

    // A fourth takes the place of the oldest.
    subtitles.show("three");
    subtitles.show("four");
    subtitles.show("five");
    CHECK(subtitles.line_count() == Subtitles::k_lines);
    CHECK(game_ui->texts["dream_text_1"] == "three");
    CHECK(game_ui->texts["dream_text_3"] == "five");

    // Turned off they hide but go on, so turning them on shows the current ones.
    subtitles.set_enabled(false);
    CHECK(game_ui->classes.contains("dream_subtitles.dream_hidden"));
    subtitles.show("six");
    subtitles.set_enabled(true);
    CHECK_FALSE(game_ui->classes.contains("dream_subtitles.dream_hidden"));
    CHECK(game_ui->texts["dream_text_3"] == "six");

    subtitles.clear();
    CHECK(subtitles.line_count() == 0);
    CHECK(game_ui->classes.contains("dream_subtitles.dream_hidden"));
}

TEST_CASE("Subtitles stay long enough to read") {
    CHECK(Subtitles::reading_seconds("Hi") == doctest::Approx(1.5f));
    CHECK(Subtitles::reading_seconds(std::string(30, 'a')) == doctest::Approx(3.0f));
    // Characters, not bytes.
    CHECK(Subtitles::reading_seconds("ññññññññññññññññññññññññññññññ") == doctest::Approx(3.0f));
    CHECK(Subtitles::reading_seconds(std::string(1000, 'a')) == doctest::Approx(8.0f));
}
