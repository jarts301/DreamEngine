// A game's interface (docs/adr/0012): a title menu, a settings screen and a HUD, each an RML
// document styled by RCSS and drawn by the `ui` module over the 3D scene. The game shows and hides
// documents, changes text and classes to update them, and reacts to the player's clicks and changes
// through the events the interface publishes.
//
// Escape, Android's back gesture or a gamepad's start button pauses the game. A gamepad steps
// through the menus with its d-pad or left stick, and its south button clicks; its east button goes
// back a screen (ADR 0073). The Controls screen rebinds actions, kept for the next run (ADR 0074);
// holding Spin, space or a gamepad's west button, spins the crates faster, and holding a finger or
// the mouse on one of them spins that one.
//
// Its text is in English and Spanish (ADR 0100): the documents mark theirs with data-text keys,
// which the interface translates, and the game sets the rest through Localization. It starts in
// the system's language, and the title's Language button switches between the two.

#include "dream/runtime/ui.h"
#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;

namespace {

constexpr int k_health_cells = 10;

// The actions the Controls screen rebinds, by its cells' ids: "key_" and "pad_" before the action,
// for its key and its gamepad binding. Accept has no key cell: keys reach menus as keys, so Enter
// clicks there already (ADR 0073).
struct Rebindable {
    std::string_view action;
    bool key;
};
constexpr Rebindable k_rebindable[] = {
    {"pause", true}, {"spin", true}, {"ui_accept", false}, {"ui_back", true}};

// How long the Controls screen waits for a press to bind before giving up.
constexpr float k_capture_seconds = 5.0f;

class Interface final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        // Before the documents load, so they are translated as they do.
        if (auto ready = m_text.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.use_localization(app, m_text); !ready.has_value()) {
            return ready;
        }
        // What the game sets itself follows the language too.
        m_language_events = app.events().subscribe<runtime::LanguageChanged>(
            [this, &app](const runtime::LanguageChanged&) { refresh_labels(app); });
        ui::GameUi& ui = m_interface.ui();
        for (const char* font :
             {"assets:/fonts/LatoLatin-Regular.ttf", "assets:/fonts/LatoLatin-Bold.ttf"}) {
            if (auto loaded = ui.load_font(font); !loaded.has_value()) {
                return loaded;
            }
        }
        for (auto [path, document] : {std::pair{"assets:/ui/title.rml", &m_title},
                                      std::pair{"assets:/ui/settings.rml", &m_settings},
                                      std::pair{"assets:/ui/controls.rml", &m_controls},
                                      std::pair{"assets:/ui/hud.rml", &m_hud}}) {
            auto loaded = ui.load_document(path);
            if (!loaded.has_value()) {
                return loaded.error();
            }
            *document = loaded.value();
            ++m_documents;
        }
        refresh_labels(app);

