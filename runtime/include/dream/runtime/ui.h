#pragma once

#include "dream/core/result.h"
#include "dream/debug_ui/debug_ui.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/on_screen_keyboard.h"
#include "dream/ui/game_ui.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

class App;
class InputActions;
class Localization;
class Renderer;

// Developer tools over the game, from the debug_ui module listed in the project configuration:
//
//     on_start:   overlay.initialize(app, renderer);
//     on_update:  debug_ui::DebugUi& tools = overlay.begin_frame(app, delta);
//                 if (tools.begin_window("Stats")) { tools.text("..."); }
//                 tools.end_window();
//                 overlay.end_frame();
//
// The renderer draws the result over everything else, inside the screen's safe area. Input reaches
// the tools through the App's event bus; check wants_pointer before treating a click as the game's.
// Destroy this before the renderer.
class DebugOverlay {
public:
    DebugOverlay() = default;
    ~DebugOverlay();

    DebugOverlay(const DebugOverlay&) = delete;
    DebugOverlay& operator=(const DebugOverlay&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer);
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer,
                                                std::unique_ptr<debug_ui::DebugUi> backend);

    // Widgets may be used until end_frame.
    debug_ui::DebugUi& begin_frame(App& app, float delta_seconds);
    void end_frame();

    // Hidden tools draw nothing and ignore input, but their widgets can still be called.
    void set_visible(bool visible) noexcept {
        m_visible = visible;
    }

    [[nodiscard]] bool visible() const noexcept {
        return m_visible;
    }

    [[nodiscard]] bool wants_pointer() const;
    [[nodiscard]] bool wants_keyboard() const;

private:
    std::unique_ptr<debug_ui::DebugUi> m_backend;
    Renderer* m_renderer = nullptr;
    App* m_app = nullptr;
    std::vector<Subscription> m_subscriptions;
    core::Vec2 m_origin;
    bool m_visible = true;
    // Whether the platform sends typed text, which a text field being typed in needs.
    bool m_text_input = false;
};

// Turns the menu actions, ui_up, ui_down, ui_left, ui_right and ui_accept, into steps through a
// menu (ADR 0073). A direction held down steps again as a held key does: after 0.4 s, then every
// 0.1 s. Pressing another direction steps that way at once.
class MenuSteps {
public:
    static constexpr float k_repeat_delay = 0.4f;
    static constexpr float k_repeat_interval = 0.1f;

    // The steps to take this frame, in order: at most one direction, then Accept.
    [[nodiscard]] std::span<const ui::Navigation> update(const InputActions& input,
                                                         float delta_seconds);

    // Forgets the direction held, which then steps only once pressed again.
    void release() noexcept {
        m_held = -1;
    }

private:
    std::vector<ui::Navigation> m_steps;
    // The direction held, from the last one pressed, and how long until it steps again.
    std::int8_t m_held = -1;
    float m_until_repeat = 0.0f;
};

// Adds the reticle UserInterface draws at the aiming cursor (ADR 0075) to `list`: a light ring
// with a dark edge around a dot, centred on `centre` and 32 pixels across at a `scale` of 1, so
// it shows on light and dark scenes alike.
void append_reticle(ui::DrawList& list, core::Vec2 centre, float scale);

// Published on the App's event bus by UserInterface::update for each ui::UiEvent.
struct UiEventPublished {
    ui::UiEvent event;
};

// The player-facing interface, from the ui module listed in the project configuration:
//
//     on_start:   interface.initialize(app, renderer);
//                 interface.ui().load_font("assets:/fonts/game.ttf");
//                 auto menu = interface.ui().load_document("assets:/ui/menu.rml");
//                 interface.ui().show(menu.value());
//     on_update:  interface.update(app, delta);
//                 for (const ui::UiEvent& event : interface.ui().events()) { ... }
//
// Documents are laid out inside the screen's safe area, away from status bars and cutouts.
//
// While a text field has the focus, text input is on, so phones and tablets show their keyboard and
// slide the picture up to keep the field in sight. Escape, Back, Enter on a phone, or putting the
// keyboard away takes the focus from the field. A gamepad steps over fields until it accepts one,
// which opens the phone's keyboard, or the engine's own where the system has none (ADR 0104).
//
// Menus are stepped through with the menu actions (ADR 0073): ui_up, ui_down, ui_left and ui_right
// move the focus and ui_accept clicks, and while the player last used a gamepad, a menu shown gets
// the focus on its first element, for style sheets to mark with :focus-visible. Keys reach the
// interface as keys, which RmlUi steps through menus with as well.
//
// While the aiming cursor is on (ADR 0075), the menu actions step through nothing, as the sticks
// aim, and a reticle is drawn at the cursor while the player last used a gamepad. The cursor's
// moves reach the interface as the mouse's do, so wants_pointer says whether it is over the
// interface. Destroy this before the renderer.
class UserInterface {
public:
    UserInterface() = default;
    ~UserInterface();

