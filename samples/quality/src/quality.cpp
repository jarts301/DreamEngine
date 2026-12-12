// Quality (ADR 0105): how much the renderer draws, as one of three presets. On a first run the
// engine measures the GPU while the scene is shown and takes the best preset expected to keep 60
// frames a second; the settings menu lets the player choose another, or limit the frame rate. The
// panel shows what was chosen, what was measured and how long the GPU takes over a frame now.

#include "dream/core/log.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/graphics_quality.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/settings_menu.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using core::Vec3;

namespace {

constexpr int k_moving_lights = 24;
constexpr float k_tau = 2.0f * std::numbers::pi_v<float>;
// How often the panel's numbers change, so they can be read.
constexpr double k_panel_seconds = 1.0;

class QualityGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);

        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // The player's last choice, or the engine's from here on.
        if (auto ready = m_quality.initialize(app, m_renderer); !ready.has_value()) {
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
        if (auto ready = m_settings.initialize(
                app, m_interface, {.text = &m_text, .quality = &m_quality, .frame_limit = true});
            !ready.has_value()) {
            return ready;
        }

        auto world = app.scenes().load("assets:/scenes/courtyard.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        add_lights();
        // Checks compare a picture, so they stop the lights at one moment.
        if (const std::optional<double> held = config.get_float("demo.time")) {
            m_time = *held;
            m_moving = false;
        }
        place_lights();

        auto panel = m_interface.ui().load_document("assets:/ui/panel.rml");
        if (!panel.has_value()) {
            return panel.error();
        }
        m_panel = panel.value();
        m_interface.ui().show(m_panel);
        show_choice();
        if (m_moving) {
            (void)m_interface.ui().set_text(m_panel, "gpu", app.device()->gpu_name());
        }

        m_ui_events = app.events().subscribe<runtime::UiEventPublished>(
            [this, &app](const runtime::UiEventPublished& published) {
                if (published.event.document != m_panel ||
                    published.event.kind != ui::UiEvent::Kind::Click) {
                    return;
                }
                if (published.event.element_id == "measure") {
                    m_quality.measure();
                    show_choice();
                } else if (published.event.element_id == "settings") {
                    m_interface.ui().hide(m_panel);
                    m_settings.open();
                } else if (published.event.element_id == "quit") {
                    app.request_quit();
                }
            });
        m_closed = app.events().subscribe<runtime::SettingsMenuClosed>(
            [this](const runtime::SettingsMenuClosed&) { show_panel(); });
        m_changed = app.events().subscribe<runtime::QualityChanged>(
            [this](const runtime::QualityChanged&) { forget_times(); });
        m_measured = app.events().subscribe<runtime::GpuFrameMeasured>(
            [this](const runtime::GpuFrameMeasured& frame) {
                m_gpu_seconds += frame.seconds;
                ++m_gpu_frames;
            });
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        if (m_moving) {
            m_time += time.delta_seconds;
            update_numbers(time.delta_seconds);
        }
        place_lights();
        m_interface.update(app, static_cast<float>(time.delta_seconds));
        m_world->update_transforms();
        if (m_settings.is_open() &&
            (app.input().was_pressed("back") || app.input().was_pressed("ui_back"))) {
            m_settings.close();
            show_panel();
        }
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.16f, 0.13f, 0.2f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} draws={} quality={} chosen={} measured={}", m_frames,
                        m_renderer.last_draw_count(), runtime::to_string(m_quality.preset()),
                        m_quality.chosen().has_value() ? runtime::to_string(*m_quality.chosen())
                                                       : std::string_view("automatic"),
                        m_quality.measurement().has_value() ? "yes" : "no");
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void add_lights() {
        runtime::Registry& registry = m_world->registry();
        for (int index = 0; index < k_moving_lights; ++index) {
            const runtime::Entity entity = m_world->create_entity();
            const float turn = k_tau * static_cast<float>(index) / k_moving_lights;
            registry.emplace<runtime::PointLight>(
                entity, runtime::PointLight{.color = Vec3{0.6f + 0.4f * std::cos(turn),
                                                          0.6f + 0.4f * std::cos(turn - 2.1f),
                                                          0.6f + 0.4f * std::cos(turn + 2.1f)},
                                            .intensity = 0.8f,
                                            .range = 2.5f});
            m_lights.push_back(entity);
        }
        for (int index = 0; index < 2; ++index) {
            const runtime::Entity entity = m_world->create_entity();
            registry.emplace<runtime::SpotLight>(
                entity, runtime::SpotLight{.color = Vec3{1.0f, 0.9f, 0.75f},
                                           .intensity = 90.0f,
                                           .range = 18.0f,
                                           .inner_angle = 14.0f,
                                           .outer_angle = 22.0f,
                                           .casts_shadows = true});
            m_spots.push_back(entity);
        }
    }

    void place_lights() {
        runtime::Registry& registry = m_world->registry();
        const auto time = static_cast<float>(m_time);
        for (std::size_t index = 0; index < m_lights.size(); ++index) {
            const float angle =
                k_tau * static_cast<float>(index) / k_moving_lights + 0.25f * time;
            const float radius = index % 2 == 0 ? 3.4f : 5.4f;
            registry.get<runtime::Transform>(m_lights[index]).position =
                Vec3{std::sin(angle) * radius, 1.2f, std::cos(angle) * radius - 1.0f};
        }
        for (std::size_t index = 0; index < m_spots.size(); ++index) {
            const float side = index == 0 ? -1.0f : 1.0f;
            runtime::Transform& transform = registry.get<runtime::Transform>(m_spots[index]);
            transform.position = Vec3{side * 5.0f, 8.0f, 3.0f};
            transform.rotation =
                core::quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f},
                                           side * 0.7f + 0.3f * std::sin(0.5f * time)) *
                core::quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, -0.95f);
        }
    }

    void show_panel() {
        show_choice();
        m_interface.ui().show(m_panel);
    }

    // What is drawn with, and who chose it.
    void show_choice() {
        const std::string name =
            m_text.text(std::format("panel.{}", runtime::to_string(m_quality.preset())));
        const std::string_view how = m_quality.chosen().has_value() ? "panel.chosen"
                                     : m_quality.is_measuring()     ? "panel.measuring"
                                                                    : "panel.automatic";
        (void)m_interface.ui().set_text(m_panel, "quality", name);
        (void)m_interface.ui().set_text(m_panel, "how", m_text.text(how));
        const auto& measured = m_quality.measurement();
        (void)m_interface.ui().set_text(
            m_panel, "score",
            measured.has_value() ? std::format("{:.3f} ms", measured->ms_per_megapixel) : "-");
    }

    void forget_times() {
        show_choice();
        m_seconds = 0.0;
        m_updates = 0;
        m_gpu_seconds = 0.0;
        m_gpu_frames = 0;
    }

    void update_numbers(double delta_seconds) {
        m_seconds += delta_seconds;
        ++m_updates;
        if (m_seconds < k_panel_seconds) {
            return;
        }
        const double rate = m_updates / m_seconds;
        const std::string gpu =
            m_gpu_frames > 0 ? std::format("{:.2f} ms", 1000.0 * m_gpu_seconds / m_gpu_frames)
                             : std::string("-");
        (void)m_interface.ui().set_text(m_panel, "rate", std::format("{:.0f}", rate));
        (void)m_interface.ui().set_text(m_panel, "gpu_time", gpu);
        DREAM_LOG_INFO("{}: {:.1f} frames a second, the GPU takes {} a frame",
                        runtime::to_string(m_quality.preset()), rate, gpu);
        forget_times();
    }

    // Before the interface and the menu, which use them.
    runtime::Localization m_text;
    runtime::Renderer m_renderer;
    runtime::GraphicsQuality m_quality;
    runtime::UserInterface m_interface;
    runtime::SettingsMenu m_settings;
    std::unique_ptr<runtime::World> m_world;
    std::vector<runtime::Entity> m_lights;
    std::vector<runtime::Entity> m_spots;
    ui::DocumentHandle m_panel;
    runtime::Subscription m_ui_events;
    runtime::Subscription m_closed;
    runtime::Subscription m_changed;
    runtime::Subscription m_measured;
    double m_time = 0.0;
    bool m_moving = true;
    // Since the panel's numbers last changed.
    double m_seconds = 0.0;
    int m_updates = 0;
    double m_gpu_seconds = 0.0;
    int m_gpu_frames = 0;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<QualityGame>();
}
