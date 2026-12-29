#include "dream/runtime/input_actions.h"

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <ostream> // Needed for doctest to print std::string_view.
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::platform;
using dream::runtime::InputActions;

namespace {

InputActions make_actions() {
    const auto config = core::Config::parse(R"(
[input.actions]
jump = ["key:space", "mouse:left", "touch"]
fire = ["key:f"]
)");
    REQUIRE(config.has_value());
    auto actions = InputActions::from_config(config.value());
    REQUIRE(actions.has_value());
    return std::move(actions).value();
}

KeyChanged press(Key key) {
    return KeyChanged{key, true};
}

KeyChanged release(Key key) {
    return KeyChanged{key, false};
}

core::Result<InputActions> parse_binding(const std::string& binding) {
    const auto config =
        core::Config::parse(std::format("[input.actions]\ntest = [\"{}\"]", binding));
    REQUIRE(config.has_value());
    return InputActions::from_config(config.value());
}

} // namespace

TEST_CASE("InputActions tracks a press across frames") {
    InputActions actions = make_actions();

    actions.begin_frame();
    actions.apply(press(Key::Space));
    CHECK(actions.is_down("jump"));
    CHECK(actions.was_pressed("jump"));
    CHECK_FALSE(actions.was_released("jump"));

    actions.begin_frame();
    CHECK(actions.is_down("jump"));
    CHECK_FALSE(actions.was_pressed("jump"));

    actions.begin_frame();
    actions.apply(release(Key::Space));
    CHECK_FALSE(actions.is_down("jump"));
    CHECK(actions.was_released("jump"));
}

TEST_CASE("InputActions reports a press and release within one frame") {
    InputActions actions = make_actions();

    actions.begin_frame();
    actions.apply(press(Key::Space));
    actions.apply(release(Key::Space));

    CHECK_FALSE(actions.is_down("jump"));
    CHECK(actions.was_pressed("jump"));
    CHECK(actions.was_released("jump"));
}

TEST_CASE("InputActions stays active while any binding is held") {
    InputActions actions = make_actions();

    actions.apply(press(Key::Space));
    actions.apply(PointerButtonChanged{PointerButton::Touch, true});
    actions.apply(release(Key::Space));
    CHECK(actions.is_down("jump"));

    actions.apply(PointerButtonChanged{PointerButton::Touch, false});
    CHECK_FALSE(actions.is_down("jump"));
}

TEST_CASE("InputActions keeps actions separate") {
    InputActions actions = make_actions();

    actions.apply(press(Key::F));

    CHECK(actions.is_down("fire"));
    CHECK_FALSE(actions.is_down("jump"));
}

TEST_CASE("InputActions ignores a repeated press") {
    InputActions actions = make_actions();

    actions.apply(press(Key::Space));
    actions.begin_frame();
    actions.apply(press(Key::Space));

    CHECK_FALSE(actions.was_pressed("jump"));
}

TEST_CASE("InputActions releases everything at once") {
    InputActions actions = make_actions();

    actions.apply(press(Key::Space));
    actions.apply(press(Key::F));
    actions.begin_frame();
    actions.release_all();

    CHECK_FALSE(actions.is_down("jump"));
    CHECK(actions.was_released("jump"));
    CHECK_FALSE(actions.is_down("fire"));
}

TEST_CASE("InputActions remembers where the pointer is") {
    InputActions actions = make_actions();

    actions.apply(PointerMoved{12.0f, 34.0f});

    CHECK(actions.pointer_position().x == doctest::Approx(12.0f));
    CHECK(actions.pointer_position().y == doctest::Approx(34.0f));
}

TEST_CASE("InputActions adds up how far a captured mouse moved in a frame") {
    InputActions actions = make_actions();
    actions.apply(PointerMoved{12.0f, 34.0f});
    CHECK(actions.mouse_moved().x == 0.0f);

    actions.apply(PointerMoved{12.0f, 34.0f, 3.0f, -1.0f});
    actions.apply(PointerMoved{12.0f, 34.0f, 2.0f, -4.0f});
    CHECK(actions.mouse_moved().x == doctest::Approx(5.0f));
    CHECK(actions.mouse_moved().y == doctest::Approx(-5.0f));
    CHECK(actions.pointer_position().x == doctest::Approx(12.0f));
    CHECK(actions.last_source() == InputActions::Source::KeyboardMouse);

    actions.begin_frame();
    CHECK(actions.mouse_moved().x == 0.0f);
}

