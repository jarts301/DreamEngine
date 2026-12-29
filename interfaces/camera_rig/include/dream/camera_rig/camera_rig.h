#pragma once

#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace dream::camera_rig {

// Moves a camera behind the character that the player controls (ADR 0160).

enum class View : std::uint8_t {
    // Close behind and to one side, looking where the character aims.
    OverShoulder,
    // Further back with the character in the middle, turning freely around it.
    Orbit,
};

// What the camera follows and how the player turns it, each frame.
struct RigInput {
    // Where the character's feet are.
    core::Vec3 subject;

    // How far the player turned it this frame, in radians: to the right, and up.
    core::Vec2 turn;

    // Closer, for aiming. Only OverShoulder does.
    bool aiming = false;

    // A place to keep in view, such as an enemy's chest. The camera turns to it by itself, and the
    // player's turning does nothing.
    std::optional<core::Vec3> lock_on;

    float seconds = 0.0f;
};

struct CameraPose {
    core::Vec3 position;
    // The camera looks along -Z.
    core::Quat rotation;
    float vertical_fov_degrees = 60.0f;
};

// The level, for a camera that mustn't go through its walls.
class Obstacles {
public:
    virtual ~Obstacles() = default;

    // How far a ball of `radius` can go from `from` along `direction`, a unit vector, up to
    // `distance`.
    [[nodiscard]] virtual float clear_distance(core::Vec3 from, core::Vec3 direction,
                                               float distance, float radius) const = 0;
};

// One camera. Angles are in radians: a yaw of 0 looks along -Z and grows to the left, as rotations
// around Y do, and a pitch of 0 looks level and grows upward.
class CameraRig {
public:
    static constexpr std::string_view k_module_interface = "camera_rig";

    virtual ~CameraRig() = default;

    // Changes the view over a moment, or at once, such as while the screen is black.
    virtual void set_view(View view, bool at_once = false) = 0;
    [[nodiscard]] virtual View view() const = 0;

    // Turns the camera at once, such as to face the way a door led.
    virtual void set_direction(float yaw, float pitch) = 0;
    [[nodiscard]] virtual float yaw() const = 0;
    [[nodiscard]] virtual float pitch() const = 0;

    // Goes straight to the subject at the next update, rather than gliding there, such as after it
    // was moved to another place.
    virtual void reset() = 0;

    // Where the camera is now. Nothing leaves the scene's camera alone, as `null` does.
    [[nodiscard]] virtual std::optional<CameraPose> update(const RigInput& input,
                                                           const Obstacles& obstacles) = 0;
};

// The rotation that looks along `yaw` and `pitch`, as CameraRig measures them.
[[nodiscard]] inline core::Quat look_rotation(float yaw, float pitch) noexcept {
    return core::quat_from_axis_angle(core::Vec3{0.0f, 1.0f, 0.0f}, yaw) *
           core::quat_from_axis_angle(core::Vec3{1.0f, 0.0f, 0.0f}, pitch);
}

// The way over the ground for a stick pushed `right` and `forward`, seen from a camera at `yaw`. As
// long as the push.
[[nodiscard]] inline core::Vec3 ground_direction(float yaw, float right, float forward) noexcept {
    const float sine = std::sin(yaw);
    const float cosine = std::cos(yaw);
    return core::Vec3{right * cosine - forward * sine, 0.0f, -right * sine - forward * cosine};
}

} // namespace dream::camera_rig
