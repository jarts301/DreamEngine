#include "dream/runtime/input_actions.h"

#include "dream/core/assert.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

using input_device::GamepadAxis;
using input_device::GamepadButton;
using platform::Key;
using platform::PointerButton;

struct NamedButton {
    std::string_view name;
    GamepadButton button;
};

constexpr NamedButton k_gamepad_buttons[] = {
    {"south", GamepadButton::South},
    {"east", GamepadButton::East},
    {"west", GamepadButton::West},
    {"north", GamepadButton::North},
    {"a", GamepadButton::South},
    {"b", GamepadButton::East},
    {"x", GamepadButton::West},
    {"y", GamepadButton::North},
    {"back", GamepadButton::Back},
    {"guide", GamepadButton::Guide},
    {"start", GamepadButton::Start},
    {"left_stick_click", GamepadButton::LeftStickClick},
    {"right_stick_click", GamepadButton::RightStickClick},
    {"left_shoulder", GamepadButton::LeftShoulder},
    {"right_shoulder", GamepadButton::RightShoulder},
    {"dpad_up", GamepadButton::DpadUp},
    {"dpad_down", GamepadButton::DpadDown},
    {"dpad_left", GamepadButton::DpadLeft},
    {"dpad_right", GamepadButton::DpadRight},
};

// The analog inputs, in the order InputActions keeps them after the gamepad buttons.
constexpr std::string_view k_gamepad_analogs[] = {
    "left_stick_up",  "left_stick_down",  "left_stick_left",  "left_stick_right",
    "right_stick_up", "right_stick_down", "right_stick_left", "right_stick_right",
    "left_trigger",   "right_trigger",
};

struct NamedKey {
    std::string_view name;
    Key key;
};

constexpr NamedKey k_named_keys[] = {
    {"space", Key::Space},
    {"enter", Key::Enter},
    {"escape", Key::Escape},
    {"tab", Key::Tab},
    {"backspace", Key::Backspace},
    {"delete", Key::Delete},
    {"home", Key::Home},
    {"end", Key::End},
    {"left", Key::Left},
    {"right", Key::Right},
    {"up", Key::Up},
    {"down", Key::Down},
    {"left_shift", Key::LeftShift},
    {"right_shift", Key::RightShift},
    {"left_control", Key::LeftControl},
    {"right_control", Key::RightControl},
    {"left_alt", Key::LeftAlt},
    {"right_alt", Key::RightAlt},
    {"back", Key::Back},
};

Key offset_key(Key first, int offset) {
    return static_cast<Key>(static_cast<int>(first) + offset);
}

std::optional<Key> parse_key(std::string_view name) {
    if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z') {
        return offset_key(Key::A, name[0] - 'a');
    }
    if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') {
        return offset_key(Key::Digit0, name[0] - '0');
    }
    if (name.size() == 2 && name[0] == 'f' && name[1] >= '1' && name[1] <= '9') {
        return offset_key(Key::F1, name[1] - '1');
    }
    if (name.size() == 3 && name[0] == 'f' && name[1] == '1' && name[2] >= '0' && name[2] <= '2') {
        return offset_key(Key::F10, name[2] - '0');
    }
    for (const NamedKey& named : k_named_keys) {
        if (named.name == name) {
            return named.key;
        }
    }
    return std::nullopt;
}

std::size_t key_index(Key key) noexcept {
    return static_cast<std::size_t>(key);
}

std::size_t pointer_index(PointerButton button) noexcept {
    return static_cast<std::size_t>(platform::Key::Count) + static_cast<std::size_t>(button);
}