TEST_CASE("InputActions understands every form of key name") {
    const auto expect_binding = [](const char* binding, Key key) {
        auto parsed = parse_binding(binding);
        REQUIRE(parsed.has_value());
        InputActions actions = std::move(parsed).value();
        actions.apply(press(key));
        CHECK_MESSAGE(actions.is_down("test"), binding);
    };

    expect_binding("key:a", Key::A);
    expect_binding("key:z", Key::Z);
    expect_binding("key:0", Key::Digit0);
    expect_binding("key:9", Key::Digit9);
    expect_binding("key:f1", Key::F1);
    expect_binding("key:f9", Key::F9);
    expect_binding("key:f10", Key::F10);
    expect_binding("key:f12", Key::F12);
    expect_binding("key:left_shift", Key::LeftShift);
    expect_binding("key:back", Key::Back);
}

TEST_CASE("InputActions rejects unknown bindings") {
    for (const char* binding : {"key:", "key:nope", "key:f13", "key:f0", "key:A", "mouse:side",
                                "space", "gamepad:z", "joystick:a"}) {
        CAPTURE(binding);
        const auto parsed = parse_binding(binding);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.find(binding) != std::string::npos);
    }
}

TEST_CASE("InputActions rejects an action that isn't a list") {
    const auto config = core::Config::parse("[input.actions]\njump = \"key:space\"");
    REQUIRE(config.has_value());

    const auto actions = InputActions::from_config(config.value());
    REQUIRE_FALSE(actions.has_value());
    CHECK(actions.error().message.find("jump") != std::string::npos);
}

TEST_CASE("InputActions works without any configured actions") {
    const auto config = core::Config::parse("");
    REQUIRE(config.has_value());
    CHECK(InputActions::from_config(config.value()).has_value());
}

namespace {

using input_device::GamepadAxis;
using input_device::GamepadButton;
using input_device::GamepadState;

InputActions gamepad_actions(std::string_view extra = "") {
    const auto config = core::Config::parse(std::format(R"({}
[input.actions]
jump = ["key:space", "gamepad:south"]
left = ["key:a", "gamepad:left_stick_left", "gamepad:dpad_left"]
right = ["key:d", "gamepad:left_stick_right"]
up = ["gamepad:left_stick_up"]
brake = ["gamepad:left_trigger"]
)",
                                                        extra));
    REQUIRE(config.has_value());
    auto actions = InputActions::from_config(config.value());
    REQUIRE_MESSAGE(actions.has_value(), actions.error().message);
    return std::move(actions).value();
}

GamepadState pad_with(GamepadButton button) {
    GamepadState pad;
    pad.buttons[static_cast<std::size_t>(button)] = true;
    return pad;
}

GamepadState pad_at(float x, float y) {
    GamepadState pad;
    pad.axes[static_cast<std::size_t>(GamepadAxis::LeftX)] = x;
    pad.axes[static_cast<std::size_t>(GamepadAxis::LeftY)] = y;
    return pad;
}

} // namespace

TEST_CASE("InputActions presses and releases gamepad buttons") {
    InputActions actions = gamepad_actions();
    const std::array pressed{pad_with(GamepadButton::South)};
    actions.begin_frame();
    actions.apply(pressed);
    CHECK(actions.was_pressed("jump"));
    CHECK(actions.is_down("jump"));
    CHECK(actions.value("jump") == 1.0f);
    CHECK(actions.last_source() == InputActions::Source::Gamepad);

    actions.begin_frame();
    actions.apply(pressed);
    CHECK_FALSE(actions.was_pressed("jump"));
    CHECK(actions.is_down("jump"));

    actions.begin_frame();
    actions.apply(std::span<const GamepadState>{});
    CHECK(actions.was_released("jump"));
    CHECK_FALSE(actions.is_down("jump"));

    actions.apply(press(Key::Space));
    CHECK(actions.last_source() == InputActions::Source::KeyboardMouse);
}

