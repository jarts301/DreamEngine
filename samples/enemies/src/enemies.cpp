// Enemies (docs/guides/enemies.md): two guards with a Watcher, a Navigator and a Behavior each.
// They walk their rounds, look into what they hear, chase the hero around walls once they notice
// them, search where they lost them, and go back.
//
// Controls: WASD or the left stick walk, the mouse or the right stick look, Shift or the left
// shoulder runs, which guards hear. E or south opens and closes the door, Q or west knocks on what
// is near. F or north shows what the guards see and where they can go. R or start begins again,
// Escape quits.

#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/behaviors.h"
#include "dream/runtime/follow_camera.h"
#include "dream/runtime/game.h"
#include "dream/runtime/navigation.h"
#include "dream/runtime/perception.h"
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

constexpr float k_step = 1.0f / 60.0f;
constexpr float k_walk_speed = 1.5f;
constexpr float k_run_speed = 2.8f;
// How fast the "walk" clip goes over the ground.
constexpr float k_clip_speed = 1.2f;
// How far each kind of step and a knock carry, in meters.
constexpr float k_walk_noise = 2.0f;
constexpr float k_run_noise = 9.0f;
constexpr float k_knock_noise = 14.0f;
constexpr float k_stride = 0.8f;
constexpr float k_flash_seconds = 0.4f;
constexpr float k_door_height = 1.0f;

// What the hero is told to do.
struct Orders {
    Vec3 walk;
    bool run = false;
    bool use = false;
    bool knock = false;
};

