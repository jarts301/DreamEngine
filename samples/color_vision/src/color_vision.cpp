// Color vision (ADR 0103): a harvest whose ripe and unripe fruit color-blind players confuse. The
// engine's settings menu offers a filter for each kind of color blindness, over the scene and the
// interface alike, and the panel's button shows the picture as those players see it, for a game's
// makers to check their colors.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/color_filter.h"
#include "dream/runtime/game.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/settings_menu.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <utility>

using namespace dream;

namespace {

class ColorVisionGame final : public runtime::Game {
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
        // Applies the filter the player chose in an earlier run.
        if (auto ready = m_settings.initialize(app, m_interface,
                                               {.text = &m_text, .renderer = &m_renderer});
            !ready.has_value()) {
            return ready;
        }
        // The checks' filter.
        if (const auto name = config.get_string("demo.vision")) {
            runtime::ColorFilter filter;
            filter.vision =
                runtime::parse_color_vision(*name).value_or(runtime::ColorVision::Typical);
            filter.simulate = config.get_bool("demo.simulate").value_or(false);
            m_renderer.set_color_filter(filter);
        }

        auto world = app.scenes().load("assets:/scenes/harvest.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        auto panel = m_interface.ui().load_document("assets:/ui/panel.rml");
        if (!panel.has_value()) {
            return panel.error();
        }
        m_panel = panel.value();
        m_interface.ui().show(m_panel);

        m_ui_events = app.events().subscribe<runtime::UiEventPublished>(
            [this, &app](const runtime::UiEventPublished& published) {
                if (published.event.document != m_panel ||
                    published.event.kind != ui::UiEvent::Kind::Click) {
                    return;
                }
                if (published.event.element_id == "simulate") {
                    toggle_simulation();
                } else if (published.event.element_id == "settings") {
                    m_interface.ui().hide(m_panel);
                    m_settings.open();
                } else if (published.event.element_id == "quit") {
                    app.request_quit();
                }
            });
        m_closed = app.events().subscribe<runtime::SettingsMenuClosed>(
            [this](const runtime::SettingsMenuClosed&) { m_interface.ui().show(m_panel); });
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        m_interface.update(app, static_cast<float>(time.delta_seconds));
        m_world->update_transforms();
        if (m_settings.is_open() &&
            (app.input().was_pressed("back") || app.input().was_pressed("ui_back"))) {
            m_settings.close();
            m_interface.ui().show(m_panel);
        }
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const runtime::ColorFilter& filter = m_renderer.color_filter();
        const std::string report = std::format(
            "frames={} draws={} vision={} strength={}% simulated={}", m_frames,
            m_renderer.last_draw_count(), runtime::to_string(filter.vision),
            std::lround(filter.strength * 100.0f), filter.simulate ? "yes" : "no");
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // Between helping these players and seeing as they do. Without a filter chosen, of the most
    // common kind.
    void toggle_simulation() {
        runtime::ColorFilter filter = m_renderer.color_filter();
        filter.simulate = !filter.simulate;
        if (filter.simulate && filter.vision == runtime::ColorVision::Typical) {
            filter.vision = runtime::ColorVision::Deuteranopia;
        }
        m_renderer.set_color_filter(filter);
        (void)m_interface.ui().set_class(m_panel, "simulate", "on", filter.simulate);
    }

    // Before the interface and the menu, which use them.
    runtime::Localization m_text;
    runtime::Renderer m_renderer;
    runtime::UserInterface m_interface;
    runtime::SettingsMenu m_settings;
    std::unique_ptr<runtime::World> m_world;
    ui::DocumentHandle m_panel;
    runtime::Subscription m_ui_events;
    runtime::Subscription m_closed;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ColorVisionGame>();
}