TEST_CASE("InputActions reads sticks past a round deadzone, as values from 0 to 1") {
    InputActions actions = gamepad_actions();

    // Inside the default deadzone of 0.2: nothing.
    actions.apply(std::array{pad_at(0.15f, 0.1f)});
    CHECK(actions.value("right") == 0.0f);
    CHECK(actions.value("up") == 0.0f);

    // Halfway past the deadzone: 0.5, and down.
    actions.begin_frame();
    actions.apply(std::array{pad_at(0.6f, 0.0f)});
    CHECK(actions.value("right") == doctest::Approx(0.5f));
    CHECK(actions.value("left") == 0.0f);
    CHECK(actions.is_down("right"));
    CHECK(actions.axis("left", "right") == doctest::Approx(0.5f));

    // Back a little, to 0.45: still down, so a stick resting near halfway doesn't flicker.
    actions.begin_frame();
    actions.apply(std::array{pad_at(0.56f, 0.0f)});
    CHECK(actions.is_down("right"));
    CHECK_FALSE(actions.was_released("right"));

    // Fully left and up, diagonally: both directions, and never past 1.
    actions.begin_frame();
    actions.apply(std::array{pad_at(-1.0f, 1.0f)});
    CHECK(actions.was_released("right"));
    CHECK(actions.value("left") == doctest::Approx(0.7071f).epsilon(0.01));
    CHECK(actions.value("up") == doctest::Approx(0.7071f).epsilon(0.01));
}

TEST_CASE("InputActions combines every gamepad and binding") {
    InputActions actions = gamepad_actions();
    GamepadState braking;
    braking.axes[static_cast<std::size_t>(GamepadAxis::LeftTrigger)] = 0.55f;
    // One pad on the d-pad, another braking: both count.
    actions.apply(std::array{pad_with(GamepadButton::DpadLeft), braking});
    CHECK(actions.value("left") == 1.0f);
    CHECK(actions.value("brake") == doctest::Approx(0.5f));
}

TEST_CASE("InputActions takes its deadzones from the configuration") {
    InputActions actions = gamepad_actions("[input]\nstick_deadzone = 0.5\ntrigger_deadzone = 0.0");
    actions.apply(std::array{pad_at(0.4f, 0.0f)});
    CHECK(actions.value("right") == 0.0f);

    const auto bad = core::Config::parse("[input]\nstick_deadzone = 1.5\n[input.actions]\n");
    REQUIRE(bad.has_value());
    CHECK_FALSE(InputActions::from_config(bad.value()).has_value());
}

TEST_CASE("InputActions understands every gamepad binding") {
    for (const char* binding :
         {"gamepad:south", "gamepad:east", "gamepad:west", "gamepad:north", "gamepad:a",
          "gamepad:b", "gamepad:x", "gamepad:y", "gamepad:back", "gamepad:guide", "gamepad:start",
          "gamepad:left_stick_click", "gamepad:right_stick_click", "gamepad:left_shoulder",
          "gamepad:right_shoulder", "gamepad:dpad_up", "gamepad:dpad_down", "gamepad:dpad_left",
          "gamepad:dpad_right", "gamepad:left_trigger", "gamepad:right_trigger",
          "gamepad:left_stick_up", "gamepad:left_stick_down", "gamepad:left_stick_left",
          "gamepad:left_stick_right", "gamepad:right_stick_up", "gamepad:right_stick_down",
          "gamepad:right_stick_left", "gamepad:right_stick_right"}) {
        CHECK_MESSAGE(parse_binding(binding).has_value(), binding);
    }
    CHECK_FALSE(parse_binding("gamepad:z").has_value());
    CHECK_FALSE(parse_binding("gamepad:left_stick").has_value());
}

TEST_CASE("InputActions releases gamepad inputs at once, too") {
    InputActions actions = gamepad_actions();
    actions.apply(std::array{pad_at(1.0f, 0.0f)});
    REQUIRE(actions.is_down("right"));
    actions.begin_frame();
    actions.release_all();
    CHECK(actions.was_released("right"));
    CHECK(actions.value("right") == 0.0f);
}