std::optional<std::size_t> parse_binding(std::string_view binding) {
    constexpr std::string_view k_key_prefix = "key:";
    if (binding.starts_with(k_key_prefix)) {
        const std::optional<Key> key = parse_key(binding.substr(k_key_prefix.size()));
        return key.has_value() ? std::optional(key_index(*key)) : std::nullopt;
    }
    if (binding == "mouse:left") {
        return pointer_index(PointerButton::Left);
    }
    if (binding == "mouse:right") {
        return pointer_index(PointerButton::Right);
    }
    if (binding == "mouse:middle") {
        return pointer_index(PointerButton::Middle);
    }
    if (binding == "touch") {
        return pointer_index(PointerButton::Touch);
    }
    constexpr std::string_view k_gamepad_prefix = "gamepad:";
    if (binding.starts_with(k_gamepad_prefix)) {
        const std::string_view name = binding.substr(k_gamepad_prefix.size());
        for (const NamedButton& named : k_gamepad_buttons) {
            if (named.name == name) {
                return InputActions::k_first_gamepad_button + static_cast<std::size_t>(named.button);
            }
        }
        for (std::size_t index = 0; index < std::size(k_gamepad_analogs); ++index) {
            if (k_gamepad_analogs[index] == name) {
                return InputActions::k_first_gamepad_analog + index;
            }
        }
    }
    return std::nullopt;
}

// The binding of each input InputActions tracks, by its index: the inverse of parse_binding.
std::string binding_name(std::size_t input) {
    if (input < InputActions::k_first_gamepad_button) {
        if (input >= static_cast<std::size_t>(Key::Count)) {
            constexpr std::string_view k_pointers[] = {"mouse:left", "mouse:right", "mouse:middle",
                                                       "touch"};
            return std::string(k_pointers[input - static_cast<std::size_t>(Key::Count)]);
        }
        const auto key = static_cast<Key>(input);
        if (key >= Key::A && key <= Key::Z) {
            return std::format("key:{}", static_cast<char>('a' + (key_index(key) - key_index(Key::A))));
        }
        if (key >= Key::Digit0 && key <= Key::Digit9) {
            return std::format("key:{}", key_index(key) - key_index(Key::Digit0));
        }
        if (key >= Key::F1 && key <= Key::F12) {
            return std::format("key:f{}", key_index(key) - key_index(Key::F1) + 1);
        }
        for (const NamedKey& named : k_named_keys) {
            if (named.key == key) {
                return std::format("key:{}", named.name);
            }
        }
        return {};
    }
    if (input < InputActions::k_first_gamepad_analog) {
        const auto button =
            static_cast<GamepadButton>(input - InputActions::k_first_gamepad_button);
        // The first name of each button is its position's, before the Xbox letters.
        for (const NamedButton& named : k_gamepad_buttons) {
            if (named.button == button) {
                return std::format("gamepad:{}", named.name);
            }
        }
        return {};
    }
    return std::format("gamepad:{}", k_gamepad_analogs[input - InputActions::k_first_gamepad_analog]);
}

// Parses each binding, or describes the first that isn't recognized.
core::Result<std::vector<std::size_t>> parse_bindings(std::string_view action,
                                                      std::span<const std::string> bindings) {
    std::vector<std::size_t> inputs;
    for (const std::string& binding : bindings) {
        const std::optional<std::size_t> input = parse_binding(binding);
        if (!input.has_value()) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Input action '{}' has unknown binding '{}'", action, binding)};
        }
        inputs.push_back(*input);
    }
    return inputs;
}

} // namespace

// The menu actions' bindings when a project doesn't give its own.
constexpr std::array<std::pair<std::string_view, std::array<std::string_view, 2>>, 6>
    k_menu_actions{{
        {"ui_up", {"gamepad:dpad_up", "gamepad:left_stick_up"}},
        {"ui_down", {"gamepad:dpad_down", "gamepad:left_stick_down"}},
        {"ui_left", {"gamepad:dpad_left", "gamepad:left_stick_left"}},
        {"ui_right", {"gamepad:dpad_right", "gamepad:left_stick_right"}},
        {"ui_accept", {"gamepad:south", "gamepad:south"}},
        {"ui_back", {"gamepad:east", "gamepad:east"}},
    }};

// The aiming cursor's actions when a project doesn't give its own (ADR 0075).
constexpr std::array<std::pair<std::string_view, std::array<std::string_view, 2>>, 4>
    k_cursor_actions{{
        {"cursor_left", {"gamepad:left_stick_left", "gamepad:right_stick_left"}},
        {"cursor_right", {"gamepad:left_stick_right", "gamepad:right_stick_right"}},
        {"cursor_up", {"gamepad:left_stick_up", "gamepad:right_stick_up"}},
        {"cursor_down", {"gamepad:left_stick_down", "gamepad:right_stick_down"}},
    }};

