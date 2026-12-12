// Text fields and on-screen keyboards (ADR 0104): a player's card to fill in, over a turning scene.
// On a phone or tablet the system's keyboard opens, with the keys each field needs and the picture
// slid up to keep the field in sight. On a PC a gamepad opens the engine's own keyboard by
// accepting a field, and the button beside the card shows it for every field, on a phone too.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <utility>

using namespace dream;

namespace {

class TextFieldsGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_check_field = std::string(config.get_string("demo.field").value_or(""));
        m_check_text = std::string(config.get_string("demo.text").value_or(""));

        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_text.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.use_localization(app, m_text); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.load_engine_fonts(); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/backdrop.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        auto card = m_interface.ui().load_document("assets:/ui/card.rml");
        if (!card.has_value()) {
            return card.error();
        }
        m_card = card.value();
        m_interface.ui().show(m_card);

        m_events = app.events().subscribe<runtime::UiEventPublished>(
            [this, &app](const runtime::UiEventPublished& published) {
                on_event(app, published.event);
            });
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        // The checks' typing, as from a real keyboard.
        if (m_frames == 2 && !m_check_field.empty()) {
            (void)m_interface.ui().focus(m_card, m_check_field);
        } else if (m_frames == 4 && !m_check_text.empty()) {
            app.events().publish(platform::TextEntered{m_check_text});
        }
        m_interface.update(app, static_cast<float>(time.delta_seconds));
        // While typing, these put the keyboard away instead.
        if (!m_interface.is_typing() && app.input().was_pressed("back")) {
            app.request_quit();
        }
        m_world->update_transforms();
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format("frames={} draws={} changes={} name={}", m_frames,
                                               m_renderer.last_draw_count(), m_changes, m_name);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void on_event(runtime::App& app, const ui::UiEvent& event) {
        if (event.document != m_card) {
            return;
        }
        ui::GameUi& ui = m_interface.ui();
        switch (event.kind) {
        case ui::UiEvent::Kind::Change:
            ++m_changes;
            if (event.element_id == "name") {
                m_name = event.value;
                (void)ui.set_text(m_card, "shown_name", m_name);
            } else if (event.element_id == "motto") {
                (void)ui.set_text(m_card, "shown_motto", event.value);
            }
            break;
        case ui::UiEvent::Kind::Submit:
            DREAM_LOG_INFO("Submitted: {}", event.element_id);
            break;
        case ui::UiEvent::Kind::Click:
            if (event.element_id == "engine") {
                m_engine = !m_engine;
                m_interface.set_on_screen_keyboard(m_engine ? runtime::OnScreenKeyboardUse::Always
                                                            : runtime::OnScreenKeyboardUse::Auto);
                (void)ui.set_class(m_card, "engine", "on", m_engine);
            } else if (event.element_id == "quit") {
                app.request_quit();
            }
            break;
        }
    }

    // Before the interface, which uses it.
    runtime::Localization m_text;
    runtime::Renderer m_renderer;
    runtime::UserInterface m_interface;
    std::unique_ptr<runtime::World> m_world;
    ui::DocumentHandle m_card;
    runtime::Subscription m_events;
    bool m_engine = false;
    std::string m_name;
    std::string m_check_field;
    std::string m_check_text;
    std::int64_t m_changes = 0;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<TextFieldsGame>();
}
