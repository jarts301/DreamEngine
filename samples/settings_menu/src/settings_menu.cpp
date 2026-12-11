// The engine's settings menu (ADR 0101), opened from the sample's title screen: display mode,
// resolution and vsync on desktops, the music, effects and interface volumes, and the language,
// each applied as the player changes it and kept for the next run. Escape, Android's back gesture
// or a gamepad's east button leaves the menu.
//
// The menu's document, font and text are the engine's, which the sample adds to its assets with
// DREAM_SETTINGS_MENU_ASSETS; only the title screen is its own.

#include "dream/runtime/settings_menu.h"
#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/display.h"
#include "dream/runtime/game.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>

using namespace dream;

namespace {

class SettingsMenuGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // The checks leave the display alone, as a phone would, so their picture is the same
        // everywhere.
        const bool display = config.get_bool("demo.display").value_or(true);
        m_display_given = display;

        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_audio.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (display) {
            if (auto ready = m_display.initialize(app); !ready.has_value()) {
                return ready;
            }
        }
        if (auto ready = m_text.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.use_localization(app, m_text); !ready.has_value()) {
            return ready;
        }
        // Applies the player's saved volumes and language, before the title loads in it.
        if (auto ready = m_settings.initialize(
                app, m_interface,
                {.audio = &m_audio, .display = display ? &m_display : nullptr, .text = &m_text});
            !ready.has_value()) {
            return ready;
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
                if (published.event.element_id == "settings") {
                    open_settings();
                } else if (published.event.element_id == "quit") {
                    app.request_quit();
                }
            });
        m_closed = app.events().subscribe<runtime::SettingsMenuClosed>(
            [this](const runtime::SettingsMenuClosed&) { m_interface.ui().show(m_title); });

        if (config.get_bool("demo.open").value_or(false)) {
            open_settings();
        } else {
            m_interface.ui().show(m_title);
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        m_interface.update(app, static_cast<float>(time.delta_seconds));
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
                          rhi::ClearColor{0.35f, 0.3f, 0.4f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const int music =
            static_cast<int>(std::lround(m_audio.bus_volume(audio::Bus::Music) * 100.0f));
        const std::string report =
            std::format("frames={} open={} language={} music={}% display_rows={}", m_frames,
                        m_settings.is_open() ? "yes" : "no",
                        m_text.language().empty() ? "none" : m_text.language(), music,
                        m_display_rows ? "yes" : "no");
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void open_settings() {
        m_interface.ui().hide(m_title);
        m_settings.open();
        m_display_rows = m_display_given && m_display.supports_modes();
    }

    // Before the interface and the menu, which use them.
    runtime::Audio m_audio;
    runtime::Display m_display;
    runtime::Localization m_text;
    runtime::Renderer m_renderer;
    runtime::UserInterface m_interface;
    runtime::SettingsMenu m_settings;
    runtime::World m_world;
    ui::DocumentHandle m_title;
    runtime::Subscription m_ui_events;
    runtime::Subscription m_closed;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
    bool m_display_given = false;
    bool m_display_rows = false;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<SettingsMenuGame>();
}
