#pragma once

#include "dream/core/config.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/input_device/input_device.h"
#include "dream/platform/event.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

// Named game actions, so game code never mentions a specific key or button. Bindings come from the
// project configuration, and an action is active when any of its bindings is:
//
//     [input.actions]
//     jump = ["key:space", "mouse:left", "touch"]
//
// Keys are written as "key:a", "key:0", "key:f1", "key:space", "key:enter", "key:escape",
// "key:tab", "key:backspace", "key:delete", "key:home", "key:end", "key:left", "key:right", "key:up", "key:down", "key:left_shift",
// "key:right_shift", "key:left_control", "key:right_control", "key:left_alt", "key:right_alt" and
// "key:back". Pointers are "mouse:left", "mouse:right", "mouse:middle" and "touch".
//
// Gamepads, when the project lists an `input_device` module (ADR 0035), are "gamepad:" and one of:
//
// - the face buttons by position, "south", "east", "west" and "north", or by their Xbox names,
//   "a", "b", "x" and "y";
// - "back", "guide", "start", "left_shoulder", "right_shoulder", "left_stick_click",
//   "right_stick_click", "dpad_up", "dpad_down", "dpad_left" and "dpad_right";
// - "left_trigger" and "right_trigger";
// - a stick pushed one way: "left_stick_up", "left_stick_down", "left_stick_left",
//   "left_stick_right", and the same for "right_stick_".
//
// Triggers and sticks are analog: value() says how far, from 0 to 1, past a deadzone, and the
// action is down from halfway. Every connected gamepad drives the actions. Deadzones come from
//
//     [input]
//     stick_deadzone = 0.2     # Of the stick's reach, around its centre.
//     trigger_deadzone = 0.1
//
// so a game can move with keys and sticks alike:
//
//     [input.actions]
//     move_left = ["key:a", "key:left", "gamepad:left_stick_left", "gamepad:dpad_left"]
//     move_right = ["key:d", "key:right", "gamepad:left_stick_right", "gamepad:dpad_right"]
//
//     const float x = app.input().axis("move_left", "move_right");
//
// Every project also has the actions menus are stepped through with (ADR 0073), bound to the
// gamepad unless the project binds them itself:
//
//     ui_up, ui_down, ui_left, ui_right   the d-pad and the left stick
//     ui_accept                           "gamepad:south"
//     ui_back                             "gamepad:east", for the game to go back a screen with
//
// An empty list, such as `ui_back = []`, leaves one unbound.
//
// Games aimed with the pointer can be aimed with a stick too, through an on-screen cursor
// (ADR 0075): while it is on, the cursor actions move pointer_position(), faster the further they
// are pushed, and UserInterface draws a reticle there while the player last used a gamepad.
//
//     [input.cursor]
//     enabled = true      # On as the game starts; off unless set. See set_cursor_enabled.
//     speed = 1.0         # Screen heights a second, pushed all the way.
//
//     cursor_left, cursor_right, cursor_up, cursor_down   both sticks
//
// Bind a gamepad button to the action that clicks, such as
// `throw = ["mouse:left", "touch", "gamepad:right_trigger"]`. The mouse and touch still move the
// pointer as before.
//
// Players can rebind actions while the game runs (ADR 0074): set_bindings changes an action's
// bindings, pressed_binding catches the next input pressed to bind, and App::save_bindings keeps
// what differs from the configuration in "user:/input_bindings.toml", which the App reads over the
// configuration as it starts.
class InputActions {
public:
    struct PointerPosition {
        float x = 0.0f;
        float y = 0.0f;
    };

    // What the player last pressed something on, for showing the right button prompts.
    enum class Source : std::uint8_t { None, KeyboardMouse, Touch, Gamepad };

    InputActions() = default;

    // Fails if a binding isn't recognized.
    [[nodiscard]] static core::Result<InputActions> from_config(const core::Config& config);

    // --- Rebinding (ADR 0074) ---