    UserInterface(const UserInterface&) = delete;
    UserInterface& operator=(const UserInterface&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer);
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer,
                                                std::unique_ptr<ui::GameUi> backend);

    // Whether initialize gave it a ui module, so ui() is valid.
    [[nodiscard]] bool is_initialized() const noexcept {
        return m_backend != nullptr;
    }

    // Valid after initialize.
    [[nodiscard]] ui::GameUi& ui() noexcept {
        return *m_backend;
    }

    // Translates the documents' text through `text` (ADR 0100): each element with a data-text
    // attribute, such as <button id="start" data-text="menu.start">Start</button>, shows its
    // key's text, in documents loaded already and from now on, and again whenever the language
    // changes. The language's font, if the project names one, is loaded for the characters the
    // others lack. `text` must outlive this object. Does nothing when the project lists no
    // languages, so documents keep their own text, or with a ui module that can't translate.
    [[nodiscard]] core::Result<void> use_localization(App& app, const Localization& text);

    // How large the player wants the text (ADR 0102), from 0.5 to 3 times the style sheets'
    // size; 1 until set. It multiplies each document's own font size, its body's, so text that
    // inherits it or is sized in em grows, with boxes sized in em, while sizes in dp stay.
    // Documents are made for it by sizing text in em, letting boxes grow with it, and scrolling
    // what may not fit with overflow: auto and a max-height. Does nothing with a ui module that
    // can't.
    void set_text_scale(float scale);
    [[nodiscard]] float text_scale() const noexcept {
        return m_text_scale;
    }

    // Loads Lato, which the engine's own documents use and bring with them, once. Those that
    // need it call this themselves.
    [[nodiscard]] core::Result<void> load_engine_fonts();

    // Lays out the documents, publishes what the player did, and hands the result to the renderer.
    void update(App& app, float delta_seconds);

    [[nodiscard]] bool wants_pointer() const;

    // Whether the player is typing in a text field, or finished this frame (ADR 0104). The game's
    // keys then belong to the field, and Escape, Back or ui_back put the keyboard away rather than
    // asked to leave the screen.
    [[nodiscard]] bool is_typing() const noexcept {
        return m_typing;
    }

    // When to show the engine's on-screen keyboard, instead of the project's setting.
    void set_on_screen_keyboard(OnScreenKeyboardUse use) noexcept {
        m_keyboard_use = use;
    }

    // While off, the interface takes no input: no keys, pointer or touch, and no menu steps, such
    // as while a settings menu catches the next input to bind (ADR 0074). On by default.
    void set_input_enabled(bool enabled) noexcept {
        m_input_enabled = enabled;
    }

    [[nodiscard]] bool input_enabled() const noexcept {
        return m_input_enabled;
    }

private:
    void forward(App& app, const platform::Event& event);
    // Starts typing in the focused text field, if there is one, with the on-screen keyboard a
    // gamepad needs. Returns whether it did.
    bool accept_field(App& app);
    // The engine's keyboard, loaded the first time. Null if the project has none.
    OnScreenKeyboard* load_keyboard(App& app);
    void close_keyboard();
    void finish_typing();
    void update_text_input(App& app, bool gamepad);

    std::unique_ptr<ui::GameUi> m_backend;
    Renderer* m_renderer = nullptr;
    std::vector<Subscription> m_subscriptions;
    std::optional<Subscription> m_language_changed;
    const Localization* m_text = nullptr;
    // Language fonts already loaded, each loaded once.
    std::vector<std::string> m_fonts;
    float m_text_scale = 1.0f;
    bool m_engine_fonts = false;
    core::Vec2 m_origin;
    // What the platform was last told is typed in.
    std::optional<platform::TextInput> m_text_input;
    OnScreenKeyboard m_keyboard;
    OnScreenKeyboardUse m_keyboard_use = OnScreenKeyboardUse::Auto;
    bool m_keyboard_loaded = false;
    bool m_keyboard_failed = false;
    // The field a gamepad accepted, and the last one seen with the focus. 0 for none.
    std::uint64_t m_accepted_field = 0;
    std::uint64_t m_focused_field = 0;
    bool m_typing = false;
    // Whether typing ended since the last update.
    bool m_typing_ended = false;
    std::uint32_t m_height = 0;
    // The backend's events of the last update, copied before they are published.
    std::vector<ui::UiEvent> m_events;
    MenuSteps m_steps;
    bool m_input_enabled = true;
    // Where the interface was last told the cursor is, while it is shown.
    std::optional<core::Vec2> m_cursor_sent;
    ui::DrawList m_reticle;
    bool m_reticle_drawn = false;
};

} // namespace dream::runtime
