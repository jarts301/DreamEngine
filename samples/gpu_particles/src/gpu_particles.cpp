// GPU particles (docs/guides/particles.md, ADR 0066): the scene's emitters are the same as for the
// 'cpu' particle module, but dream.toml picks the 'gpu' one, so compute shaders move them: tens of
// thousands of particles, where the CPU only keeps count. The game sets off a burst every few
// seconds, or when asked, with Particles::burst.
//
// Controls: turn and zoom with A/D and W/S, the arrows, a gamepad's left stick and triggers, or by
// dragging with a finger or the mouse. Space, or a gamepad's south button, sets off a burst.
// Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/particles.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <string>

using namespace dream;

namespace {

constexpr std::uint32_t k_burst_particles = 3000;
constexpr double k_seconds_between_bursts = 3.0;

class GpuParticlesSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        // The renderer first: it loads the textures the emitters name.
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_particles.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/gpu_particles.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        m_burst = m_world->find("burst");
        if (m_burst == runtime::k_no_entity) {
            return core::Error{core::ErrorCode::InvalidArgument, "The scene needs a burst"};
        }
        m_world->update_transforms();

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        if (const std::optional<double> held = config.get_float("demo.particle_time")) {
            // Checks compare a picture: run every effect in fixed steps, set off one burst a
            // moment before the end, and hold them all still.
            advance_in_steps(*held - 0.3);
            m_particles.burst(*m_world, m_burst, k_burst_particles);
            advance_in_steps(0.3);
            m_held = true;
        } else {
            // Already under way when the scene appears, the snow on the ground.
            advance_in_steps(8.0);
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        m_camera.update(app, static_cast<float>(time.delta_seconds));
        m_world->update_transforms();
        // Held for a check, nothing moves on, so the particles stay as they are.
        if (!m_held) {
            m_until_burst -= time.delta_seconds;
            if (app.input().was_pressed("explode") || m_until_burst <= 0.0) {
                m_particles.burst(*m_world, m_burst, k_burst_particles);
                m_until_burst = k_seconds_between_bursts;
            }
            m_particles.update(*m_world, time.delta_seconds);
        }
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.04f, 0.05f, 0.1f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} draws={} particles={}", m_frames, m_renderer.last_draw_count(),
                        m_renderer.last_particle_count());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // Moves the particles on in steps of 1/60 s, the same every run, for warming up and checks.
    // The 'gpu' module only keeps count here; the steps are taken when the next frame is drawn.
    void advance_in_steps(double seconds) {
        constexpr double k_step = 1.0 / 60.0;
        for (double done = 0.0; done + k_step * 0.5 < seconds; done += k_step) {
            m_particles.update(*m_world, k_step);
        }
    }

    runtime::Renderer m_renderer;
    runtime::Particles m_particles;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_burst = runtime::k_no_entity;
    double m_until_burst = 1.0;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<GpuParticlesSample>();
}