    // The action's bindings, each as the configuration writes them, with gamepad face buttons by
    // position ("gamepad:south") and keys in lower case ("key:a"). Empty for an action that isn't
    // in the configuration.
    [[nodiscard]] std::vector<std::string> bindings(std::string_view action) const;

    // Replaces the action's bindings. Fails, changing nothing, for an action that isn't in the
    // configuration or a binding that isn't recognized. An input held as it is bound counts as
    // pressed only once it is let go and pressed again.
    [[nodiscard]] core::Result<void> set_bindings(std::string_view action,
                                                  std::span<const std::string> bindings);

    // Every action back to its bindings in the configuration.
    void reset_bindings();

    // The first input that went down this frame whose binding starts with `prefix`, such as "key:"
    // or "gamepad:", or any for an empty prefix. Touch isn't one, as it is a whole screen.
    [[nodiscard]] std::optional<std::string> pressed_binding(std::string_view prefix = {}) const;

    // Whether any key, button, or analog input past halfway is held, so a game can wait for the
    // player to let go of what started a rebinding before catching the next press.
    [[nodiscard]] bool any_down() const noexcept;

    // The actions whose bindings differ from the configuration's, as the TOML of an
    // [input.actions] table. Empty when none do.
    [[nodiscard]] std::string saved_bindings() const;

    // Applies saved_bindings() text over the configuration's bindings. An action no longer in the
    // configuration, or with a binding not recognized, is skipped and described in the result, so
    // a game updated since the file was written still starts.
    [[nodiscard]] std::vector<std::string> load_bindings(std::string_view toml);

    // Whether the configuration has the action, for code that works with or without it.
    [[nodiscard]] bool has(std::string_view action) const {
        return m_actions.contains(action);
    }

    // The action is held down.
    [[nodiscard]] bool is_down(std::string_view action) const;

    // The action started or ended during this frame. A press and release within one frame
    // reports both.
    [[nodiscard]] bool was_pressed(std::string_view action) const;
    [[nodiscard]] bool was_released(std::string_view action) const;

    // How strongly the action is held, from 0 to 1: 1 for a key or button, and how far a trigger
    // or stick is pushed for analog bindings. The largest of its bindings.
    [[nodiscard]] float value(std::string_view action) const;

    // value(positive) - value(negative), from -1 to 1, such as for moving left and right.
    [[nodiscard]] float axis(std::string_view negative, std::string_view positive) const {
        return value(positive) - value(negative);
    }

    [[nodiscard]] Source last_source() const noexcept {
        return m_last_source;
    }

    // Where the mouse or primary finger last was, or the aiming cursor is, in pixels.
    [[nodiscard]] PointerPosition pointer_position() const noexcept {
        return m_pointer;
    }

    // How far the mouse moved this frame, right and down, while App::set_mouse_captured holds it,
    // for turning a camera (ADR 0159). In the mouse's own counts, several to a millimeter, so scale
    // it by a setting of the player's. Not by the frame's time: it is a distance, not a speed.
    [[nodiscard]] core::Vec2 mouse_moved() const noexcept {
        return m_mouse_moved;
    }

    // Puts the pointer somewhere, such as the aiming cursor in the middle of the screen as a level
    // starts. The mouse or a finger moves it again.
    void set_pointer_position(PointerPosition position) noexcept {
        m_pointer = position;
        m_pointer_placed = true;
    }

    // --- The aiming cursor (ADR 0075) ---

    // While on, the cursor actions move the pointer, and UserInterface steps through no menus with
    // them, so a game turns it on while the player aims and off while a menu is shown.
    void set_cursor_enabled(bool enabled) noexcept {
        m_cursor_enabled = enabled;
    }

    [[nodiscard]] bool cursor_enabled() const noexcept {
        return m_cursor_enabled;
    }

    // Whether to draw the cursor: it is on, and the player last pressed something on a gamepad or
    // moved the cursor, rather than moving the mouse or touching the screen.
    [[nodiscard]] bool cursor_visible() const noexcept {
        return m_cursor_enabled && m_cursor_shown;
    }