        auto world = app.scenes().load("assets:/scenes/backdrop.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_crates = {m_world->find("crate_left"), m_world->find("crate_right")};

        // The interface publishes what the player did on the App's event bus.
        m_events = app.events().subscribe<runtime::UiEventPublished>(
            [this, &app](const runtime::UiEventPublished& published) {
                on_ui_event(app, published.event);
            });

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // Checks compare a picture: a moment into a game, with the settings open over it.
        if (config.get_bool("demo.hold").value_or(false)) {
            m_hold = true;
            m_seconds = 47.5;
        }
        const std::string screen(config.get_string("demo.screen").value_or("title"));
        if (screen == "settings" || screen == "controls") {
            start_playing();
            open_settings();
            if (screen == "controls") {
                open_controls(app);
            }
        } else {
            ui.show(m_title);
            m_screen = "title";
        }
        update_hud();
        // Checks step through the menu as a gamepad would, such as ["down", "right"].
        for (const std::string& step : config.get_string_list("demo.steps").value_or(
                 std::vector<std::string>{})) {
            const std::optional<ui::Navigation> navigation =
                step == "up"       ? std::optional(ui::Navigation::Up)
                : step == "down"   ? std::optional(ui::Navigation::Down)
                : step == "left"   ? std::optional(ui::Navigation::Left)
                : step == "right"  ? std::optional(ui::Navigation::Right)
                : step == "accept" ? std::optional(ui::Navigation::Accept)
                                   : std::nullopt;
            if (!navigation.has_value()) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("Unknown step '{}' in demo.steps", step)};
            }
            ui.navigate(*navigation);
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto seconds = static_cast<float>(time.delta_seconds);
        // The interface sees input first, and publishes its events during this call.
        m_interface.update(app, seconds);
        if (m_capture.has_value()) {
            // The next press is the binding, not the game's.
            update_capture(app, seconds);
        } else {
            if (app.input().was_pressed("pause") && m_screen == "game") {
                pause();
            }
            // Back a screen: from the controls to the settings, from the settings to the title,
            // and from the title to a game under way.
            if (app.input().was_pressed("ui_back")) {
                if (m_screen == "controls") {
                    close_controls();
                } else if (m_screen == "settings") {
                    close_settings();
                } else if (m_screen == "title" && m_playing) {
                    start_playing();
                }
            }
        }
        if (m_screen == "game" && !m_hold) {
            m_seconds += time.delta_seconds;
            update_hud();
        }
        if (!m_hold) {
            // The crate under the finger or mouse spins by itself, found by its model as it has no
            // physics body (ADR 0149).
            runtime::Entity held = runtime::k_no_entity;
            if (m_screen == "game" && app.input().is_down("touch") &&
                !m_interface.wants_pointer()) {
                const auto pointer = app.input().pointer_position();
                if (const auto ray = runtime::camera_ray(*m_world, app.surface_size(),
                                                         core::Vec2{pointer.x, pointer.y})) {
                    const auto hit = runtime::pick_model(*m_world, *ray);
                    held = hit.has_value() ? hit->entity : runtime::k_no_entity;
                }
            }
            const float speed =
                !m_capture.has_value() && app.input().is_down("spin") ? 4.0f : 0.4f;
            for (runtime::Entity crate : m_crates) {
                if (crate != runtime::k_no_entity) {
                    auto& rotation = m_world->registry().get<runtime::Transform>(crate).rotation;
                    rotation = core::normalized(
                        core::quat_from_axis_angle(core::Vec3{0.0f, 1.0f, 0.0f},
                                                   (crate == held ? 4.0f : speed) * seconds) *
                        rotation);
                }
            }
        }
        m_world->update_transforms();
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.35f, 0.3f, 0.4f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} screen={} documents={} language={}", m_frames, m_screen,
                        m_documents, m_text.language().empty() ? "none" : m_text.language());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void on_ui_event(runtime::App& app, const ui::UiEvent& event) {
        ui::GameUi& ui = m_interface.ui();
        if (event.kind == ui::UiEvent::Kind::Click) {
            if (event.element_id == "play") {
                start_playing();
            } else if (event.element_id == "settings") {
                open_settings();
            } else if (event.element_id == "back") {
                close_settings();
            } else if (event.element_id == "controls") {
                open_controls(app);
            } else if (event.element_id == "controls_back") {
                close_controls();
            } else if (event.element_id == "reset") {
                app.input().reset_bindings();
                save_bindings(app);
                show_bindings(app);
            } else if (event.element_id.starts_with("key_") ||
                       event.element_id.starts_with("pad_")) {
                start_capture(event.element_id);
            } else if (event.element_id == "language") {
                next_language();
            } else if (event.element_id == "quit") {
                app.request_quit();
            } else if (event.element_id == "pause") {
                pause();
            }
        } else if (event.kind == ui::UiEvent::Kind::Change) {
            if (event.element_id == "music" || event.element_id == "effects") {
                // A slider's value comes as text, from 0 to 1.
                const double value = std::strtod(event.value.c_str(), nullptr);
                (void)ui.set_text(m_settings, std::format("{}_amount", event.element_id),
                                  std::format("{:.0f}%", value * 100.0));
            } else if (event.element_id == "show_timer") {
                // A checkbox's value is empty when it is off.
                m_show_timer = !event.value.empty();
                (void)ui.set_class(m_hud, "timer_box", "hidden", !m_show_timer);
            }
        }
    }

    void start_playing() {
        ui::GameUi& ui = m_interface.ui();
        ui.hide(m_title);
        ui.show(m_hud);
        m_screen = "game";
        m_playing = true;
        // Once a game is under way, the title menu resumes it.
        (void)ui.set_text(m_title, "play", m_text.text("menu.resume"));
    }

    // The labels the game sets itself, in the language in use: the documents' data-text
    // elements the interface translates itself.
    void refresh_labels(runtime::App& app) {
        (void)m_interface.ui().set_text(m_title, "play",
                                        m_text.text(m_playing ? "menu.resume" : "menu.play"));
        show_bindings(app);
    }

    // The next of the project's languages, after the one in use. The interface's documents and
    // refresh_labels follow through LanguageChanged.
    void next_language() {
        const std::span<const std::string> languages = m_text.languages();
        const auto current = std::ranges::find(languages, m_text.language());
        if (languages.empty() || current == languages.end()) {
            return;
        }
        const std::string& next =
            std::next(current) == languages.end() ? languages.front() : *std::next(current);
        if (const core::Result<void> switched = m_text.set_language(next); !switched.has_value()) {
            DREAM_LOG_WARNING("{}", switched.error().message);
        }
    }

    void open_settings() {
        ui::GameUi& ui = m_interface.ui();
        ui.hide(m_title);
        ui.show(m_settings);
        m_screen = "settings";
    }

    void close_settings() {
        ui::GameUi& ui = m_interface.ui();
        ui.hide(m_settings);
        ui.show(m_title);
        m_screen = "title";
    }

    void open_controls(runtime::App& app) {
        ui::GameUi& ui = m_interface.ui();
        ui.hide(m_settings);
        show_bindings(app);
        ui.show(m_controls);
        m_screen = "controls";
    }

    void close_controls() {
        ui::GameUi& ui = m_interface.ui();
        ui.hide(m_controls);
        ui.show(m_settings);
        m_screen = "settings";
    }

    // Each cell shows its action's first binding of its kind, named as the gamepad in hand names
    // its buttons.
    void show_bindings(runtime::App& app) {
        const input_device::GamepadKind kind = app.gamepads().empty()
                                                   ? input_device::GamepadKind::Other
                                                   : app.gamepads().front().kind;
        for (const Rebindable& row : k_rebindable) {
            const std::vector<std::string> bindings = app.input().bindings(row.action);
            for (const std::string_view prefix : {"key:", "gamepad:"}) {
                if (prefix == "key:" && !row.key) {
                    continue;
                }
                const auto found = std::ranges::find_if(
                    bindings, [&](const std::string& binding) { return binding.starts_with(prefix); });
                (void)m_interface.ui().set_text(m_controls, cell_id(prefix, row.action),
                                                found == bindings.end()
                                                    ? m_text.text("controls.none")
                                                    : runtime::binding_label(*found, kind));
            }
        }
    }

    static std::string cell_id(std::string_view prefix, std::string_view action) {
        return std::format("{}_{}", prefix == "key:" ? "key" : "pad", action);
    }

    // Clicking a cell waits for the player to let go of what clicked it, then binds the next key,
    // or gamepad input, pressed. Anything else pressed, or waiting too long, leaves it as it was.
    void start_capture(std::string_view cell) {
        const bool key = cell.starts_with("key_");
        m_capture = Capture{
            .action = std::string(cell.substr(4)),
            .prefix = key ? "key:" : "gamepad:",
            .cell = std::string(cell),
        };
        m_interface.set_input_enabled(false);
        (void)m_interface.ui().set_text(
            m_controls, m_capture->cell,
            m_text.text(key ? "controls.press_key" : "controls.press_button"));
    }

    void update_capture(runtime::App& app, float seconds) {
        runtime::InputActions& input = app.input();
        Capture& capture = *m_capture;
        if (!capture.released) {
            capture.released = !input.any_down();
            return;
        }
        if (const std::optional<std::string> binding = input.pressed_binding(capture.prefix)) {
            bind(app, capture.action, capture.prefix, *binding);
        } else if (!input.pressed_binding().has_value() &&
                   (capture.seconds_left -= seconds) > 0.0f) {
            return;
        }
        m_capture.reset();
        m_interface.set_input_enabled(true);
        show_bindings(app);
    }

    // Puts `binding` in place of the action's first binding of its kind. Another action on the
    // screen bound to it takes the one it replaces, so the two swap.
    void bind(runtime::App& app, std::string_view action, std::string_view prefix,
              const std::string& binding) {
        runtime::InputActions& input = app.input();
        std::vector<std::string> own = input.bindings(action);
        const auto replaced = std::ranges::find_if(
            own, [&](const std::string& existing) { return existing.starts_with(prefix); });
        const std::optional<std::string> old =
            replaced == own.end() ? std::nullopt : std::optional(*replaced);
        for (const Rebindable& row : k_rebindable) {
            if (row.action == action) {
                continue;
            }
            std::vector<std::string> other = input.bindings(row.action);
            const auto taken = std::ranges::find(other, binding);
            if (taken == other.end()) {
                continue;
            }
            if (old.has_value()) {
                *taken = *old;
            } else {
                other.erase(taken);
            }
            (void)input.set_bindings(row.action, other);
        }
        if (replaced != own.end()) {
            *replaced = binding;
        } else {
            own.push_back(binding);
        }
        (void)input.set_bindings(action, own);
        save_bindings(app);
    }

    static void save_bindings(runtime::App& app) {
        if (const core::Result<void> saved = app.save_bindings(); !saved.has_value()) {
            DREAM_LOG_WARNING("The bindings weren't saved: {}", saved.error().message);
        }
    }

    void pause() {
        m_interface.ui().show(m_title);
        m_screen = "title";
    }

    // Health rises and falls, as if the player were hit and healed; score and time count up.
    void update_hud() {
        ui::GameUi& ui = m_interface.ui();
        const auto health = static_cast<int>(std::lround(6.0 + 4.0 * std::sin(m_seconds * 0.4)));
        if (health != m_shown_health) {
            m_shown_health = health;
            for (int cell = 0; cell < k_health_cells; ++cell) {
                const std::string id = std::format("cell{}", cell);
                (void)ui.set_class(m_hud, id, "on", cell < health);
                (void)ui.set_class(m_hud, id, "low", health <= 3);
            }
        }
        const auto whole_seconds = static_cast<int>(m_seconds);
        if (whole_seconds != m_shown_seconds) {
            m_shown_seconds = whole_seconds;
            (void)ui.set_text(m_hud, "timer",
                              std::format("{}:{:02}", whole_seconds / 60, whole_seconds % 60));
            (void)ui.set_text(m_hud, "score", std::to_string(whole_seconds * 25));
        }
    }

    // Before the interface, which translates through it.
    runtime::Localization m_text;
    runtime::Renderer m_renderer;
    runtime::UserInterface m_interface;
    ui::DocumentHandle m_title;
    ui::DocumentHandle m_settings;
    ui::DocumentHandle m_hud;
    ui::DocumentHandle m_controls;
    // A binding being caught: for which action and kind of input, in which cell.
    struct Capture {
        std::string action;
        std::string prefix;
        std::string cell;
        bool released = false;
        float seconds_left = k_capture_seconds;
    };
    std::optional<Capture> m_capture;
    runtime::Subscription m_events;
    runtime::Subscription m_language_events;
    std::unique_ptr<runtime::World> m_world;
    std::vector<runtime::Entity> m_crates;
    std::string m_screen;
    double m_seconds = 0.0;
    int m_shown_health = -1;
    int m_shown_seconds = -1;
    int m_documents = 0;
    bool m_show_timer = true;
    bool m_hold = false;
    bool m_playing = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Interface>();
}
