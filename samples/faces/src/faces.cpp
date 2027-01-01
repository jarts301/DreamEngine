// Shape keys and swinging joints (docs/guides/faces.md): a plain ball takes shapes as a face does,
// and blinks; of two tentacles that hang from a moving beam, one swings as hair or a coat would.
// The ball's shapes are made here, in code, and stand in for a head with its expressions.
//
// Controls: 1, 2 and 3, or west, north and east, show the ball's shapes and take them away. E, or
// the right shoulder button, turns the wind on and off; Space, or south, stops the beam. Turn and
// zoom with A/D and W/S, the arrows, a gamepad's left stick and triggers, or by dragging. Escape
// quits.

#include "dream/runtime/faces.h"
#include "dream/core/log.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/swinging.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <utility>

using namespace dream;
using core::Vec3;

namespace {

constexpr float k_step = 1.0f / 60.0f;
constexpr std::uint32_t k_rings = 32;
constexpr std::uint32_t k_sides = 48;
constexpr std::array<const char*, 3> k_shapes{"wide", "tall", "dent"};

using Shape = std::function<Vec3(Vec3)>;

// A place on a ball of radius 1, and the normal there once `shape` has moved it.
Vec3 on_ball(float ring, float side) {
    const float down = ring / static_cast<float>(k_rings) * core::k_pi;
    const float around = side / static_cast<float>(k_sides) * 2.0f * core::k_pi;
    return {std::sin(down) * std::sin(around), std::cos(down), std::sin(down) * std::cos(around)};
}
Vec3 normal_of(Vec3 at, const Shape& shape) {
    const Vec3 other = std::abs(at.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 along = core::normalized(core::cross(other, at));
    const Vec3 across = core::cross(at, along);
    constexpr float k_near = 0.01f;
    const auto slope = [&](Vec3 way) {
        return shape(core::normalized(at + way * k_near)) -
               shape(core::normalized(at - way * k_near));
    };
    return core::normalized(core::cross(slope(along), slope(across)));
}

// A plain ball with four shape keys, as a model file would have them.
runtime::ModelData make_ball() {
    runtime::ModelData ball;
    for (std::uint32_t ring = 0; ring <= k_rings; ++ring) {
        for (std::uint32_t side = 0; side <= k_sides; ++side) {
            const Vec3 at = on_ball(static_cast<float>(ring), static_cast<float>(side));
            ball.vertices.push_back({.position = at, .normal = at});
            if (ring < k_rings && side < k_sides) {
                const std::uint32_t a = ring * (k_sides + 1) + side;
                const std::uint32_t b = a + k_sides + 1;
                ball.indices.insert(ball.indices.end(), {a, b, b + 1, a, b + 1, a + 1});
            }
        }
    }
    const auto add = [&](const char* name, const Shape& shape) {
        runtime::ModelShapeKey key{.name = name, .moves = {}};
        for (std::uint32_t i = 0; i < ball.vertices.size(); ++i) {
            const Vec3 at = ball.vertices[i].position;
            key.moves.push_back(
                {.vertex = i, .position = shape(at) - at, .normal = normal_of(at, shape) - at});
        }
        ball.shape_keys.push_back(std::move(key));
    };
    add("wide", [](Vec3 at) { return Vec3{at.x * 1.5f, at.y, at.z}; });
    add("tall", [](Vec3 at) { return Vec3{at.x, at.y * (at.y > 0.0f ? 1.6f : 1.0f), at.z}; });
    add("dent", [](Vec3 at) {
        const Vec3 from = at - Vec3{0.0f, 0.0f, 1.0f};
        return at - Vec3{0.0f, 0.0f, 0.8f * std::exp(-core::dot(from, from) * 5.0f)};
    });
    add("flat", [](Vec3 at) { return Vec3{at.x, at.y * 0.55f, at.z}; });
    ball.materials.push_back({.base_color = {0.85f, 0.45f, 0.3f, 1.0f}, .roughness = 0.5f});
    ball.parts.push_back({.index_count = static_cast<std::uint32_t>(ball.indices.size()),
                          .bounds = {},
                          .reshapes = true});
    return ball;
}

class FacesSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_faces.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_swinging.initialize(app, m_animation); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/shapes.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        m_ball = m_world->find("ball");
        m_beam = m_world->find("beam");
        m_loose = m_world->find("loose");
        m_breeze = m_world->find("breeze");
        auto ball = runtime::create_model_asset(*app.device(), make_ball());
        if (!ball.has_value()) {
            return ball.error();
        }
        m_world->registry().emplace<runtime::MeshRenderer>(
            m_ball, std::make_shared<const runtime::ModelAsset>(std::move(ball).value()));

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // Checks compare a picture: play up to this moment, and no further.
        if (const auto hold = config.get_float("demo.time"); hold.has_value()) {
            m_held = true;
            // A few frames with a wrong shape come before the one that is compared, which so shows
            // that the vertices on the graphics card change.
            face().show("tall", 1.0f);
            face().blink.clear();
            for (float time = 0.0f; time < static_cast<float>(*hold); time += k_step) {
                step(k_step);
            }
        }
        m_world->update_transforms();
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto seconds = static_cast<float>(time.delta_seconds);
        if (!m_held) {
            for (const char* const shape : k_shapes) {
                if (app.input().was_pressed(shape)) {
                    face().shows.contains(shape) ? face().hide(shape) : face().show(shape, 1.0f);
                }
            }
            if (app.input().was_pressed("wind")) {
                float& strength = m_world->registry().get<runtime::Wind>(m_breeze).strength;
                strength = strength > 0.0f ? 0.0f : 1.0f;
            }
            if (app.input().was_pressed("pause")) {
                m_paused = !m_paused;
            }
            step(seconds);
            m_camera.update(app, seconds);
        } else if (m_frames == 3) {
            face().hide("tall");
            face().show("wide", 0.4f);
            face().show("dent", 1.0f);
            m_faces.update(*m_world, 1.0f);
        }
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
        // How far the swinging tentacle's skin is from standing straight.
        const auto& skinning = m_world->registry().get<runtime::Animator>(m_loose).skinning;
        const bool swung = !skinning.empty() && !skinning[0].empty() &&
                           std::abs(skinning[0].back().columns[3].x) > 0.01f;
        const bool shaped = !face().weights.empty() && face().weights[2] > 0.9f;
        const std::string report =
            std::format("frames={} draws={} shaped={} swung={}", m_frames,
                        m_renderer.last_draw_count(), shaped ? 1 : 0, swung ? 1 : 0);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    runtime::Face& face() {
        return m_world->registry().get<runtime::Face>(m_ball);
    }

    void step(float seconds) {
        if (!m_paused) {
            m_seconds += seconds;
            m_world->registry().get<runtime::Transform>(m_beam).position.x =
                1.4f + 0.7f * std::sin(m_seconds * 2.6f);
        }
        m_animation.update(*m_world, seconds);
        m_faces.update(*m_world, seconds);
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    runtime::Faces m_faces;
    runtime::SwingingJoints m_swinging;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    runtime::Entity m_ball = runtime::k_no_entity;
    runtime::Entity m_beam = runtime::k_no_entity;
    runtime::Entity m_loose = runtime::k_no_entity;
    runtime::Entity m_breeze = runtime::k_no_entity;
    float m_seconds = 0.0f;
    bool m_paused = false;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<FacesSample>();
}