core::Result<InputActions> InputActions::from_config(const core::Config& config) {
    constexpr std::string_view k_table = "input.actions";

    InputActions actions;
    for (const auto& [key, deadzone] :
         {std::pair{"input.stick_deadzone", &actions.m_stick_deadzone},
          std::pair{"input.trigger_deadzone", &actions.m_trigger_deadzone}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || *value < 0.0 || *value >= 1.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be a number from 0 to below 1", key)};
        }
        *deadzone = static_cast<float>(*value);
    }
    if (config.contains("input.cursor.enabled")) {
        const std::optional<bool> enabled = config.get_bool("input.cursor.enabled");
        if (!enabled.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'input.cursor.enabled' must be true or false"};
        }
        actions.m_cursor_enabled = *enabled;
    }
    if (config.contains("input.cursor.speed")) {
        const std::optional<double> speed = config.get_float("input.cursor.speed");
        if (!speed.has_value() || *speed <= 0.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'input.cursor.speed' must be a number above 0"};
        }
        actions.m_cursor_speed = static_cast<float>(*speed);
    }
    for (const std::string_view name : config.keys_in(k_table)) {
        const auto bindings = config.get_string_list(std::format("{}.{}", k_table, name));
        if (!bindings.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Input action '{}' must be a list of bindings", name)};
        }

        core::Result<std::vector<std::size_t>> inputs = parse_bindings(name, *bindings);
        if (!inputs.has_value()) {
            return inputs.error();
        }
        actions.m_actions[std::string(name)] = std::move(inputs).value();
    }
    // Steps through menus (ADR 0073), and the aiming cursor (ADR 0075), unless the project binds
    // them itself. Keys reach interfaces as keys, so these are the gamepad's.
    const auto add_defaults = [&](const auto& defaults) {
        for (const auto& [name, bindings] : defaults) {
            if (actions.m_actions.contains(name)) {
                continue;
            }
            Bindings& inputs = actions.m_actions[std::string(name)];
            for (const std::string_view binding : bindings) {
                const std::size_t input = parse_binding(binding).value();
                if (std::ranges::find(inputs, input) == inputs.end()) {
                    inputs.push_back(input);
                }
            }
        }
    };
    add_defaults(k_menu_actions);
    add_defaults(k_cursor_actions);
    actions.m_configured = actions.m_actions;
    return actions;
}

std::vector<std::string> InputActions::bindings(std::string_view action) const {
    std::vector<std::string> names;
    if (const auto entry = m_actions.find(action); entry != m_actions.end()) {
        for (const std::size_t input : entry->second) {
            names.push_back(binding_name(input));
        }
    }
    return names;
}

core::Result<void> InputActions::set_bindings(std::string_view action,
                                              std::span<const std::string> bindings) {
    const auto entry = m_actions.find(action);
    if (entry == m_actions.end()) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("Input action '{}' isn't in the configuration", action)};
    }
    core::Result<std::vector<std::size_t>> inputs = parse_bindings(action, bindings);
    if (!inputs.has_value()) {
        return inputs.error();
    }
    entry->second = std::move(inputs).value();
    return {};
}

void InputActions::reset_bindings() {
    m_actions = m_configured;
}

std::optional<std::string> InputActions::pressed_binding(std::string_view prefix) const {
    for (std::size_t input = 0; input < k_input_count; ++input) {
        if (!m_inputs[input].pressed || input == pointer_index(PointerButton::Touch)) {
            continue;
        }
        std::string name = binding_name(input);
        if (!name.empty() && name.starts_with(prefix)) {
            return name;
        }
    }
    return std::nullopt;
}

bool InputActions::any_down() const noexcept {
    return std::ranges::any_of(m_inputs, [](const InputState& input) { return input.down; });
}

std::string InputActions::saved_bindings() const {
    std::string text;
    for (const auto& [action, inputs] : m_actions) {
        const auto configured = m_configured.find(action);
        if (configured != m_configured.end() && configured->second == inputs) {
            continue;
        }
        text += std::format("{} = [", action);
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            text += std::format("{}\"{}\"", index == 0 ? "" : ", ", binding_name(inputs[index]));
        }
        text += "]\n";
    }
    return text.empty() ? text : "[input.actions]\n" + text;
}

