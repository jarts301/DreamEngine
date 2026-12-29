#include "dream/runtime/follow_camera.h"

#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

namespace dream::runtime {
namespace {

using core::Vec2;
using core::Vec3;

// The level, without the character the camera follows.
class PhysicsObstacles final : public camera_rig::Obstacles {
public:
    PhysicsObstacles(const Physics3D* physics, QueryFilter3D filter)
        : m_physics(physics), m_filter(filter) {}

    float clear_distance(Vec3 from, Vec3 direction, float distance, float radius) const override {
        if (m_physics == nullptr || !(distance > 0.0f)) {
            return distance;
        }
        if (m_physics->features().shape_casts) {
            const auto hit = m_physics->cast_shape(physics3d::SphereShape{radius}, from, {},
                                                   direction, distance, m_filter);
            return hit.has_value() ? hit->distance : distance;
        }
        // Through its middle alone, so it can come nearer to corners than it should.
        const auto hit = m_physics->cast_ray(from, direction, distance + radius);
        return hit.has_value() ? std::max(hit->distance - radius, 0.0f) : distance;
    }

private:
    const Physics3D* m_physics;
    QueryFilter3D m_filter;
};

// For actions a project may leave out.
float axis(const InputActions& input, const char* negative, const char* positive) {
    return (input.has(positive) ? input.value(positive) : 0.0f) -
           (input.has(negative) ? input.value(negative) : 0.0f);
}

} // namespace

core::Result<void> FollowCamera::initialize(App& app) {
    core::Result<std::unique_ptr<camera_rig::CameraRig>> rig =
        app.create_module<camera_rig::CameraRig>();
    if (!rig.has_value()) {
        return rig.error();
    }
    return initialize(app, std::move(rig).value());
}

core::Result<void> FollowCamera::initialize(App& app, std::unique_ptr<camera_rig::CameraRig> rig) {
    if (rig == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "FollowCamera needs a camera rig"};
    }
    const core::Config& config = app.config();
    Look look;
    const auto read = [&](const char* key, float& into) {
        if (!config.contains(key)) {
            return true;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || !(*value >= 0.0) || !std::isfinite(*value)) {
            return false;
        }
        into = static_cast<float>(*value);
        return true;
    };
    for (const auto& [key, into] : {std::pair{"camera.mouse_sensitivity", &look.mouse_sensitivity},
                                    std::pair{"camera.stick_speed", &look.stick_speed}}) {
        if (!read(key, *into)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting '" + std::string(key) + "' must be a number, 0 or more"};
        }
    }
    if (config.contains("camera.invert_y")) {
        const std::optional<bool> invert = config.get_bool("camera.invert_y");
        if (!invert.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'camera.invert_y' must be true or false"};
        }
        look.invert_y = *invert;
    }
    m_look = look;
    m_rig = std::move(rig);
    return {};
}

void FollowCamera::attach(World* world, const Physics3D* physics) {
    m_world = world;
    m_physics = physics;
    m_subject = k_no_entity;
    m_target = k_no_entity;
    if (world == nullptr || m_rig == nullptr) {
        return;
    }
    m_rig->reset();
    const Entity camera = active_camera(*world);
    if (camera == k_no_entity) {
        return;
    }
    const Registry& registry = world->registry();
    const Transform& transform = registry.get<Transform>(camera);
    const std::optional<Vec3>& target = registry.get<Camera>(camera).target;
    const Vec3 forward = target.has_value()
                             ? core::normalized(*target - transform.position)
                             : core::rotate(transform.rotation, Vec3{0.0f, 0.0f, -1.0f});
    m_rig->set_direction(std::atan2(-forward.x, -forward.z),
                         std::asin(std::clamp(forward.y, -1.0f, 1.0f)));
}

void FollowCamera::follow(Entity subject) {
    m_subject = subject;
    if (m_rig != nullptr) {
        m_rig->reset();
    }
}

Entity FollowCamera::locked_on() const {
    return m_world != nullptr && m_world->registry().valid(m_target) &&
                   m_world->registry().all_of<Transform>(m_target)
               ? m_target
               : k_no_entity;
}

void FollowCamera::update(const App& app, float seconds) {
    if (m_world == nullptr || m_rig == nullptr || !m_world->registry().valid(m_subject)) {
        return;
    }
    Registry& registry = m_world->registry();
    const Entity camera = active_camera(*m_world);
    const Transform* const subject = registry.try_get<Transform>(m_subject);
    if (camera == k_no_entity || subject == nullptr) {
        return;
    }

    const InputActions& input = app.input();
    const Vec2 mouse = input.mouse_moved();
    const float stick = m_look.stick_speed * seconds;
    Vec2 turn{core::radians(mouse.x * m_look.mouse_sensitivity +
                            axis(input, "look_left", "look_right") * stick),
              core::radians(-mouse.y * m_look.mouse_sensitivity +
                            axis(input, "look_down", "look_up") * stick)};
    if (m_look.invert_y) {
        turn.y = -turn.y;
    }

    camera_rig::RigInput rig_input{
        .subject = subject->position,
        .turn = turn,
        .aiming = m_aiming,
        .seconds = seconds,
    };
    if (const Entity target = locked_on(); target != k_no_entity) {
        rig_input.lock_on =
            registry.get<Transform>(target).position + Vec3{0.0f, m_target_height, 0.0f};
    }
    const PhysicsObstacles obstacles(m_physics, {.layers = m_obstacle_layers, .ignore = m_subject});
    const std::optional<camera_rig::CameraPose> pose = m_rig->update(rig_input, obstacles);
    if (!pose.has_value()) {
        return;
    }

    Transform& transform = registry.get<Transform>(camera);
    transform.position = pose->position;
    transform.rotation = pose->rotation;
    Camera& lens = registry.get<Camera>(camera);
    lens.target.reset();
    lens.vertical_fov_degrees = pose->vertical_fov_degrees;
}

Vec3 FollowCamera::walk(const App& app) const {
    if (m_rig == nullptr) {
        return {};
    }
    const InputActions& input = app.input();
    const Vec3 way =
        camera_rig::ground_direction(m_rig->yaw(), axis(input, "move_left", "move_right"),
                                     axis(input, "move_back", "move_forward"));
    const float length = core::length(way);
    // Two keys at once are no faster than one.
    return length > 1.0f ? way / length : way;
}

} // namespace dream::runtime
