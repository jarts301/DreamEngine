// Fighting (docs/guides/fighting.md): the hero's AnimatorGraph blends standing and walking by its
// speed, with its arms in a layer of their own that swings while its legs go on walking. The sword
// hangs on its hand's joint, and Hits finds which part of which dummy it passes through.
//
// Controls: WASD or the left stick walk, the mouse or the right stick look, Shift or the left
// shoulder walks faster, the left mouse button, J or west swings, the right mouse button, K or the
// left trigger holds the arms still, Tab or the right stick's click locks on to the nearest dummy.
// F or north shows the weapon and hurt boxes, R or start begins again, Escape quits.

#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/follow_camera.h"
#include "dream/runtime/game.h"
#include "dream/runtime/hits.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>

using namespace dream;
using core::Vec3;

namespace {

constexpr float k_step = 1.0f / 120.0f;
constexpr float k_walk_speed = 1.5f;
constexpr float k_fast_speed = 2.6f;
// How fast the "walk" clip goes over the ground.
constexpr float k_clip_speed = 1.2f;
constexpr float k_flash_seconds = 0.3f;
constexpr float k_lock_height = 1.1f;
// The graph's layer for the arms.
constexpr std::size_t k_arms = 1;

struct Dummy {
    runtime::Entity entity = runtime::k_no_entity;
    float flash = 0.0f;
};

class Combat final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        // All before the scene loads, so their components are known.
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_physics.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_hits.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_camera.initialize(app); !ready.has_value()) {
            return ready;
        }
        const auto level = m_physics.layers({"level"});
        if (!level.has_value()) {
            return level.error();
        }
        m_camera.set_obstacle_layers(level.value());
        m_hits.stop_at_walls(&m_physics, level.value());

        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        if (auto loaded = load_scene(app); !loaded.has_value()) {
            return loaded;
        }
        // Checks compare a picture: the hero walks and swings, the same every run, and holds there.
        if (const auto time = app.config().get_float("demo.time")) {
            follow_script(app, static_cast<float>(*time));
            m_held = true;
        } else {
            app.set_mouse_captured(true);
        }
        return {};
    }

    void on_fixed_update(runtime::App& /*app*/, double step_seconds) override {
        if (!m_held) {
            m_physics.step(static_cast<float>(step_seconds));
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const runtime::InputActions& input = app.input();
        if (input.was_pressed("restart")) {
            if (auto loaded = load_scene(app); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
            }
        }
        if (input.was_pressed("shapes")) {
            m_show_shapes = !m_show_shapes;
        }
        if (m_held) {
            m_world->update_transforms();
        } else {
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            if (input.was_pressed("lock_on")) {
                m_camera.lock_on(m_camera.locked_on() == runtime::k_no_entity
                                     ? nearest_dummy()
                                     : runtime::k_no_entity,
                                 k_lock_height);
            }
            const float speed = input.is_down("run") ? k_fast_speed : k_walk_speed;
            update(app, m_camera.walk(app) * speed, input.was_pressed("attack"),
                   input.is_down("steady"), static_cast<float>(time.delta_seconds));
        }
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        if (m_show_shapes) {
            runtime::Hits::debug_draw(*m_world, m_renderer.debug_lines());
        }
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.6f, 0.72f, 0.86f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} swings={} hits={} part={} wall={} arms={}", m_frames, m_swings,
                        m_hit_count, m_last_part, m_behind_wall, graph().states[k_arms].name);
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    core::Result<void> load_scene(runtime::App& app) {
        auto world = app.scenes().load("assets:/scenes/arena.toml");
        if (!world.has_value()) {
            return world.error();
        }
        // The camera and the physics leave the old world before it goes.
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        m_world = std::move(world).value();
        m_hero = m_world->find("hero");
        m_body = m_world->find("hero_body");
        m_sword = m_world->find("sword");
        for (std::size_t i = 0; i < m_dummies.size(); ++i) {
            m_dummies[i] = {.entity = m_world->find(std::format("dummy_{}", i))};
        }
        m_tint = m_world->registry().get<runtime::MeshRenderer>(m_dummies[0].entity).tint;
        m_world->update_transforms();
        m_physics.attach(m_world.get());
        m_camera.attach(m_world.get(), &m_physics);
        m_camera.rig()->set_view(camera_rig::View::Orbit);
        m_camera.follow(m_hero);
        return {};
    }

    void update(const runtime::App& app, Vec3 walk, bool attack, bool steady, float seconds) {
        runtime::Registry& registry = m_world->registry();
        auto& hero = registry.get<runtime::Character3D>(m_hero);
        hero.walk = walk;
        m_camera.update(app, seconds);
        turn_hero(walk, seconds);

        const Vec3 over_ground{hero.velocity.x, 0.0f, hero.velocity.z};
        const float speed = core::length(over_ground);
        graph().set("speed", speed);
        graph().set("pace", std::max(speed / k_clip_speed, 1.0f));
        graph().set("steady", steady);
        if (attack) {
            graph().trigger("attack");
        }
        const bool was_swinging = graph().is_in("swing", k_arms);
        m_animation.update(*m_world, seconds);

        // An attack's own clip would say when with events, "swing_begin" and "swing_end".
        const bool swinging = graph().is_in("swing", k_arms);
        auto& sword = registry.get<runtime::Weapon>(m_sword);
        if (swinging && !was_swinging) {
            sword.begin();
            ++m_swings;
        } else if (!swinging && was_swinging) {
            sword.end();
        }

        m_world->update_transforms();
        for (const runtime::WeaponHit& hit : m_hits.update(*m_world)) {
            ++m_hit_count;
            m_last_part = hit.part;
            DREAM_LOG_INFO("Hit a dummy's {}", hit.part);
            for (Dummy& dummy : m_dummies) {
                if (dummy.entity == hit.victim) {
                    dummy.flash = k_flash_seconds;
                }
            }
            m_behind_wall += hit.victim == m_dummies[2].entity ? 1 : 0;
        }
        for (Dummy& dummy : m_dummies) {
            const float part = dummy.flash / k_flash_seconds;
            registry.get<runtime::MeshRenderer>(dummy.entity).tint =
                m_tint * (1.0f - part) + core::Vec4{1.0f, 0.1f, 0.1f, 1.0f} * part;
            dummy.flash = std::max(dummy.flash - seconds, 0.0f);
        }
    }

    // The way it walks, or toward the dummy it is locked on to.
    void turn_hero(Vec3 walk, float seconds) {
        const bool locked = m_camera.locked_on() != runtime::k_no_entity;
        if (!locked && core::length(walk) < 0.05f) {
            return;
        }
        const float yaw = locked ? m_camera.rig()->yaw() : std::atan2(-walk.x, -walk.z);
        core::Quat& rotation = m_world->registry().get<runtime::Transform>(m_hero).rotation;
        rotation = core::slerp(rotation, camera_rig::look_rotation(yaw, 0.0f),
                               1.0f - std::exp(-seconds * 12.0f));
    }

    [[nodiscard]] runtime::Entity nearest_dummy() const {
        const runtime::Registry& registry = m_world->registry();
        const Vec3 from = registry.get<runtime::Transform>(m_hero).position;
        const auto distance = [&](const Dummy& dummy) {
            return core::length(registry.get<runtime::Transform>(dummy.entity).position - from);
        };
        return std::ranges::min_element(m_dummies, {}, distance)->entity;
    }

    // Swings once at nothing on its way to a dummy, and once at it.
    void follow_script(const runtime::App& app, float seconds) {
        // Seen from its right.
        m_camera.rig()->set_direction(core::radians(60.0f), core::radians(-14.0f));
        const int steps = static_cast<int>(std::lround(seconds / k_step));
        for (int i = 0; i < steps; ++i) {
            const float at = static_cast<float>(i) * k_step;
            m_physics.step(k_step);
            m_physics.update_transforms(1.0f);
            const bool walks = at < 1.8f;
            update(app, walks ? Vec3{0.0f, 0.0f, -k_walk_speed} : Vec3{}, i == 60 || i == 420,
                   false, k_step);
        }
    }

    [[nodiscard]] runtime::AnimatorGraph& graph() {
        return m_world->registry().get<runtime::AnimatorGraph>(m_body);
    }

    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::Animation m_animation;
    runtime::Hits m_hits;
    runtime::FollowCamera m_camera;
    std::unique_ptr<runtime::World> m_world;
    runtime::Entity m_hero = runtime::k_no_entity;
    runtime::Entity m_body = runtime::k_no_entity;
    runtime::Entity m_sword = runtime::k_no_entity;
    std::array<Dummy, 3> m_dummies;
    core::Vec4 m_tint;
    std::string m_last_part = "none";
    int m_swings = 0;
    int m_hit_count = 0;
    int m_behind_wall = 0;
    bool m_held = false;
    bool m_show_shapes = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Combat>();
}