std::vector<std::string> InputActions::load_bindings(std::string_view toml) {
    std::vector<std::string> problems;
    const core::Result<core::Config> saved = core::Config::parse(toml);
    if (!saved.has_value()) {
        problems.push_back(saved.error().message);
        return problems;
    }
    constexpr std::string_view k_table = "input.actions";
    for (const std::string_view name : saved.value().keys_in(k_table)) {
        const auto bindings = saved.value().get_string_list(std::format("{}.{}", k_table, name));
        if (!bindings.has_value()) {
            problems.push_back(std::format("Input action '{}' must be a list of bindings", name));
            continue;
        }
        if (const core::Result<void> set = set_bindings(name, *bindings); !set.has_value()) {
            problems.push_back(set.error().message);
        }
    }
    return problems;
}

std::string binding_label(std::string_view binding, input_device::GamepadKind kind) {
    using input_device::GamepadKind;
    const std::optional<std::size_t> parsed = parse_binding(binding);
    if (!parsed.has_value()) {
        return std::string(binding);
    }
    const std::size_t input = *parsed;
    // A label for each family: Xbox, PlayStation, Nintendo Switch, and others.
    const auto by_kind = [kind](std::string_view xbox, std::string_view playstation,
                                std::string_view nintendo, std::string_view other) {
        switch (kind) {
        case GamepadKind::Xbox:
            return std::string(xbox);
        case GamepadKind::PlayStation:
            return std::string(playstation);
        case GamepadKind::NintendoSwitch:
            return std::string(nintendo);
        case GamepadKind::Other:
            break;
        }
        return std::string(other);
    };
    if (input < static_cast<std::size_t>(Key::Count)) {
        const auto key = static_cast<Key>(input);
        if (key >= Key::A && key <= Key::Z) {
            return std::string(1, static_cast<char>('A' + (key_index(key) - key_index(Key::A))));
        }
        if (key >= Key::Digit0 && key <= Key::F12) {
            std::string name = binding_name(input).substr(4);
            name[0] = static_cast<char>(name[0] == 'f' ? 'F' : name[0]);
            return name;
        }
        constexpr std::pair<Key, std::string_view> k_labels[] = {
            {Key::Space, "Space"},         {Key::Enter, "Enter"},
            {Key::Escape, "Escape"},       {Key::Tab, "Tab"},
            {Key::Backspace, "Backspace"}, {Key::Delete, "Delete"},
            {Key::Home, "Home"},           {Key::End, "End"},
            {Key::Left, "Left"},           {Key::Right, "Right"},
            {Key::Up, "Up"},               {Key::Down, "Down"},
            {Key::LeftShift, "Left Shift"},     {Key::RightShift, "Right Shift"},
            {Key::LeftControl, "Left Ctrl"},    {Key::RightControl, "Right Ctrl"},
            {Key::LeftAlt, "Left Alt"},         {Key::RightAlt, "Right Alt"},
            {Key::Back, "Back"},
        };
        for (const auto& [labelled, label] : k_labels) {
            if (labelled == key) {
                return std::string(label);
            }
        }
        return std::string(binding);
    }
    if (input < InputActions::k_first_gamepad_button) {
        constexpr std::string_view k_pointers[] = {"Left mouse button", "Right mouse button",
                                                   "Middle mouse button", "Touch"};
        return std::string(k_pointers[input - static_cast<std::size_t>(Key::Count)]);
    }
    if (input < InputActions::k_first_gamepad_analog) {
        switch (static_cast<GamepadButton>(input - InputActions::k_first_gamepad_button)) {
        case GamepadButton::South:
            return by_kind("A", "Cross", "B", "South button");
        case GamepadButton::East:
            return by_kind("B", "Circle", "A", "East button");
        case GamepadButton::West:
            return by_kind("X", "Square", "Y", "West button");
        case GamepadButton::North:
            return by_kind("Y", "Triangle", "X", "North button");
        case GamepadButton::Back:
            return by_kind("View", "Share", "Minus", "Back");
        case GamepadButton::Guide:
            return by_kind("Xbox button", "PS button", "Home", "Guide");
        case GamepadButton::Start:
            return by_kind("Menu", "Options", "Plus", "Start");
        case GamepadButton::LeftStickClick:
            return by_kind("LS", "L3", "Left stick click", "Left stick click");
        case GamepadButton::RightStickClick:
            return by_kind("RS", "R3", "Right stick click", "Right stick click");
        case GamepadButton::LeftShoulder:
            return by_kind("LB", "L1", "L", "Left shoulder");
        case GamepadButton::RightShoulder:
            return by_kind("RB", "R1", "R", "Right shoulder");
        case GamepadButton::DpadUp:
            return "D-pad up";
        case GamepadButton::DpadDown:
            return "D-pad down";
        case GamepadButton::DpadLeft:
            return "D-pad left";
        case GamepadButton::DpadRight:
            return "D-pad right";
        case GamepadButton::Count:
            break;
        }
        return std::string(binding);
    }
    switch (input - InputActions::k_first_gamepad_analog) {
    case 0:
        return "Left stick up";
    case 1:
        return "Left stick down";
    case 2:
        return "Left stick left";
    case 3:
        return "Left stick right";
    case 4:
        return "Right stick up";
    case 5:
        return "Right stick down";
    case 6:
        return "Right stick left";
    case 7:
        return "Right stick right";
    case 8:
        return by_kind("LT", "L2", "ZL", "Left trigger");
    default:
        return by_kind("RT", "R2", "ZR", "Right trigger");
    }
}

