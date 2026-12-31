// A lake among wooded hills (docs/guides/nature.md). Thousands of plants stand on the hills, and
// the graphics card itself chooses which to draw; the water has waves, shows what lies under it and
// mirrors what stands beside it, and a raft, a crate and a buoy float on it.
//
// Controls: 1, or west, takes the plants away and back; 2, or north, changes the wind from a breeze
// to a storm to none; Space, or south, stops the wind and the waves. Turn and zoom with A/D and
// W/S, the arrows, a gamepad's left stick and triggers, or by dragging. Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/plants.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/skies.h"
#include "dream/runtime/water.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <string>

using namespace dream;

namespace {

constexpr std::array<float, 3> k_winds{1.0f, 3.0f, 0.0f};

class Nature final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_skies.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_vegetation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_waters.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/lake.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        // The checks look at the lake from other places too.
        if (const auto place = app.config().get_float_list("demo.camera");
            place.has_value() && place->size() == 3) {
            const runtime::Entity camera = runtime::active_camera(*m_world);
            m_world->registry().get<runtime::Transform>(camera).position = {
                static_cast<float>((*place)[0]), static_cast<float>((*place)[1]),
                static_cast<float>((*place)[2])};
        }
        m_camera.attach(*m_world);
        m_camera.min_distance = 8.0f;
        m_breeze = m_world->find("breeze");
        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_step = config.get_float("demo.step");
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const double seconds = m_step.value_or(time.delta_seconds);
        runtime::Registry& registry = m_world->registry();
        if (app.input().was_pressed("plants")) {
            for (const auto [entity, plants] : registry.view<runtime::Plants>().each()) {
                plants.reach = -plants.reach;
            }
        }
        if (app.input().was_pressed("weather")) {
            m_weather = (m_weather + 1) % k_winds.size();
            DREAM_LOG_INFO("Wind: {}", k_winds[m_weather]);
        }
        if (app.input().was_pressed("pause")) {
            m_paused = !m_paused;
        }
        if (!m_paused) {
            m_seconds += seconds;
        }
        // The wind blows up and dies down over some seconds.
        float& wind = registry.get<runtime::Wind>(m_breeze).strength;
        wind += (k_winds[m_weather] - wind) * (1.0f - std::exp(-static_cast<float>(seconds)));
        m_renderer.set_material_time(m_seconds);

        m_camera.update(app, static_cast<float>(seconds));
        m_skies.update(*m_world);
        m_world->update_transforms();
        m_vegetation.update(*m_world);
        // Things float on the water as it is now.
        m_waters.update(*m_world, m_seconds);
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
        std::size_t stretches = 0;
        for ([[maybe_unused]] const auto entity : m_world->registry().view<runtime::Water>()) {
            ++stretches;
        }
        const std::string report =
            std::format("frames={} draws={} plants={} water={} considered={} waves={} clusters={}",
                        m_frames, m_renderer.last_draw_count(), m_vegetation.count(), stretches,
                        m_renderer.last_plant_count(), m_renderer.last_water_count(),
                        m_renderer.last_cluster_count());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
        // Its plants' memory on the graphics card goes before the device does.
        m_world.reset();
    }

private:
    runtime::Renderer m_renderer;
    runtime::Skies m_skies;
    runtime::Vegetation m_vegetation;
    runtime::Waters m_waters;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_breeze = runtime::k_no_entity;
    std::size_t m_weather = 0;
    bool m_paused = false;
    double m_seconds = 0.0;
    std::optional<double> m_step;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Nature>();
}