// --- Rebinding (ADR 0074) --------------------------------------------------------------------------

TEST_CASE("InputActions rebinds an action, and names every binding as the configuration does") {
    InputActions actions = make_actions();
    CHECK(actions.bindings("jump") == std::vector<std::string>{"key:space", "mouse:left", "touch"});
    CHECK(actions.bindings("missing").empty());

    const std::vector<std::string> both{"key:k", "gamepad:a"};
    REQUIRE(actions.set_bindings("jump", both).has_value());
    // The Xbox letter is written as the position it names.
    CHECK(actions.bindings("jump") == std::vector<std::string>{"key:k", "gamepad:south"});
    actions.begin_frame();
    actions.apply(press(Key::Space));
    CHECK_FALSE(actions.is_down("jump"));
    actions.apply(press(Key::K));
    CHECK(actions.was_pressed("jump"));

    // Nothing changes for an unknown action or binding.
    const std::vector<std::string> unknown{"key:k", "key:nope"};
    CHECK_FALSE(actions.set_bindings("jump", unknown).has_value());
    CHECK_FALSE(actions.set_bindings("missing", both).has_value());
    CHECK(actions.bindings("jump") == std::vector<std::string>{"key:k", "gamepad:south"});

    // Every binding there is comes back as written.
    std::vector<std::string> every;
    for (char letter = 'a'; letter <= 'z'; ++letter) {
        every.push_back(std::format("key:{}", letter));
    }
    for (int digit = 0; digit <= 9; ++digit) {
        every.push_back(std::format("key:{}", digit));
    }
    for (int function = 1; function <= 12; ++function) {
        every.push_back(std::format("key:f{}", function));
    }
    for (const char* name :
         {"key:space", "key:enter", "key:escape", "key:tab", "key:backspace", "key:delete",
          "key:home", "key:end", "key:left", "key:right", "key:up", "key:down", "key:left_shift",
          "key:right_shift", "key:left_control", "key:right_control", "key:left_alt",
          "key:right_alt", "key:back", "mouse:left", "mouse:right", "mouse:middle", "touch",
          "gamepad:south", "gamepad:east", "gamepad:west", "gamepad:north", "gamepad:back",
          "gamepad:guide", "gamepad:start", "gamepad:left_stick_click",
          "gamepad:right_stick_click", "gamepad:left_shoulder", "gamepad:right_shoulder",
          "gamepad:dpad_up", "gamepad:dpad_down", "gamepad:dpad_left", "gamepad:dpad_right",
          "gamepad:left_stick_up", "gamepad:left_stick_down", "gamepad:left_stick_left",
          "gamepad:left_stick_right", "gamepad:right_stick_up", "gamepad:right_stick_down",
          "gamepad:right_stick_left", "gamepad:right_stick_right", "gamepad:left_trigger",
          "gamepad:right_trigger"}) {
        every.emplace_back(name);
    }
    REQUIRE(actions.set_bindings("fire", every).has_value());
    CHECK(actions.bindings("fire") == every);
}

TEST_CASE("InputActions keeps what differs from the configuration, and reads it back") {
    InputActions actions = make_actions();
    CHECK(actions.saved_bindings().empty());

    const std::vector<std::string> fire{"key:g", "gamepad:right_trigger"};
    REQUIRE(actions.set_bindings("fire", fire).has_value());
    const std::vector<std::string> none;
    REQUIRE(actions.set_bindings("ui_back", none).has_value());
    const std::string saved = actions.saved_bindings();
    CHECK(saved == "[input.actions]\n"
                   "fire = [\"key:g\", \"gamepad:right_trigger\"]\n"
                   "ui_back = []\n");

    // A fresh start reads them over the configuration.
    InputActions next = make_actions();
    CHECK(next.load_bindings(saved).empty());
    CHECK(next.bindings("fire") == fire);
    CHECK(next.bindings("ui_back").empty());
    CHECK(next.bindings("jump") == std::vector<std::string>{"key:space", "mouse:left", "touch"});
    CHECK(next.saved_bindings() == saved);

    // Actions gone from the configuration, and bindings not recognized, are skipped and told.
    InputActions later = make_actions();
    const std::vector<std::string> problems = later.load_bindings(
        "[input.actions]\ndash = [\"key:d\"]\nfire = [\"key:nope\"]\njump = [\"key:j\"]\n");
    CHECK(problems.size() == 2);
    CHECK(later.bindings("fire") == std::vector<std::string>{"key:f"});
    CHECK(later.bindings("jump") == std::vector<std::string>{"key:j"});
    CHECK(later.load_bindings("not toml [").size() == 1);

    // And back to the configuration.
    later.reset_bindings();
    CHECK(later.saved_bindings().empty());
    CHECK(later.bindings("jump") == std::vector<std::string>{"key:space", "mouse:left", "touch"});
}

