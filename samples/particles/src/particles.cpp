// Particles (docs/guides/particles.md): every effect is a `particle_emitter` in the scene file, or
// an effect file, moved on by Particles::update and drawn by the renderer. The explosion is set off
// from code, with Particles::burst, every few seconds or when asked, and the game moves a comet
// around the crystal, whose `trail` follows it.
//
// Controls: turn and zoom with A/D and W/S, the arrows, a gamepad's left stick and triggers, or by
// dragging with a finger or the mouse. Space, or a gamepad's south button, sets off an explosion.
// Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/particles.h"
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

constexpr std::uint32_t k_explosion_particles = 120;
constexpr double k_seconds_between_explosions = 3.0;

class ParticlesSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        // The renderer first: it loads the textures the emitters name.
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_particles.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/particles.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        m_explosion = m_world->find("explosion");
        m_comet = m_world->find("comet");
        if (m_explosion == runtime::k_no_entity || m_comet == runtime::k_no_entity) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The scene needs an explosion and a comet"};
        }
        m_world->update_transforms();

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        if (const std::optional<double> held = config.get_float("demo.particle_time")) {
            // Checks compare a picture: run every effect in fixed steps, set off one explosion a
            // moment before the end, and hold them all still.
            advance_in_steps(*held - 0.15);
            m_particles.burst(*m_world, m_explosion, k_explosion_particles);
            advance_in_steps(0.15);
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
        if (!m_held) {
            m_until_explosion -= time.delta_seconds;
            if (app.input().was_pressed("explode") || m_until_explosion <= 0.0) {
                m_particles.burst(*m_world, m_explosion, k_explosion_particles);
                m_until_explosion = k_seconds_between_explosions;
            }
        }
        // Held for a check, nothing moves on, so the particles and the comet's trail stay as they
        // are.
        if (!m_held) {
            advance(time.delta_seconds);
        }
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.16f, 0.13f, 0.2f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} draws={} particles={} trails={}", m_frames,
                        m_renderer.last_draw_count(), m_renderer.last_particle_count(),
                        m_renderer.last_trail_count());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // Moves everything on by `seconds`: the comet around the crystal, leaving its trail, and the
    // particles.
    void advance(double seconds) {
        m_time += seconds;
        const auto angle = static_cast<float>(m_time * 2.0);
        runtime::Transform& comet = m_world->registry().get<runtime::Transform>(m_comet);
        comet.position = Vec3{3.0f + 1.1f * std::cos(angle),
                              1.5f + 0.3f * std::sin(static_cast<float>(m_time * 3.0)),
                              0.3f + 1.1f * std::sin(angle)};
        m_world->update_transforms();
        m_particles.update(*m_world, seconds);
    }

    // The same in steps of 1/60 s, the same every run, for warming up and for checks.
    void advance_in_steps(double seconds) {
        constexpr double k_step = 1.0 / 60.0;
        for (double done = 0.0; done + k_step * 0.5 < seconds; done += k_step) {
            advance(k_step);
        }
    }

    runtime::Renderer m_renderer;
    runtime::Particles m_particles;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_explosion = runtime::k_no_entity;
    runtime::Entity m_comet = runtime::k_no_entity;
    double m_time = 0.0;
    double m_until_explosion = 1.0;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ParticlesSample>();
}
