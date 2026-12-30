// A sky worked out from where the sun is (docs/guides/sky.md): the game only turns the sun's light,
// and the sky, its light on everything, the sun's color and the fog's follow. Mist drifts over the
// field in patches (docs/guides/fog.md), lies thick beside the stones, and a wisp of it goes around
// them. Patches show with the 'forward_hd' renderer alone.
//
// Controls: Q and E, or a gamepad's shoulder buttons, hold to turn the time back and on. 1, or
// west, changes how hazy the air is; 2, or north, turns the mist off and on; Space, or south, stops
// the wisp and the mist. Turn and zoom with A/D and W/S, the arrows, a gamepad's left stick and
// triggers, or by dragging. Escape quits.

#include "dream/runtime/skies.h"
#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <algorithm>
#include <array>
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

// How hazy the air is, as the sky's own at the start.
constexpr std::array<float, 4> k_hazes{1.6f, 6.0f, 0.2f, 1.0f};
constexpr float k_hours_a_second = 1.0f;

class SkiesSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_skies.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/field.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        m_sun = m_world->find("sun");
        m_sky = m_world->find("above");
        m_mist = m_world->find("mist");
        m_look = m_world->find("look");
        m_wisp = m_world->find("wisp");

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_step = config.get_float("demo.step");
        m_hour = static_cast<float>(config.get_float("demo.hour").value_or(m_hour));
        const auto& fog = m_world->registry().get<runtime::Fog>(m_mist);
        m_density = fog.density;
        place_sun();
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const float seconds = static_cast<float>(m_step.value_or(time.delta_seconds));
        runtime::Registry& registry = m_world->registry();

        const float turned = app.input().axis("earlier", "later");
        if (turned != 0.0f) {
            m_hour = std::fmod(m_hour + turned * k_hours_a_second * seconds + 24.0f, 24.0f);
            place_sun();
        }
        if (app.input().was_pressed("haze")) {
            m_haze = (m_haze + 1) % k_hazes.size();
            registry.get<runtime::Sky>(m_sky).haze = k_hazes[m_haze];
            DREAM_LOG_INFO("Haze: {}", k_hazes[m_haze]);
        }
        if (app.input().was_pressed("mist")) {
            show_mist(!m_misty);
        }
        if (app.input().was_pressed("pause")) {
            m_paused = !m_paused;
        }
        if (!m_paused) {
            m_seconds += seconds;
        }
        // The mist drifts by the time that material shaders read.
        m_renderer.set_material_time(m_seconds);
        const float around = 0.35f * static_cast<float>(m_seconds) + 1.2f;
        registry.get<runtime::Transform>(m_wisp).position =
            Vec3{4.2f * std::cos(around), 1.3f, 4.2f * std::sin(around)};

        m_camera.update(app, seconds);
        m_skies.update(*m_world);
        m_world->update_transforms();
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format("frames={} draws={} skies={} mist={} hour={:.1f}",
                                               m_frames, m_renderer.last_draw_count(),
                                               m_skies.made(), m_misty ? "on" : "off", m_hour);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // The sun rises at 6, behind the camera, stands high at 12 and sets at 18, before it.
    void place_sun() {
        const float angle = (m_hour - 6.0f) / 12.0f * core::k_pi;
        const Vec3 to_sun{0.35f, std::sin(angle) * 0.9f, std::cos(angle)};
        m_world->registry().get<runtime::DirectionalLight>(m_sun).direction = to_sun * -1.0f;
        // From two degrees over the horizon to ten under it.
        const float dark =
            std::clamp((0.035f - to_sun.y / core::length(to_sun)) / 0.2f, 0.0f, 1.0f);
        m_world->registry().get<runtime::ColorGrading>(m_look).exposure = 3.0f * dark;
    }

    void show_mist(bool on) {
        m_misty = on;
        runtime::Registry& registry = m_world->registry();
        registry.get<runtime::Fog>(m_mist).density = on ? m_density : 0.0f;
        for (const auto [entity, patch] : registry.view<runtime::FogPatch>().each()) {
            patch.density = std::abs(patch.density) * (on ? 1.0f : -1.0f);
        }
    }

    runtime::Renderer m_renderer;
    runtime::Skies m_skies;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_sun = runtime::k_no_entity;
    runtime::Entity m_sky = runtime::k_no_entity;
    runtime::Entity m_mist = runtime::k_no_entity;
    runtime::Entity m_look = runtime::k_no_entity;
    runtime::Entity m_wisp = runtime::k_no_entity;
    float m_hour = 17.0f;
    float m_density = 0.0f;
    std::size_t m_haze = 0;
    bool m_misty = true;
    bool m_paused = false;
    double m_seconds = 0.0;
    std::optional<double> m_step;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<SkiesSample>();
}