TEST_CASE("InputActions tells which input was pressed, to bind it") {
    InputActions actions = make_actions();
    actions.begin_frame();
    CHECK_FALSE(actions.pressed_binding().has_value());
    CHECK_FALSE(actions.any_down());

    // Touch is the whole screen, so it isn't one.
    actions.apply(PointerButtonChanged{PointerButton::Touch, true});
    CHECK_FALSE(actions.pressed_binding().has_value());
    CHECK(actions.any_down());
    actions.apply(PointerButtonChanged{PointerButton::Touch, false});

    actions.begin_frame();
    actions.apply(press(Key::Q));
    input_device::GamepadState pad{.id = 1};
    pad.buttons[static_cast<std::size_t>(input_device::GamepadButton::West)] = true;
    pad.axes[static_cast<std::size_t>(input_device::GamepadAxis::RightTrigger)] = 0.9f;
    actions.apply(std::span<const input_device::GamepadState>(&pad, 1));
    CHECK(actions.pressed_binding() == "key:q");
    CHECK(actions.pressed_binding("key:") == "key:q");
    CHECK(actions.pressed_binding("gamepad:") == "gamepad:west");
    CHECK_FALSE(actions.pressed_binding("mouse:").has_value());

    // Only in the frame it went down; held, it is still down.
    actions.begin_frame();
    CHECK_FALSE(actions.pressed_binding().has_value());
    CHECK(actions.any_down());
    actions.apply(release(Key::Q));
    actions.apply(std::span<const input_device::GamepadState>{});
    CHECK_FALSE(actions.any_down());
}

TEST_CASE("Bindings are named for players, face buttons as each gamepad labels them") {
    using input_device::GamepadKind;
    using runtime::binding_label;
    CHECK(binding_label("key:a") == "A");
    CHECK(binding_label("key:7") == "7");
    CHECK(binding_label("key:f11") == "F11");
    CHECK(binding_label("key:left_shift") == "Left Shift");
    CHECK(binding_label("mouse:right") == "Right mouse button");
    CHECK(binding_label("gamepad:a", GamepadKind::Xbox) == "A");
    CHECK(binding_label("gamepad:south", GamepadKind::PlayStation) == "Cross");
    CHECK(binding_label("gamepad:south", GamepadKind::NintendoSwitch) == "B");
    CHECK(binding_label("gamepad:south") == "South button");
    CHECK(binding_label("gamepad:start", GamepadKind::PlayStation) == "Options");
    CHECK(binding_label("gamepad:left_trigger", GamepadKind::Xbox) == "LT");
    CHECK(binding_label("gamepad:right_stick_left") == "Right stick left");
    CHECK(binding_label("gamepad:dpad_up", GamepadKind::Xbox) == "D-pad up");
    CHECK(binding_label("nonsense") == "nonsense");
}

