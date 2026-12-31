// Bodies that fit the ground (docs/guides/bodies.md): people whose feet lie on steps, slopes and
// blocks, whose heads turn to a ball that floats by, and who fall limp when they are shoved, from
// how they stood, and get up again where they came to rest.
//
// Controls: WASD or the left stick walk, the mouse or the right stick look, Shift or the left
// shoulder runs. E, the left mouse button or south shoves who is near, Q or west lets the hero
// fall. F or north turns the fitting of feet and heads off and on, to see what it does. R or start
// begins again, Escape quits.

#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/follow_camera.h"
#include "dream/runtime/game.h"
#include "dream/runtime/inverse_kinematics.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/ragdolls.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string_view>

using namespace dream;
using core::Vec3;

namespace {

constexpr float k_step = 1.0f / 60.0f;
constexpr float k_walk_speed = 1.4f;
constexpr float k_run_speed = 2.6f;
// How fast the "walk" clip goes over the ground.
constexpr float k_clip_speed = 1.2f;
constexpr float k_shove_reach = 1.8f;
constexpr float k_shove = 55.0f; // Newton-seconds.
// How long they lie still before they get up.
constexpr float k_lies = 1.0f;

struct Person {
    runtime::Entity entity = runtime::k_no_entity;
    runtime::Entity body = runtime::k_no_entity;
    float rested = 0.0f;
};

class Bodies final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        // All before the scene loads, so their components are known. Bodies fall from the pose that
        // the fitting left, so it comes first.
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_physics.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_kinematics.initialize(app, m_animation); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_ragdolls.initialize(app, m_animation, m_physics); !ready.has_value()) {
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
        m_kinematics.set_physics(&m_physics, level.value());

        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        if (auto loaded = load_scene(app); !loaded.has_value()) {
            return loaded;
        }
        // Checks compare a picture: the same happens every run, and holds there.
        if (const auto time = app.config().get_float("demo.time")) {
            follow_script(static_cast<float>(*time));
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
        if (input.was_pressed("fit")) {
            m_fits = !m_fits;
        }
        if (!m_held) {
            const auto seconds = static_cast<float>(time.delta_seconds);
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            if (input.was_pressed("shove")) {
                shove_nearest();
            }
            if (input.was_pressed("fall")) {
                ragdoll(m_people[0]).limp = true;
            }
            update(m_camera.walk(app) * (input.is_down("run") ? k_run_speed : k_walk_speed),
                   seconds);
            m_camera.update(app, seconds);
        }
        m_world->update_transforms();
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.6f, 0.72f, 0.86f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const runtime::Registry& registry = m_world->registry();
        const auto& legs = registry.get<runtime::Legs>(m_people[0].body);
        std::string report = std::format("frames={} shoved={} rose={} hips={:.2f}", m_frames,
                                         m_shoved, m_rose, legs.hips_moved);
        for (const runtime::Legs::Foot& foot : legs.feet) {
            report += std::format(" foot={:.2f}", foot.rise);
        }
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    core::Result<void> load_scene(runtime::App& app) {
        auto world = app.scenes().load("assets:/scenes/steps.toml");
        if (!world.has_value()) {
            return world.error();
        }
        // The camera and the physics leave the old world before it goes.
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        m_world = std::move(world).value();
        runtime::Registry& registry = m_world->registry();
        m_ball = m_world->find("ball");
        m_ball_home = registry.get<runtime::Transform>(m_ball).position;
        constexpr std::array<std::string_view, 4> k_names{"hero", "person_1", "person_2",
                                                          "person_3"};
        const std::array<core::Vec4, 4> tints{{{0.45f, 0.65f, 1.0f, 1.0f},
                                               {1.0f, 0.6f, 0.35f, 1.0f},
                                               {0.6f, 0.85f, 0.45f, 1.0f},
                                               {0.85f, 0.5f, 0.8f, 1.0f}}};
        for (std::size_t i = 0; i < m_people.size(); ++i) {
            m_people[i] = {.entity = m_world->find(k_names[i]),
                           .body = m_world->find(std::format("{}/body", k_names[i]))};
            registry.get<runtime::LookAt>(m_people[i].body).target = m_ball;
            registry.get<runtime::MeshRenderer>(m_people[i].body).tint = tints[i];
        }
        m_seconds = 0.0f;
        m_physics.attach(m_world.get());
        m_camera.attach(m_world.get(), &m_physics);
        m_camera.rig()->set_view(camera_rig::View::Orbit);
        m_camera.follow(m_people[0].entity);
        return {};
    }

    void update(Vec3 walk, float seconds) {
        runtime::Registry& registry = m_world->registry();
        m_seconds += seconds;
        registry.get<runtime::Transform>(m_ball).position =
            m_ball_home + Vec3{2.2f * std::sin(m_seconds * 0.6f),
                               0.25f * std::sin(m_seconds * 1.7f),
                               0.6f * std::cos(m_seconds * 0.6f) - 0.6f};

        const bool stands = ragdoll(m_people[0]).state == runtime::Ragdoll::State::Posed;
        registry.get<runtime::Character3D>(m_people[0].entity).walk = stands ? walk : Vec3{};
        if (stands && core::length(walk) > 0.05f) {
            core::Quat& rotation = registry.get<runtime::Transform>(m_people[0].entity).rotation;
            rotation =
                core::slerp(rotation, camera_rig::look_rotation(std::atan2(-walk.x, -walk.z), 0.0f),
                            1.0f - std::exp(-seconds * 12.0f));
        }

        for (Person& person : m_people) {
            const Vec3 velocity = registry.get<runtime::Character3D>(person.entity).velocity;
            const float speed = core::length(Vec3{velocity.x, 0.0f, velocity.z});
            auto& graph = registry.get<runtime::AnimatorGraph>(person.body);
            graph.set("speed", speed);
            graph.set("pace", std::max(speed / k_clip_speed, 1.0f));
            registry.get<runtime::Legs>(person.body).enabled = m_fits;
            registry.get<runtime::LookAt>(person.body).enabled = m_fits;

            // Whoever has lain still for a while gets up. A game with a clip for that plays it now,
            // chosen by the ragdoll's face_up and toward.
            runtime::Ragdoll& body = ragdoll(person);
            person.rested = body.resting ? person.rested + seconds : 0.0f;
            if (body.limp && person.rested > k_lies) {
                body.limp = false;
                ++m_rose;
            }
        }
        // Where the clips have everyone, then what the ground, the ball and the shoves change.
        m_animation.update(*m_world, seconds);
    }

    void shove_nearest() {
        const runtime::Registry& registry = m_world->registry();
        const Vec3 from = registry.get<runtime::Transform>(m_people[0].entity).position;
        Person* nearest = nullptr;
        float reach = k_shove_reach;
        for (Person& person : m_people) {
            const float distance =
                core::length(registry.get<runtime::Transform>(person.entity).position - from);
            if (&person != m_people.data() && distance < reach) {
                nearest = &person;
                reach = distance;
            }
        }
        if (nearest != nullptr) {
            const Vec3 at = registry.get<runtime::Transform>(nearest->entity).position;
            shove(*nearest, Vec3{at.x - from.x, 0.0f, at.z - from.z});
        }
    }

    // On the chest, or nearly.
    void shove(Person& person, Vec3 way) {
        const Vec3 at = m_world->registry().get<runtime::Transform>(person.entity).position;
        const Vec3 direction =
            core::length(way) > 0.01f ? core::normalized(way) : Vec3{0.0f, 0.0f, 1.0f};
        runtime::Ragdoll& body = ragdoll(person);
        body.limp = true;
        body.push(at + Vec3{0.0f, 1.35f, 0.0f}, direction * k_shove);
        ++m_shoved;
    }

    [[nodiscard]] runtime::Ragdoll& ragdoll(const Person& person) {
        return m_world->registry().get<runtime::Ragdoll>(person.body);
    }

    // The one on the landing is shoved down the stairs. Seen from the scene's own camera.
    void follow_script(float seconds) {
        const int steps = static_cast<int>(std::lround(seconds / k_step));
        for (int i = 0; i < steps; ++i) {
            if (i == 60) {
                shove(m_people[3], Vec3{1.0f, 0.0f, 0.4f});
            }
            m_physics.step(k_step);
            m_physics.update_transforms(1.0f);
            update({}, k_step);
        }
        m_world->update_transforms();
    }

    // The animation before what changes its poses, and the physics before what puts bodies in it.
    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::Animation m_animation;
    runtime::InverseKinematics m_kinematics;
    runtime::Ragdolls m_ragdolls;
    runtime::FollowCamera m_camera;
    std::unique_ptr<runtime::World> m_world;
    std::array<Person, 4> m_people;
    runtime::Entity m_ball = runtime::k_no_entity;
    Vec3 m_ball_home;
    float m_seconds = 0.0f;
    bool m_fits = true;
    bool m_held = false;
    int m_shoved = 0;
    int m_rose = 0;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Bodies>();
}
