// A character and its camera (docs/guides/characters.md): the scene gives the hero a `character`,
// which Physics3D moves up stairs, along walls and on the lift, and FollowCamera moves the scene's
// camera behind it, over the shoulder or turning around it. The game turns the player's input into
// where the hero walks, turns it to face that way, and moves the lift.
//
// Controls: WASD or the left stick walk, the mouse or the right stick look, Shift or the left
// shoulder runs, Space or south jumps, Control or east crouches, the right mouse button or the left
// trigger aims, V or the right stick's click changes the view, Tab or the right shoulder locks on
// to a red post. F or north shows the physics shapes, R or start begins again, Escape quits.

#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/follow_camera.h"
#include "dream/runtime/game.h"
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
#include <optional>
#include <string>

using namespace dream;
using camera_rig::View;
using core::Vec3;

namespace {

constexpr float k_step = 1.0f / 120.0f;
constexpr float k_walk_speed = 2.2f;
constexpr float k_run_speed = 4.5f;
constexpr float k_crouch_speed = 1.2f;
constexpr float k_jump_speed = 4.5f;
constexpr float k_radius = 0.3f;
constexpr float k_standing = 1.8f;
constexpr float k_crouching = 1.1f;
constexpr float k_lock_reach = 14.0f;

// What the player asks for in a step.
struct Wishes {
    Vec3 walk; // At most 1 long.
    bool run = false;
    bool crouch = false;
};

class ThirdPerson final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Before the scene loads, so its "rigid_body" and "character" components are known.
        if (auto ready = m_physics.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_camera.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Crates and people don't push the camera about.
        const auto level = m_physics.layers({"level"});
        if (!level.has_value()) {
            return level.error();
        }
        m_level = level.value();
        m_camera.set_obstacle_layers(m_level);

        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        if (auto loaded = load_scene(app); !loaded.has_value()) {
            return loaded;
        }
        // Checks compare a picture: the hero walks for a while, the same every run, and holds
        // there.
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
            step(static_cast<float>(step_seconds));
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
        if (!m_held) {
            const auto seconds = static_cast<float>(time.delta_seconds);
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            play(app);
            m_camera.update(app, seconds);
            turn_hero(seconds);
        }
        m_world->update_transforms();
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        if (m_show_shapes) {
            m_physics.debug_draw(m_renderer.debug_lines());
        }
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.6f, 0.72f, 0.86f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const runtime::Registry& registry = m_world->registry();
        const std::string report =
            std::format("frames={} height={:.2f} stands={} view={}", m_frames,
                        registry.get<runtime::Transform>(m_hero).position.y,
                        registry.get<runtime::Character3D>(m_hero).stands() ? 1 : 0,
                        m_camera.rig()->view() == View::Orbit ? "orbit" : "over_shoulder");
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    core::Result<void> load_scene(runtime::App& app) {
        auto world = app.scenes().load("assets:/scenes/yard.toml");
        if (!world.has_value()) {
            return world.error();
        }
        // The camera and the physics leave the old world before it goes.
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        m_world = std::move(world).value();
        m_hero = m_world->find("hero");
        m_body = m_world->find("hero_body");
        m_lift = m_world->find("lift");
        m_targets = {m_world->find("target_0"), m_world->find("target_1"),
                     m_world->find("target_2")};
        m_world->update_transforms();
        m_physics.attach(m_world.get());
        m_camera.attach(m_world.get(), &m_physics);
        m_camera.follow(m_hero);
        m_wishes = {};
        m_crouched = false;
        m_seconds = 0.0f;
        return {};
    }

    // Reads the player's input.
    void play(const runtime::App& app) {
        const runtime::InputActions& input = app.input();
        m_wishes = {.walk = m_camera.walk(app),
                    .run = input.is_down("run"),
                    .crouch = input.is_down("crouch")};
        if (input.was_pressed("jump")) {
            hero().jump = k_jump_speed;
        }
        m_camera.set_aiming(input.is_down("aim"));
        if (input.was_pressed("view")) {
            m_camera.rig()->set_view(m_camera.rig()->view() == View::Orbit ? View::OverShoulder
                                                                           : View::Orbit);
        }
        if (input.was_pressed("lock_on")) {
            m_camera.lock_on(m_camera.locked_on() == runtime::k_no_entity ? nearest_target()
                                                                          : runtime::k_no_entity,
                             0.3f);
        }
    }

    // The target nearest the middle of the picture, of those in reach and in sight.
    [[nodiscard]] runtime::Entity nearest_target() const {
        const runtime::Registry& registry = m_world->registry();
        const Vec3 eye = registry.get<runtime::Transform>(m_hero).position + Vec3{0.0f, 1.6f, 0.0f};
        const camera_rig::CameraRig& rig = *m_camera.rig();
        const Vec3 ahead = core::rotate(camera_rig::look_rotation(rig.yaw(), rig.pitch()),
                                        Vec3{0.0f, 0.0f, -1.0f});
        runtime::Entity best = runtime::k_no_entity;
        float straightest = 0.3f;
        for (const runtime::Entity target : m_targets) {
            const Vec3 way = registry.get<runtime::Transform>(target).position - eye;
            const float distance = core::length(way);
            const Vec3 direction = way / distance;
            const float straight = core::dot(direction, ahead);
            if (distance < k_lock_reach && straight > straightest &&
                !m_physics.cast_ray(eye, direction, distance, {.layers = m_level})) {
                best = target;
                straightest = straight;
            }
        }
        return best;
    }

    void step(float seconds) {
        m_seconds += seconds;
        // Up to the platform and down, waiting at each end.
        const float wave = std::clamp(1.4f * std::sin(m_seconds * 0.7f), -1.0f, 1.0f);
        m_world->registry().get<runtime::Transform>(m_lift).position.y = 0.9f + wave;

        // It can only stand up where there is room.
        if (m_wishes.crouch != m_crouched &&
            m_physics.resize_character(m_hero, k_radius,
                                       m_wishes.crouch ? k_crouching : k_standing)) {
            m_crouched = m_wishes.crouch;
            const float half = 0.5f * (m_crouched ? k_crouching : k_standing);
            auto& body = m_world->registry().get<runtime::Transform>(m_body);
            body.position.y = half;
            body.scale.y = half;
        }
        const bool slow = m_crouched || m_camera.aiming();
        const float speed = slow ? k_crouch_speed : (m_wishes.run ? k_run_speed : k_walk_speed);
        hero().walk = m_wishes.walk * speed;
        m_physics.step(seconds);
    }

    // The way it walks, or the way the camera looks while it aims or is locked on, so that it steps
    // aside and backward instead.
    void turn_hero(float seconds) {
        const bool strafes = m_camera.aiming() || m_camera.locked_on() != runtime::k_no_entity;
        const Vec3 walk = m_wishes.walk;
        if (!strafes && core::length(walk) < 0.05f) {
            return;
        }
        const float yaw = strafes ? m_camera.rig()->yaw() : std::atan2(-walk.x, -walk.z);
        core::Quat& rotation = m_world->registry().get<runtime::Transform>(m_hero).rotation;
        rotation = core::slerp(rotation, camera_rig::look_rotation(yaw, 0.0f),
                               1.0f - std::exp(-seconds * 12.0f));
    }

    // Through the doorway, up the stairs and then locked on to the post below.
    void follow_script(const runtime::App& app, float seconds) {
        for (float at = 0.0f; at < seconds; at += k_step) {
            const bool walks = at < 3.6f;
            m_wishes = {.walk = walks ? Vec3{0.0f, 0.0f, -1.0f} : Vec3{}, .run = true};
            step(k_step);
            m_physics.update_transforms(1.0f);
            if (!walks) {
                m_camera.lock_on(m_targets[2], 0.3f);
            }
            m_camera.update(app, k_step);
            turn_hero(k_step);
        }
    }

    [[nodiscard]] runtime::Character3D& hero() {
        return m_world->registry().get<runtime::Character3D>(m_hero);
    }

    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::FollowCamera m_camera;
    std::unique_ptr<runtime::World> m_world;
    runtime::Entity m_hero = runtime::k_no_entity;
    runtime::Entity m_body = runtime::k_no_entity;
    runtime::Entity m_lift = runtime::k_no_entity;
    std::array<runtime::Entity, 3> m_targets{};
    Wishes m_wishes;
    std::uint32_t m_level = 0;
    float m_seconds = 0.0f;
    bool m_crouched = false;
    bool m_held = false;
    bool m_show_shapes = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ThirdPerson>();
}