template <bool InputActions::InputState::*Field>
bool InputActions::any_binding(std::string_view action) const {
    const auto entry = m_actions.find(action);
    DREAM_ASSERT(entry != m_actions.end(), "This input action is not in the project configuration");
    if (entry == m_actions.end()) {
        return false;
    }
    return std::ranges::any_of(entry->second, [this](std::size_t input) {
        return m_inputs[input].*Field;
    });
}

bool InputActions::is_down(std::string_view action) const {
    return any_binding<&InputState::down>(action);
}

bool InputActions::was_pressed(std::string_view action) const {
    return any_binding<&InputState::pressed>(action);
}

bool InputActions::was_released(std::string_view action) const {
    return any_binding<&InputState::released>(action);
}

float InputActions::value(std::string_view action) const {
    const auto entry = m_actions.find(action);
    DREAM_ASSERT(entry != m_actions.end(), "This input action is not in the project configuration");
    if (entry == m_actions.end()) {
        return 0.0f;
    }
    float strongest = 0.0f;
    for (const std::size_t input : entry->second) {
        strongest = std::max(strongest, m_inputs[input].value);
    }
    return strongest;
}

void InputActions::begin_frame() noexcept {
    for (InputState& input : m_inputs) {
        input.pressed = false;
        input.released = false;
    }
    m_mouse_moved = {};
}

void InputActions::set_down(std::size_t input, bool down) noexcept {
    InputState& state = m_inputs[input];
    if (state.down == down) {
        return;
    }
    state.down = down;
    state.value = down ? 1.0f : 0.0f;
    (down ? state.pressed : state.released) = true;
}

void InputActions::set_value(std::size_t input, float value) noexcept {
    InputState& state = m_inputs[input];
    state.value = value;
    const bool down = state.down ? value >= 0.4f : value >= 0.5f;
    if (state.down != down) {
        state.down = down;
        (down ? state.pressed : state.released) = true;
        if (down) {
            use_gamepad();
        }
    }
}

void InputActions::apply(const platform::KeyChanged& event) noexcept {
    if (event.key < Key::Count) {
        set_down(key_index(event.key), event.pressed);
        if (event.pressed) {
            m_last_source = Source::KeyboardMouse;
            m_cursor_shown = false;
        }
    }
}

void InputActions::apply(const platform::PointerButtonChanged& event) noexcept {
    if (event.button < PointerButton::Count) {
        set_down(pointer_index(event.button), event.pressed);
        if (event.pressed) {
            m_last_source =
                event.button == PointerButton::Touch ? Source::Touch : Source::KeyboardMouse;
            m_cursor_shown = false;
        }
    }
}

