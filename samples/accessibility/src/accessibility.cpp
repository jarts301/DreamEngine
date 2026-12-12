// Accessibility options (ADR 0102): two sailors talk in subtitles, and the engine's settings menu
// turns those on and off, sizes them, and sizes the rest of the text. The title screen's style
// sheet shows how a document is made for text of any size.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/settings_menu.h"
#include "dream/runtime/subtitles.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <string_view>

using namespace dream;

namespace {

struct Said {
    // Names aren't translated. Empty for a sound.
    std::string_view speaker;
    std::string_view text;
};
constexpr std::array<Said, 4> k_talk{{
    {"Ana", "talk.1"},
    {"Tom", "talk.2"},
    {"", "talk.3"},
    {"Ana", "talk.4"},
}};
// Between one line and the next.
constexpr float k_pause = 2.0f;

class AccessibilityGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);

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
        // Before the menus, which are drawn over it.
        if (auto ready = m_subtitles.initialize(app, m_interface); !ready.has_value()) {
            return ready;
        }
        // Applies the player's saved choices.
        if (auto ready = m_settings.initialize(
                app, m_interface, {.text = &m_text, .subtitles = &m_subtitles, .text_size = true});
            !ready.has_value()) {
            return ready;
        }
        if (const auto scale = config.get_float("demo.text_scale")) {
            m_interface.set_text_scale(static_cast<float>(*scale));
        }
        auto title = m_interface.ui().load_document("assets:/ui/title.rml");
        if (!title.has_value()) {
            return title.error();
        }
        m_title = title.value();

        m_ui_events = app.events().subscribe<runtime::UiEventPublished>(
            [this, &app](const runtime::UiEventPublished& published) {
                if (published.event.document != m_title ||
                    published.event.kind != ui::UiEvent::Kind::Click) {
                    return;
                }
                if (published.event.element_id == "talk") {
                    m_subtitles.clear();
                    m_next_line = 0;
                    m_until_next = 0.0f;
                } else if (published.event.element_id == "settings") {
                    m_interface.ui().hide(m_title);
                    m_settings.open();
                } else if (published.event.element_id == "quit") {
                    app.request_quit();
                }
            });
        m_closed = app.events().subscribe<runtime::SettingsMenuClosed>(
            [this](const runtime::SettingsMenuClosed&) { m_interface.ui().show(m_title); });

        // The checks' lines, which stay.
        if (config.get_bool("demo.talk").value_or(false)) {
            for (std::size_t index = 0; index < runtime::Subtitles::k_lines; ++index) {
                m_subtitles.show(m_text.text(k_talk[index].text),
                                 {.speaker = k_talk[index].speaker, .seconds = 3600.0f});
            }
        }
        if (config.get_bool("demo.open").value_or(false)) {
            m_settings.open();
        } else {
            m_interface.ui().show(m_title);
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto delta = static_cast<float>(time.delta_seconds);
        talk(delta);
        m_subtitles.update(delta);
        m_interface.update(app, delta);
        if (m_settings.is_open() &&
            (app.input().was_pressed("back") || app.input().was_pressed("ui_back"))) {
            m_settings.close();
            m_interface.ui().show(m_title);
        }
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.35f, 0.45f, 0.55f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} language={} text={}% subtitles={} lines={}", m_frames,
                        m_text.language().empty() ? "none" : m_text.language(),
                        std::lround(m_interface.text_scale() * 100.0f),
                        m_subtitles.enabled() ? "on" : "off", m_subtitles.line_count());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // Says the next line when the one before has been said.
    void talk(float delta_seconds) {
        if (m_next_line == k_talk.size()) {
            return;
        }
        m_until_next -= delta_seconds;
        if (m_until_next <= 0.0f) {
            const Said& said = k_talk[m_next_line++];
            m_subtitles.show(m_text.text(said.text), {.speaker = said.speaker});
            m_until_next = k_pause;
        }
    }

    // Before the interface, the subtitles and the menu, which use them.
    runtime::Localization m_text;
    runtime::Renderer m_renderer;
    runtime::UserInterface m_interface;
    runtime::Subtitles m_subtitles;
    runtime::SettingsMenu m_settings;
    runtime::World m_world;
    ui::DocumentHandle m_title;
    runtime::Subscription m_ui_events;
    runtime::Subscription m_closed;
    std::size_t m_next_line = k_talk.size();
    float m_until_next = 0.0f;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<AccessibilityGame>();
}
