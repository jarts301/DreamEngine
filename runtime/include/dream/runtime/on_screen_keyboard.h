#pragma once

#include "dream/core/result.h"
#include "dream/ui/game_ui.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class UserInterface;

// When UserInterface shows the engine's keyboard.
enum class OnScreenKeyboardUse : std::uint8_t {
    // When a gamepad accepts a text field, where the system has no keyboard of its own.
    Auto,
    // For every text field, instead of the system's too.
    Always,
    Never,
};

// "auto", "always" and "never", as configuration files have them.
[[nodiscard]] std::string_view to_string(OnScreenKeyboardUse use) noexcept;
[[nodiscard]] std::optional<OnScreenKeyboardUse>
parse_on_screen_keyboard_use(std::string_view name) noexcept;

// The engine's own on-screen keyboard (ADR 0104), for typing with a gamepad or a pointer.
// UserInterface opens and closes it as text fields are typed in, so games don't use it directly.
// It types into the field itself, so the field's own limits hold and its Change and Submit events
// arrive as from any keyboard. It shows at the bottom of the screen, or at the top for a field
// in the lower half.
//
// The engine ships the document with its settings menu. A project may name its own, such as one
// with another alphabet:
//
//     [on_screen_keyboard]
//     use = "auto"                               # Or "always" or "never".
//     document = "assets:/ui/my_keyboard.rml"    # assets:/dream/keyboard.rml if absent.
//
// In it, buttons with the ids dream_key_1, dream_key_2 and so on each type their value attribute,
// such as "a A": a character, and after a space the one Shift gives. They are labeled from it.
// The buttons dream_shift, dream_space, dream_backspace, dream_done and dream_close do as they say,
// and dream_page_symbols and dream_page_accents swap the dream_letters element for dream_symbols
// and dream_accents. It may leave any of them out. dream_keyboard, around it all, gets the class
// dream_top while at the top.
class OnScreenKeyboard {
public:
    static constexpr std::string_view k_document = "assets:/dream/keyboard.rml";

    OnScreenKeyboard() = default;
    OnScreenKeyboard(const OnScreenKeyboard&) = delete;
    OnScreenKeyboard& operator=(const OnScreenKeyboard&) = delete;

    // Loads the document, hidden. Fails if it doesn't load or has no keys.
    [[nodiscard]] core::Result<void> initialize(UserInterface& interface,
                                                std::string_view document = k_document);

    // Types into `field` from now on, which needs an id. With `focus_keys` the keys take the
    // focus, for a gamepad to step through; otherwise the field keeps it. `height` is the
    // interface's.
    void open(const ui::TextField& field, bool focus_keys, std::uint32_t height);

    // Hides it. The field gets the focus back if the keys had it, and loses it otherwise, so
    // clicking it again opens the keyboard again.
    void close();

    [[nodiscard]] bool is_open() const noexcept {
        return m_field.has_value();
    }

    // The field typed in while open.
    [[nodiscard]] const std::optional<ui::TextField>& field() const noexcept {
        return m_field;
    }

    // Whether an event came from the keyboard's document, and if so, does what its key says.
    bool handle(const ui::UiEvent& event);

    // Types in the field, as its keys do.
    void type(std::string_view text);
    void press(platform::Key key);

private:
    enum class Page : std::uint8_t { Letters, Symbols, Accents };

    // What a key types, without and with Shift.
    struct Key {
        std::string plain;
        std::string shifted;
    };

    // Sends an event to the field, then gives the focus back to the keys if they take it.
    void send(const platform::Event& event);
    void show_page(Page page);
    void set_shift(bool shift);

    ui::GameUi* m_ui = nullptr;
    ui::DocumentHandle m_document;
    std::vector<Key> m_keys;
    std::optional<ui::TextField> m_field;
    bool m_focus_keys = false;
    // The button with the focus, while they take it.
    std::string m_focused;
    Page m_page = Page::Letters;
    bool m_shift = false;
};

} // namespace dream::runtime