    // Screen heights a second, pushed all the way.
    [[nodiscard]] float cursor_speed() const noexcept {
        return m_cursor_speed;
    }

    // Used by the main loop, after the gamepads' state: moves the cursor by `delta_seconds` of the
    // cursor actions, and keeps it on a surface of `size`. Starts it in the middle of the surface
    // if nothing has put the pointer anywhere yet.
    void move_cursor(float delta_seconds, platform::SurfaceSize size) noexcept;

    // Used by the main loop.
    void begin_frame() noexcept;
    void apply(const platform::KeyChanged& event) noexcept;
    void apply(const platform::PointerButtonChanged& event) noexcept;
    void apply(const platform::PointerMoved& event) noexcept;
    // Every connected gamepad's state, once per frame.
    void apply(std::span<const input_device::GamepadState> gamepads) noexcept;

    // Actions don't use these.
    void apply(const platform::PointerWheel& /*event*/) noexcept {}
    void apply(const platform::TextEntered& /*event*/) noexcept {}
    void apply(const platform::TextInputClosed& /*event*/) noexcept {}
    void apply(const platform::DisplayModeChanged& /*event*/) noexcept {}
    void release_all() noexcept;

private:
    static constexpr std::size_t k_key_count = static_cast<std::size_t>(platform::Key::Count);
    static constexpr std::size_t k_pointer_count =
        static_cast<std::size_t>(platform::PointerButton::Count);
    static constexpr std::size_t k_gamepad_button_count =
        static_cast<std::size_t>(input_device::GamepadButton::Count);
    // Each stick's four directions, then the two triggers.
    static constexpr std::size_t k_gamepad_analog_count = 10;

public:
    // Where each kind of input starts among them all, for the bindings' parser.
    static constexpr std::size_t k_first_gamepad_button = k_key_count + k_pointer_count;
    static constexpr std::size_t k_first_gamepad_analog =
        k_first_gamepad_button + k_gamepad_button_count;
    static constexpr std::size_t k_input_count = k_first_gamepad_analog + k_gamepad_analog_count;

private:
    struct InputState {
        bool down = false;
        bool pressed = false;
        bool released = false;
        float value = 0.0f;
    };

    using Bindings = std::vector<std::size_t>;

    template <bool InputState::*Field>
    [[nodiscard]] bool any_binding(std::string_view action) const;

    void set_down(std::size_t input, bool down) noexcept;
    // An analog input, which is down from halfway and up again below 0.4, so a value resting near
    // the threshold doesn't flicker.
    void set_value(std::size_t input, float value) noexcept;
    // The player used a gamepad, or moved the cursor.
    void use_gamepad() noexcept {
        m_last_source = Source::Gamepad;
        m_cursor_shown = true;
    }

    std::map<std::string, Bindings, std::less<>> m_actions;
    // The configuration's bindings, which saved_bindings compares with and reset_bindings restores.
    std::map<std::string, Bindings, std::less<>> m_configured;
    std::array<InputState, k_input_count> m_inputs{};
    PointerPosition m_pointer;
    core::Vec2 m_mouse_moved;
    // Whether anything has put the pointer anywhere, before which the cursor starts in the middle.
    bool m_pointer_placed = false;
    bool m_cursor_enabled = false;
    bool m_cursor_shown = false;
    float m_cursor_speed = 1.0f;
    float m_stick_deadzone = 0.2f;
    float m_trigger_deadzone = 0.1f;
    Source m_last_source = Source::None;
};

// A binding's name to show players, such as "Space", "Left stick up", or a face button by the
// gamepad's own label: "A" on Xbox, "Cross" on PlayStation, "B" on Switch for "gamepad:south".
// The binding itself for one that isn't recognized.
[[nodiscard]] std::string binding_label(
    std::string_view binding, input_device::GamepadKind kind = input_device::GamepadKind::Other);

} // namespace dream::runtime