TEST_CASE("The aiming cursor moves the pointer with a stick, faster pushed further") {
    InputActions actions = gamepad_actions("[input.cursor]\nenabled = true\nspeed = 0.5\n");
    const platform::SurfaceSize size{800, 600};
    CHECK(actions.cursor_enabled());
    CHECK(actions.cursor_speed() == doctest::Approx(0.5f));

    // It starts in the middle, and isn't drawn until the player uses a gamepad.
    actions.move_cursor(0.1f, size);
    CHECK(actions.pointer_position().x == doctest::Approx(400.0f));
    CHECK(actions.pointer_position().y == doctest::Approx(300.0f));
    CHECK_FALSE(actions.cursor_visible());

    // All the way: half the screen's height a second. Halfway past the deadzone: a quarter of that.
    const std::array full{pad_at(1.0f, 0.0f)};
    actions.apply(full);
    actions.move_cursor(0.1f, size);
    CHECK(actions.pointer_position().x == doctest::Approx(430.0f));
    CHECK(actions.cursor_visible());
    CHECK(actions.last_source() == InputActions::Source::Gamepad);
    const std::array half{pad_at(0.6f, 0.0f)};
    actions.apply(half);
    actions.move_cursor(0.1f, size);
    CHECK(actions.pointer_position().x == doctest::Approx(437.5f));

    // The right stick aims too, and the cursor stays on the screen.
    GamepadState right;
    right.axes[static_cast<std::size_t>(GamepadAxis::RightY)] = 1.0f;
    actions.apply(std::span<const GamepadState>(&right, 1));
    actions.move_cursor(10.0f, size);
    CHECK(actions.pointer_position().y == doctest::Approx(0.0f));
    actions.apply(std::span<const GamepadState>{});
    actions.move_cursor(0.1f, platform::SurfaceSize{300, 200});
    CHECK(actions.pointer_position().x == doctest::Approx(299.0f));

    // Moving the mouse moves the pointer and hides the cursor, which goes on from there.
    actions.apply(PointerMoved{100.0f, 120.0f});
    CHECK_FALSE(actions.cursor_visible());
    actions.apply(full);
    actions.move_cursor(0.1f, size);
    CHECK(actions.pointer_position().x == doctest::Approx(130.0f));
    CHECK(actions.pointer_position().y == doctest::Approx(120.0f));
    CHECK(actions.cursor_visible());
    // The same position again, as some platforms send, isn't a move of the player's.
    actions.apply(PointerMoved{130.0f, 120.0f});
    CHECK(actions.cursor_visible());

    // Off, the sticks leave the pointer alone.
    actions.set_cursor_enabled(false);
    CHECK_FALSE(actions.cursor_visible());
    actions.move_cursor(0.1f, size);
    CHECK(actions.pointer_position().x == doctest::Approx(130.0f));
}

TEST_CASE("The aiming cursor is off unless turned on, and its settings are checked") {
    InputActions actions = InputActions::from_config(core::Config::parse("").value()).value();
    CHECK_FALSE(actions.cursor_enabled());
    const std::array full{pad_at(1.0f, 0.0f)};
    actions.apply(full);
    actions.move_cursor(0.1f, platform::SurfaceSize{800, 600});
    CHECK(actions.pointer_position().x == doctest::Approx(0.0f));

    // Every project has the cursor's actions, on both sticks.
    CHECK(actions.bindings("cursor_right") ==
          std::vector<std::string>{"gamepad:left_stick_right", "gamepad:right_stick_right"});
    actions.set_pointer_position({50.0f, 60.0f});
    actions.set_cursor_enabled(true);
    actions.move_cursor(0.1f, platform::SurfaceSize{800, 600});
    CHECK(actions.pointer_position().x == doctest::Approx(110.0f));
    CHECK(actions.pointer_position().y == doctest::Approx(60.0f));

    for (const std::string_view bad :
         {"[input.cursor]\nspeed = 0\n", "[input.cursor]\nspeed = \"fast\"\n",
          "[input.cursor]\nenabled = 3\n"}) {
        CAPTURE(bad);
        CHECK_FALSE(InputActions::from_config(core::Config::parse(bad).value()).has_value());
    }
}

TEST_CASE("A project can aim the cursor with its own bindings") {
    InputActions actions = gamepad_actions("[input.cursor]\nenabled = true\n");
    REQUIRE(actions.set_bindings("cursor_down", std::vector<std::string>{"key:s"}).has_value());
    actions.apply(press(Key::S));
    actions.move_cursor(0.25f, platform::SurfaceSize{800, 600});
    CHECK(actions.pointer_position().y == doctest::Approx(450.0f));
    // A key isn't a gamepad, but aiming with the cursor shows it.
    CHECK(actions.cursor_visible());
}
