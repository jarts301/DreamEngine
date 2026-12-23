// Fog (docs/guides/fog.md): the scene's `fog` component hides what is far, or lies low as mist,
// over models, water, glass, particles, trails and the sky. The game changes it as it runs, by
// changing the component, and takes it away by removing it.
//
// Controls: Space, or a gamepad's south button, changes the fog. Turn and zoom with A/D and W/S,
// the arrows, a gamepad's left stick and triggers, or by dragging with a finger or the mouse.
// Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/particles.h"
#include "dream/runtime/renderer.h"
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
#include <string_view>

using namespace dream;
using core::Vec3;

namespace {

constexpr std::array<std::string_view, 4> k_looks{"mist", "haze", "low_sun", "none"};
constexpr int k_trees = 260;

// The same valley every run, so checks compare the same picture.
class Random {
public:
    float between(float low, float high) {
        m_state = m_state * 6364136223846793005ULL + 1442695040888963407ULL;
        const float share = static_cast<float>(m_state >> 40) / static_cast<float>(1ULL << 24);
        return low + (high - low) * share;
    }

private:
    std::uint64_t m_state = 12345;
};

class FogSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_particles.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/fog.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        runtime::Registry& registry = m_world->registry();
        m_mist = m_world->find("mist");
        m_comet = m_world->find("comet");
        m_sun = registry.view<runtime::DirectionalLight>().front();
        if (m_mist == runtime::k_no_entity || m_comet == runtime::k_no_entity ||
            m_sun == runtime::k_no_entity) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The scene needs a mist, a comet and a sun"};
        }
        m_scene_fog = registry.get<runtime::Fog>(m_mist);
        m_scene_sun = registry.get<runtime::DirectionalLight>(m_sun);
        if (auto planted = plant(app); !planted.has_value()) {
            return planted;
        }

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_look = static_cast<std::size_t>(config.get_int("demo.look").value_or(0)) % k_looks.size();
        apply_look();
        // Checks compare a picture, so there everything runs for this long and holds still.
        const std::optional<double> held = config.get_float("demo.particle_time");
        m_held = held.has_value();
        constexpr double k_step = 1.0 / 60.0;
        for (double done = 0.0; done + k_step * 0.5 < held.value_or(4.0); done += k_step) {
            advance(k_step);
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        if (app.input().was_pressed("next_look")) {
            m_look = (m_look + 1) % k_looks.size();
            apply_look();
        }
        m_camera.update(app, static_cast<float>(time.delta_seconds));
        m_world->update_transforms();
        if (!m_held) {
            advance(time.delta_seconds);
        }
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format("frames={} draws={} fog={}", m_frames,
                                               m_renderer.last_draw_count(), k_looks[m_look]);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void apply_look() {
        runtime::Registry& registry = m_world->registry();
        auto& sun = registry.get<runtime::DirectionalLight>(m_sun);
        sun = m_scene_sun;
        runtime::Fog fog = m_scene_fog;
        const std::string_view look = k_looks[m_look];
        if (look == "haze") {
            // The same at every height, and over the sky, so the furthest trees end in it.
            fog = runtime::Fog{.color = Vec3{0.62f, 0.72f, 0.85f},
                               .density = 0.018f,
                               .start = 12.0f,
                               .most = 0.95f,
                               .sky = 0.4f};
        } else if (look == "low_sun") {
            sun.direction = Vec3{0.35f, -0.16f, 1.0f};
            sun.color = Vec3{1.0f, 0.6f, 0.35f};
            fog = runtime::Fog{.color = Vec3{0.4f, 0.34f, 0.42f},
                               .density = 0.03f,
                               .start = 8.0f,
                               .falloff = 0.05f,
                               .most = 0.95f,
                               .sky = 0.6f,
                               .sun_color = Vec3{0.9f, 0.45f, 0.15f}};
        }
        if (look == "none") {
            registry.remove<runtime::Fog>(m_mist);
        } else {
            registry.emplace_or_replace<runtime::Fog>(m_mist, fog);
        }
        DREAM_LOG_INFO("Fog: {}", look);
    }

    // Trees on both sides of the clearing and all the way back, each a trunk and a crown.
    core::Result<void> plant(runtime::App& app) {
        auto trunk = app.assets().load<runtime::ModelAsset>("assets:/models/trunk.glb");
        auto canopy = app.assets().load<runtime::ModelAsset>("assets:/models/canopy.glb");
        for (const auto* model : {&trunk, &canopy}) {
            if (!model->has_value()) {
                return model->error();
            }
        }
        Random random;
        for (int index = 0; index < k_trees; ++index) {
            const float z = random.between(-110.0f, 4.0f);
            // A path stays open down the middle.
            const float side = random.between(0.0f, 1.0f) < 0.5f ? -1.0f : 1.0f;
            const float x = side * random.between(5.0f, 12.0f - z * 0.4f);
            const float size = random.between(0.9f, 1.7f);
            const runtime::Entity stem = add(trunk.value());
            const runtime::Entity crown = add(canopy.value());
            runtime::Registry& registry = m_world->registry();
            registry.get<runtime::Transform>(stem) =
                runtime::Transform{.position = Vec3{x, 0.0f, z}, .scale = Vec3{size, size, size}};
            registry.get<runtime::Transform>(crown) =
                runtime::Transform{.position = Vec3{x, 2.6f * size, z},
                                   .scale = Vec3{1.1f * size, 1.4f * size, 1.1f * size}};
        }
        return {};
    }

    runtime::Entity add(const runtime::AssetRef<runtime::ModelAsset>& model) {
        const runtime::Entity entity = m_world->create_entity();
        m_world->registry().emplace<runtime::MeshRenderer>(entity,
                                                           runtime::MeshRenderer{.model = model});
        return entity;
    }

    void advance(double seconds) {
        m_time += seconds;
        const auto angle = static_cast<float>(m_time * 1.2);
        m_world->registry().get<runtime::Transform>(m_comet).position =
            Vec3{4.0f * std::cos(angle), 4.0f, -10.0f + 10.0f * std::sin(angle)};
        m_world->update_transforms();
        m_particles.update(*m_world, seconds);
    }

    runtime::Renderer m_renderer;
    runtime::Particles m_particles;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_mist = runtime::k_no_entity;
    runtime::Entity m_comet = runtime::k_no_entity;
    runtime::Entity m_sun = runtime::k_no_entity;
    runtime::Fog m_scene_fog;
    runtime::DirectionalLight m_scene_sun;
    std::size_t m_look = 0;
    double m_time = 0.0;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<FogSample>();
}