void InputActions::apply(std::span<const input_device::GamepadState> gamepads) noexcept {
    std::array<bool, k_gamepad_button_count> buttons{};
    std::array<float, k_gamepad_analog_count> analogs{};
    const auto past = [](float value, float deadzone) {
        return value <= deadzone ? 0.0f : std::min((value - deadzone) / (1.0f - deadzone), 1.0f);
    };
    for (const input_device::GamepadState& pad : gamepads) {
        for (std::size_t button = 0; button < k_gamepad_button_count; ++button) {
            buttons[button] = buttons[button] || pad.buttons[button];
        }
        // Each stick's deadzone is a circle, so pushing diagonally reaches it as soon as pushing
        // straight does, and the rest of its reach is stretched back to 0 to 1.
        const auto stick = [&](GamepadAxis x_axis, GamepadAxis y_axis, std::size_t first) {
            const float x = pad.axis(x_axis);
            const float y = pad.axis(y_axis);
            const float length = std::sqrt(x * x + y * y);
            if (length <= m_stick_deadzone) {
                return;
            }
            const float scale = past(std::min(length, 1.0f), m_stick_deadzone) / length;
            const float sx = x * scale;
            const float sy = y * scale;
            analogs[first] = std::max(analogs[first], sy);
            analogs[first + 1] = std::max(analogs[first + 1], -sy);
            analogs[first + 2] = std::max(analogs[first + 2], -sx);
            analogs[first + 3] = std::max(analogs[first + 3], sx);
        };
        stick(GamepadAxis::LeftX, GamepadAxis::LeftY, 0);
        stick(GamepadAxis::RightX, GamepadAxis::RightY, 4);
        analogs[8] = std::max(analogs[8], past(pad.axis(GamepadAxis::LeftTrigger), m_trigger_deadzone));
        analogs[9] =
            std::max(analogs[9], past(pad.axis(GamepadAxis::RightTrigger), m_trigger_deadzone));
    }
    for (std::size_t button = 0; button < k_gamepad_button_count; ++button) {
        const std::size_t input = k_first_gamepad_button + button;
        if (buttons[button] && !m_inputs[input].down) {
            use_gamepad();
        }
        set_down(input, buttons[button]);
    }
    for (std::size_t analog = 0; analog < k_gamepad_analog_count; ++analog) {
        set_value(k_first_gamepad_analog + analog, analogs[analog]);
    }
}

void InputActions::apply(const platform::PointerMoved& event) noexcept {
    if (event.moved_x != 0.0f || event.moved_y != 0.0f) {
        m_mouse_moved.x += event.moved_x;
        m_mouse_moved.y += event.moved_y;
        m_last_source = Source::KeyboardMouse;
        m_cursor_shown = false;
    }
    // Some platforms repeat the last position, such as as the window gains focus: no move of the
    // player's, so it leaves the cursor shown.
    if (event.x != m_pointer.x || event.y != m_pointer.y || !m_pointer_placed) {
        m_cursor_shown = false;
    }
    m_pointer = PointerPosition{event.x, event.y};
    m_pointer_placed = true;
}

void InputActions::move_cursor(float delta_seconds, platform::SurfaceSize size) noexcept {
    if (!m_cursor_enabled || size.width == 0 || size.height == 0) {
        return;
    }
    const auto width = static_cast<float>(size.width);
    const auto height = static_cast<float>(size.height);
    if (!m_pointer_placed) {
        m_pointer = PointerPosition{0.5f * width, 0.5f * height};
        m_pointer_placed = true;
    }
    const float x = axis("cursor_left", "cursor_right");
    const float y = axis("cursor_up", "cursor_down");
    if (const float length = std::sqrt(x * x + y * y); length > 0.0f) {
        // Slow pushed a little, for aiming finely, and fast pushed all the way.
        const float push = std::min(length, 1.0f);
        const float distance = m_cursor_speed * height * push * push * delta_seconds;
        m_pointer.x += x / length * distance;
        m_pointer.y += y / length * distance;
        use_gamepad();
    }
    m_pointer.x = std::clamp(m_pointer.x, 0.0f, width - 1.0f);
    m_pointer.y = std::clamp(m_pointer.y, 0.0f, height - 1.0f);
}

void InputActions::release_all() noexcept {
    for (std::size_t input = 0; input < k_input_count; ++input) {
        set_down(input, false);
    }
}

} // namespace dream::runtime
