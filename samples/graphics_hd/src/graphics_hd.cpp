// Graphics for PCs (docs/guides/pc-graphics.md): the `forward_hd` renderer, which draws what
// `forward_plus` does and adds ambient occlusion, which darkens creases and where things stand, and
// temporal anti-aliasing, which smooths edges by adding up frames (ADR 0163); light that shows in
// the fog (ADR 0164); decals, here soot and damp, and a lamp that shines through a picture (ADR
// 0165); color grading (ADR 0166); and an upscaler, for a scene drawn smaller than the window (ADR
// 0167), which makes it larger as it adds up frames (ADR 0203); and pictures made between frames
// (ADR 0204), where the graphics device shows them. Each can be turned off to see what it does; the
// log says how long the graphics card takes with each. A game lists the renderer in dream.toml, and
// the rest is in the scene, assets/scenes/yard.toml.
//
// Controls: these turn an effect on and off: 1, or a gamepad's west button, ambient occlusion; 2,
// or north, anti-aliasing; 3 light in the fog; 4 decals; 5 the lamp's picture; 6 color grading; 7
// drawing the scene at two thirds of the window's size, then at half, and whole again, which the
// upscaler makes larger; and 8 the pictures between frames.
// Space, or south, stops what moves. Turn and zoom with A/D and W/S, the arrows, a gamepad's left
// stick and triggers, or by dragging the mouse. Escape quits.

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
#include <utility>
#include <vector>

using namespace dream;
using core::Vec3;

namespace {

// How many of the graphics card's frames each time in the log is the mean of.
constexpr int k_measured_frames = 300;
// Two thirds, from 720 rows of pixels to 1080: less than half the pixels. And half: a quarter.
constexpr float k_smaller = 2.0f / 3.0f;
constexpr float k_smallest = 0.5f;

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
        m_quality.volumetric_fog = config.get_bool("demo.fog_light").value_or(true);
        m_quality.render_scale =
            static_cast<float>(config.get_float("demo.render_scale").value_or(1.0));
        m_quality.frame_generation = config.get_bool("demo.frame_generation").value_or(true);
        if (!config.get_bool("demo.decals").value_or(true)) {
            toggle_decals();
        }
        if (!config.get_bool("demo.pattern").value_or(true)) {
            toggle_pattern();
        }
        if (!config.get_bool("demo.grading").value_or(true)) {
            toggle_grading();
        }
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
        if (app.input().was_pressed("fog_light")) {
            m_quality.volumetric_fog = !m_quality.volumetric_fog;
            apply();
        }
        if (app.input().was_pressed("decals")) {
            toggle_decals();
            apply();
        }
        if (app.input().was_pressed("pattern")) {
            toggle_pattern();
            apply();
        }
        if (app.input().was_pressed("grading")) {
            toggle_grading();
            apply();
        }
        if (app.input().was_pressed("smaller")) {
            m_quality.render_scale = m_quality.render_scale >= 1.0f        ? k_smaller
                                     : m_quality.render_scale > k_smallest ? k_smallest
                                                                           : 1.0f;
            apply();
        }
        if (app.input().was_pressed("frame_generation")) {
            m_quality.frame_generation = !m_quality.frame_generation;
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
        const std::string report = std::format("frames={} draws={} {} upscaled={} generated={}",
                                               m_frames, m_renderer.last_draw_count(), effects(),
                                               on_or_off(m_renderer.was_upscaled()),
                                               on_or_off(m_renderer.was_generated()));
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // A game with a settings menu leaves this to GraphicsQuality (docs/guides/performance.md).
    void apply() {
        if (renderer::SceneRenderer* const backend = m_renderer.backend()) {
            backend->set_quality(m_quality);
        }
        DREAM_LOG_INFO("{}", effects());
        m_gpu_seconds = 0.0;
        m_gpu_frames = 0;
    }

    std::string effects() const {
        return std::format(
            "occlusion={} anti_aliasing={} fog_light={} decals={} pattern={} "
            "grading={} scale={:.2f} frame_generation={}",
            on_or_off(m_quality.ambient_occlusion), on_or_off(m_quality.temporal_anti_aliasing),
            on_or_off(m_quality.volumetric_fog), on_or_off(m_hidden_decals.empty()),
            on_or_off(m_hidden_pattern == nullptr), on_or_off(!m_hidden_grading.has_value()),
            m_quality.render_scale, on_or_off(m_quality.frame_generation));
    }

    // Decals, a light's picture and color grading are parts of the scene, which a game adds,
    // changes and removes as any other. These take them out of it, and put them back.
    void toggle_decals() {
        entt::registry& registry = m_world->registry();
        if (m_hidden_decals.empty()) {
            for (const auto [entity, decal] : registry.view<runtime::Decal>().each()) {
                m_hidden_decals.emplace_back(entity, decal);
            }
            registry.clear<runtime::Decal>();
        } else {
            for (const auto& [entity, decal] : m_hidden_decals) {
                registry.emplace<runtime::Decal>(entity, decal);
            }
            m_hidden_decals.clear();
        }
    }
    void toggle_pattern() {
        std::swap(m_world->registry().get<runtime::SpotLight>(m_world->find("lamp")).pattern,
                  m_hidden_pattern);
    }
    void toggle_grading() {
        entt::registry& registry = m_world->registry();
        const runtime::Entity look = m_world->find("look");
        if (m_hidden_grading.has_value()) {
            registry.emplace<runtime::ColorGrading>(look, *m_hidden_grading);
            m_hidden_grading.reset();
        } else {
            m_hidden_grading = registry.get<runtime::ColorGrading>(look);
            registry.remove<runtime::ColorGrading>(look);
        }
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_ball = runtime::k_no_entity;
    renderer::Quality m_quality;
    // What is turned off, to turn on again.
    std::vector<std::pair<runtime::Entity, runtime::Decal>> m_hidden_decals;
    runtime::AssetRef<runtime::TextureAsset> m_hidden_pattern;
    std::optional<runtime::ColorGrading> m_hidden_grading;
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
