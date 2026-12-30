#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace dream::inverse_kinematics {

// Everything is in the model's space. A joint is an index into the skeleton's lists.

// Two bones in a row and what is at their end, such as a thigh, a shin and a foot. Joints may lie
// between them, and go along.
struct Limb {
    std::int32_t upper = -1;
    std::int32_t middle = -1;
    std::int32_t end = -1;
};

struct ReachGoal {
    Limb limb;
    // Where the end goes, or as near as the limb is long.
    core::Vec3 target;
    // Turns the end from how the pose has it, such as a foot onto a slope.
    core::Quat turn;
    // Which way the middle bends out if the limb is straight, such as forward for a knee. A bent
    // one keeps the way it bends.
    core::Vec3 bend{0.0f, 0.0f, 1.0f};
    // 0 leaves the pose, and 1 goes all the way.
    float weight = 1.0f;
};

// A joint that turns to aim, and how much of the way it takes.
struct AimJoint {
    std::int32_t joint = -1;
    float share = 1.0f;
};

struct AimGoal {
    // From the lowest up, such as a chest, a neck and a head. Shares that add up to 1 bring the
    // last one all the way.
    std::span<const AimJoint> joints;
    // Which way the pose faces, and which way it should.
    core::Vec3 from{0.0f, 0.0f, 1.0f};
    core::Vec3 to{0.0f, 0.0f, 1.0f};
    // It turns around this and looks up and down across it, so that it doesn't lean aside.
    core::Vec3 up{0.0f, 1.0f, 0.0f};
    float weight = 1.0f;
};

// Bends a pose so that it fits where it is, such as feet on stairs and a head that looks at
// something (ADR 0183). Keeps nothing between calls. `parents` has each joint's parent, or -1, in
// any order, and `pose` each joint in the model's space: what hangs on a joint that moves goes
// along. A goal with a joint that isn't there does nothing.
class InverseKinematics {
public:
    static constexpr std::string_view k_module_interface = "inverse_kinematics";

    virtual ~InverseKinematics() = default;

    virtual void reach(std::span<const std::int32_t> parents, const ReachGoal& goal,
                       std::span<core::Mat4> pose) const = 0;

    virtual void aim(std::span<const std::int32_t> parents, const AimGoal& goal,
                     std::span<core::Mat4> pose) const = 0;
};

} // namespace dream::inverse_kinematics