class Enemies final : public runtime::Game {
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
        if (auto ready = m_navigation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_perception.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_behaviors.initialize(app, &m_navigation, &m_perception);
            !ready.has_value()) {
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
        m_perception.stop_at_walls(&m_physics, level.value());
        m_behaviors.on("attack",
                       [this](const runtime::BehaviorAction& now) { return attack(now); });

        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        if (auto loaded = load_scene(app); !loaded.has_value()) {
            return loaded;
        }
        // Checks compare a picture: the hero goes a set way, the same every run, and holds there.
        if (const auto time = app.config().get_float("demo.time")) {
            follow_script(static_cast<float>(*time));
            m_held = true;
            m_show = true;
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
        if (input.was_pressed("show")) {
            m_show = !m_show;
        }
        if (m_held) {
            m_world->update_transforms();
        } else {
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            const float seconds = static_cast<float>(time.delta_seconds);
            const bool run = input.is_down("run");
            update({.walk = m_camera.walk(app) * (run ? k_run_speed : k_walk_speed),
                    .run = run,
                    .use = input.was_pressed("use"),
                    .knock = input.was_pressed("knock")},
                   seconds);
            m_camera.update(app, seconds);
            m_world->update_transforms();
        }
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        if (m_show) {
            m_navigation.debug_draw(*m_world, m_renderer.debug_lines());
            m_perception.debug_draw(*m_world, m_renderer.debug_lines());
        }
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.6f, 0.72f, 0.86f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        std::string report = std::format("frames={} heard={} noticed={} hits={} lost={}", m_frames,
                                         m_heard, m_noticed, m_hits, m_lost);
        for (const Guard& guard : m_guards) {
            report += std::format(" [{}]", behavior(guard).doing);
        }
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    struct Guard {
        runtime::Entity entity = runtime::k_no_entity;
        runtime::Entity body = runtime::k_no_entity;
        bool noticed = false;
        bool suspects = false;
    };

    core::Result<void> load_scene(runtime::App& app) {
        auto world = app.scenes().load("assets:/scenes/house.toml");
        if (!world.has_value()) {
            return world.error();
        }
        // The camera and the physics leave the old world before it goes.
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        m_world = std::move(world).value();
        m_hero = m_world->find("hero");
        m_body = m_world->find("hero_body");
        m_door = m_world->find("door");
        for (std::size_t i = 0; i < m_guards.size(); ++i) {
            const std::string name = std::format("guard_{}", i + 1);
            m_guards[i] = {.entity = m_world->find(name), .body = m_world->find(name + "/body")};
        }
        m_tint = m_world->registry().get<runtime::MeshRenderer>(m_body).tint;
        m_open = false;
        m_flash = 0.0f;
        m_walked = 0.0f;
        // The guards' first ways are there before they are.
        m_navigation.finish(*m_world);
        m_physics.attach(m_world.get());
        m_camera.attach(m_world.get(), &m_physics);
        m_camera.rig()->set_view(camera_rig::View::Orbit);
        m_camera.follow(m_hero);
        return {};
    }

    void update(const Orders& orders, float seconds) {
        runtime::Registry& registry = m_world->registry();
        auto& hero = registry.get<runtime::Character3D>(m_hero);
        hero.walk = orders.walk;
        const Vec3 at = registry.get<runtime::Transform>(m_hero).position;
        turn_hero(orders.walk, seconds);

        // A step every stride, which is louder at a run.
        m_walked += core::length(Vec3{hero.velocity.x, 0.0f, hero.velocity.z}) * seconds;
        if (m_walked >= k_stride) {
            m_walked = 0.0f;
            m_perception.make_noise(at, orders.run ? k_run_noise : k_walk_noise, m_hero);
        }
        if (orders.knock) {
            m_perception.make_noise(at + Vec3{0.0f, 1.0f, 0.0f}, k_knock_noise);
        }
        move_door(orders.use, seconds);

        // What they notice, then what they decide, then where they walk.
        m_world->update_transforms();
        m_perception.update(*m_world, seconds);
        count_guards();
        m_behaviors.update(*m_world, seconds);
        m_navigation.update(*m_world, seconds);

        animate(m_body, hero);
        for (const Guard& guard : m_guards) {
            animate(guard.body, registry.get<runtime::Character3D>(guard.entity));
        }
        m_animation.update(*m_world, seconds);
        m_flash = std::max(m_flash - seconds, 0.0f);
        const float part = m_flash / k_flash_seconds;
        registry.get<runtime::MeshRenderer>(m_body).tint =
            m_tint * (1.0f - part) + core::Vec4{1.0f, 0.1f, 0.1f, 1.0f} * part;
        m_world->update_transforms();
    }

    // What the guards' plan calls "attack": a swing that hits whoever is still near halfway.
    behavior::Status attack(const runtime::BehaviorAction& now) {
        runtime::Registry& registry = now.world.registry();
        const auto guard =
            std::ranges::find(m_guards, now.entity, [](const Guard& one) { return one.entity; });
        if (guard == m_guards.end() || now.stops) {
            return behavior::Status::Failed;
        }
        constexpr float k_hits_at = 0.35f;
        constexpr float k_lasts = 0.8f;
        if (now.begins) {
            registry.get<runtime::AnimatorGraph>(guard->body).trigger("attack");
        }
        const Vec3 way = registry.get<runtime::Transform>(m_hero).position -
                         registry.get<runtime::Transform>(now.entity).position;
        if (now.elapsed >= k_hits_at && now.elapsed - now.seconds < k_hits_at &&
            core::length(way) < 1.6f) {
            ++m_hits;
            m_flash = k_flash_seconds;
        }
        return now.elapsed >= k_lasts ? behavior::Status::Done : behavior::Status::Running;
    }

    void count_guards() {
        for (Guard& guard : m_guards) {
            const auto known = m_perception.surest(guard.entity);
            const bool noticed = known.has_value() && known->noticed;
            const bool suspects = known.has_value() && !known->noticed;
            m_noticed += noticed && !guard.noticed ? 1 : 0;
            m_lost += !noticed && guard.noticed ? 1 : 0;
            m_heard += suspects && !guard.suspects && known->hears ? 1 : 0;
            guard.noticed = noticed;
            guard.suspects = suspects;
        }
    }

    // Up into the wall when it opens. The guards' ways change once it rests.
    void move_door(bool use, float seconds) {
        runtime::Registry& registry = m_world->registry();
        Vec3& door = registry.get<runtime::Transform>(m_door).position;
        const Vec3 hero = registry.get<runtime::Transform>(m_hero).position;
        const Vec3 way{door.x - hero.x, 0.0f, door.z - hero.z};
        if (use && core::length(way) < 2.2f) {
            m_open = !m_open;
        }
        const float aim = m_open ? k_door_height + 2.05f : k_door_height;
        door.y += std::clamp(aim - door.y, -3.0f * seconds, 3.0f * seconds);
        registry.get<runtime::NavigationBlocker>(m_door).enabled = !m_open;
    }

    void turn_hero(Vec3 walk, float seconds) {
        if (core::length(walk) < 0.05f) {
            return;
        }
        core::Quat& rotation = m_world->registry().get<runtime::Transform>(m_hero).rotation;
        rotation =
            core::slerp(rotation, camera_rig::look_rotation(std::atan2(-walk.x, -walk.z), 0.0f),
                        1.0f - std::exp(-seconds * 12.0f));
    }

    void animate(runtime::Entity body, const runtime::Character3D& character) {
        auto& graph = m_world->registry().get<runtime::AnimatorGraph>(body);
        const float speed = core::length(Vec3{character.velocity.x, 0.0f, character.velocity.z});
        graph.set("speed", speed);
        graph.set("pace", std::max(speed / k_clip_speed, 1.0f));
    }

    [[nodiscard]] const runtime::Behavior& behavior(const Guard& guard) const {
        return m_world->registry().get<runtime::Behavior>(guard.entity);
    }

    // Opens the door, is noticed on the other side, runs back and closes it. The guard has to go
    // around.  Seen from the scene's own camera, above the house.
    void follow_script(float seconds) {
        const int steps = static_cast<int>(std::lround(seconds / k_step));
        for (int i = 0; i < steps; ++i) {
            const float at = static_cast<float>(i) * k_step;
            Orders orders{.run = at > 4.0f, .use = i == 120 || i == 340};
            if (at < 2.0f) {
                orders.walk = Vec3{-2.2f, 0.0f, -3.0f} * (k_walk_speed / 3.72f);
            } else if (at > 2.8f && at < 4.0f) {
                orders.walk = {0.0f, 0.0f, -k_walk_speed};
            } else if (at >= 5.0f && at < 6.2f) {
                orders.walk = {0.0f, 0.0f, k_run_speed};
            }
            m_physics.step(k_step);
            m_physics.update_transforms(1.0f);
            // So that every run finds the same ways at the same time.
            m_navigation.finish(*m_world);
            update(orders, k_step);
        }
        m_world->update_transforms();
    }

    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::Animation m_animation;
    runtime::Navigation m_navigation;
    runtime::Perception m_perception;
    runtime::Behaviors m_behaviors;
    runtime::FollowCamera m_camera;
    std::unique_ptr<runtime::World> m_world;
    runtime::Entity m_hero = runtime::k_no_entity;
    runtime::Entity m_body = runtime::k_no_entity;
    runtime::Entity m_door = runtime::k_no_entity;
    std::array<Guard, 2> m_guards;
    core::Vec4 m_tint;
    bool m_open = false;
    float m_walked = 0.0f;
    float m_flash = 0.0f;
    int m_heard = 0;
    int m_noticed = 0;
    int m_hits = 0;
    int m_lost = 0;
    bool m_held = false;
    bool m_show = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Enemies>();
}
