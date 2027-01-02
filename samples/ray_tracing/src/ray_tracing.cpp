// Shadows by rays (docs/guides/pc-graphics.md#ray-tracing): a courtyard in the late sun with two
// lamps, whose shadows are sharp where they start and softer farther on, where the graphics card
// can trace rays. Elsewhere, and with a key, they come from shadow maps, which look alike all
// along.
//
// Controls: A and D, a gamepad's left stick, or dragging turn the camera; W and S move it nearer
// and farther. 1, or west, turns rays off and on; Space, or south, stops what moves. Escape quits.
// The log says how long the graphics card takes.

#include "dream/core/log.h"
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

using namespace dream;
using core::Vec3;

namespace {

// How many of the graphics card's frames each time in the log is the mean of.
constexpr int k_measured_frames = 300;

class RayTracing final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/courtyard.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        m_ball = m_world->find("moving_ball");

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_step = config.get_float("demo.step");
        // Checks say which; a player gets rays wherever there are any.
        m_quality.ray_traced_shadows = config.get_bool("demo.traced").value_or(!m_step.has_value());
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
        if (app.input().was_pressed("traced")) {
            m_quality.ray_traced_shadows = !m_quality.ray_traced_shadows;
            apply();
        }
        if (app.input().was_pressed("pause")) {
            m_moving = !m_moving;
        }
        if (m_moving) {
            m_time += seconds;
            m_animation.update(*m_world, static_cast<float>(seconds));
        }
        m_world->registry().get<runtime::Transform>(m_ball).position =
            Vec3{1.6f * std::sin(static_cast<float>(m_time) * 1.1f) - 0.5f, 0.3f, 0.2f};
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
        const std::string report = std::format(
            "frames={} draws={} traced={} lights={} solids={}", m_frames,
            m_renderer.last_draw_count(),
            m_renderer.last_ray_traced_light_count() > 0 ? "on" : "off",
            m_renderer.last_ray_traced_light_count(), m_renderer.last_ray_solid_count());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // A game with a settings menu leaves this to GraphicsQuality (docs/guides/performance.md).
    void apply() {
        renderer::SceneRenderer* const backend = m_renderer.backend();
        if (backend == nullptr) {
            return;
        }
        backend->set_quality(m_quality);
        if (!backend->features().ray_traced_shadows) {
            DREAM_LOG_INFO("Shadows come from shadow maps, as nothing here traces rays");
        } else {
            DREAM_LOG_INFO("Shadows come from {}",
                           m_quality.ray_traced_shadows ? "rays" : "shadow maps");
        }
        m_gpu_seconds = 0.0;
        m_gpu_frames = 0;
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_ball = runtime::k_no_entity;
    renderer::Quality m_quality{};
    runtime::Subscription m_measured;
    double m_gpu_seconds = 0.0;
    int m_gpu_frames = 0;
    bool m_moving = true;
    double m_time = 0.0;
    std::optional<double> m_step;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<RayTracing>();
}
