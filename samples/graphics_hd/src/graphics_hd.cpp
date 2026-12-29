// Graphics for PCs (docs/guides/pc-graphics.md): the `forward_hd` renderer (ADR 0163), which draws
// what `forward_plus` does and adds ambient occlusion, which darkens creases and where things
// stand, and temporal anti-aliasing, which smooths edges by adding up frames. Each can be turned
// off to see what it does; the log says how long the graphics card takes with each. A game does
// nothing for them but list the renderer in dream.toml.
//
// Controls: 1, or a gamepad's west button, turns ambient occlusion on and off, and 2, or north,
// anti-aliasing. Space, or south, stops what moves. Turn and zoom with A/D and W/S, the arrows, a
// gamepad's left stick and triggers, or by dragging the mouse. Escape quits.

#include "dream/core/log.h"
#include "dream/renderer/scene_renderer.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

using namespace dream;
using core::Vec3;

namespace {

// How many of the graphics card's frames each time in the log is the mean of.
constexpr int k_measured_frames = 300;

std::string_view on_or_off(bool on) {
    return on ? "on" : "off";
}

class GraphicsHd final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/yard.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        m_ball = m_world->find("moving_ball");

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_step = config.get_float("demo.step");
        // Checks turn the camera, so that everything moves on screen from frame to frame.
        m_camera.auto_turn = static_cast<float>(config.get_float("demo.turn").value_or(0.0));
        m_quality.ambient_occlusion = config.get_bool("demo.occlusion").value_or(true);
        m_quality.temporal_anti_aliasing = config.get_bool("demo.anti_aliasing").value_or(true);
        apply();
        m_measured = app.events().subscribe<runtime::GpuFrameMeasured>(
            [this](const runtime::GpuFrameMeasured& frame) {
                m_gpu_seconds += frame.seconds;
                if (++m_gpu_frames == k_measured_frames) {
                    DREAM_LOG_INFO("The graphics card takes {:.2f} ms a frame",
                                   1000.0 * m_gpu_seconds / m_gpu_frames);
                    m_gpu_seconds = 0.0;
                    m_gpu_frames = 0;
                }
            });
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const double seconds = m_step.value_or(time.delta_seconds);
        if (app.input().was_pressed("occlusion")) {
            m_quality.ambient_occlusion = !m_quality.ambient_occlusion;
            apply();
        }
        if (app.input().was_pressed("anti_aliasing")) {
            m_quality.temporal_anti_aliasing = !m_quality.temporal_anti_aliasing;
            apply();
        }
        if (app.input().was_pressed("pause")) {
            m_moving = !m_moving;
        }
        if (m_moving) {
            m_time += seconds;
            m_animation.update(*m_world, static_cast<float>(seconds));
        }
        if (m_ball != runtime::k_no_entity) {
            m_world->registry().get<runtime::Transform>(m_ball).position =
                Vec3{1.6f * std::sin(static_cast<float>(m_time) * 1.7f), 0.3f, 1.9f};
        }
        m_camera.update(app, static_cast<float>(seconds));
        m_world->update_transforms();
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.45f, 0.60f, 0.80f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} draws={} occlusion={} anti_aliasing={}", m_frames,
                        m_renderer.last_draw_count(), on_or_off(m_quality.ambient_occlusion),
                        on_or_off(m_quality.temporal_anti_aliasing));
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // A game with a settings menu leaves this to GraphicsQuality (docs/guides/performance.md).
    void apply() {
        if (renderer::SceneRenderer* const backend = m_renderer.backend()) {
            backend->set_quality(m_quality);
        }
        DREAM_LOG_INFO("Ambient occlusion is {}, and anti-aliasing {}",
                       on_or_off(m_quality.ambient_occlusion),
                       on_or_off(m_quality.temporal_anti_aliasing));
        m_gpu_seconds = 0.0;
        m_gpu_frames = 0;
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_ball = runtime::k_no_entity;
    renderer::Quality m_quality;
    double m_time = 0.0;
    std::optional<double> m_step;
    bool m_moving = true;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
    runtime::Subscription m_measured;
    // Since the log last said how long the graphics card takes.
    double m_gpu_seconds = 0.0;
    int m_gpu_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<GraphicsHd>();
}
