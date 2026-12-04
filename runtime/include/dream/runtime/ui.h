#pragma once

#include "dream/core/result.h"
#include "dream/debug_ui/debug_ui.h"
#include "dream/runtime/event_bus.h"
#include "dream/ui/game_ui.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

class App;
class InputActions;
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
// Documents are laid out inside the screen's safe area, away from status bars and cutouts. It also
// turns text input on while a text field has focus. Menus are stepped through with the menu actions
// (ADR 0073): ui_up, ui_down, ui_left and ui_right move the focus and ui_accept clicks, and while
// the player last used a gamepad, a menu shown gets the focus on its first element, for style
// sheets to mark with :focus-visible. Keys reach the interface as keys, which RmlUi steps through
// menus with as well. Destroy this before the renderer.
class UserInterface {
public:
    UserInterface() = default;
    ~UserInterface();

    UserInterface(const UserInterface&) = delete;
    UserInterface& operator=(const UserInterface&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer);
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer,
                                                std::unique_ptr<ui::GameUi> backend);

    // Valid after initialize.
    [[nodiscard]] ui::GameUi& ui() noexcept {
        return *m_backend;
    }

    // Lays out the documents, publishes what the player did, and hands the result to the renderer.
    void update(App& app, float delta_seconds);

    [[nodiscard]] bool wants_pointer() const;

    // While off, the interface takes no input: no keys, pointer or touch, and no menu steps, such
    // as while a settings menu catches the next input to bind (ADR 0074). On by default.
    void set_input_enabled(bool enabled) noexcept {
        m_input_enabled = enabled;
    }

    [[nodiscard]] bool input_enabled() const noexcept {
        return m_input_enabled;
    }

private:
    std::unique_ptr<ui::GameUi> m_backend;
    Renderer* m_renderer = nullptr;
    std::vector<Subscription> m_subscriptions;
    core::Vec2 m_origin;
    bool m_text_input = false;
    // The backend's events of the last update, copied before they are published.
    std::vector<ui::UiEvent> m_events;
    MenuSteps m_steps;
    bool m_input_enabled = true;
};

} // namespace dream::runtime
