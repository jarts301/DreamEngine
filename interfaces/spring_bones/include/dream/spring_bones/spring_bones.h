#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace dream::spring_bones {

// Joints one below the other that swing after what they hang from, such as a ponytail or a strip of
// a coat. Lengths are the model's.
struct Chain {
    // From the one that it hangs by down to its tip.
    std::span<const std::int32_t> joints;
    // Where the last one's bone ends, in that joint's space.
    core::Vec3 end;
    // How many times a second it swings, if nothing slows it: more is stiffer.
    float swings = 2.0f;
    // How soon it comes to rest: 0 swings on and on, and 1 or more doesn't swing past.
    float damping = 0.4f;
    // How much of Step::gravity and Step::wind it feels.
    float gravity = 1.0f;
    float wind = 1.0f;
    // How far its middle stays out of a Ball.
    float radius = 0.0f;
};

// What chains stay out of, such as a head or a leg: a ball, or a line of them from one place to
// another, both in the joint's space.
struct Ball {
    std::int32_t joint = -1;
    core::Vec3 from;
    core::Vec3 to;
    float radius = 0.1f;
};

struct SpringsDesc {
    // Each joint's parent, or -1.
    std::span<const std::int32_t> parents;
    // Each joint in the model's space, as the model was made. A chain that is nearer to a ball here
    // may always come as near.
    std::span<const core::Mat4> rest;
    // A chain that hangs from another comes after it.
    std::span<const Chain> chains;
    std::span<const Ball> balls;
};

struct Step {
    // From the model's space.
    core::Mat4 to_world;
    // In the world, in meters per second each second. Chains were made with gravity in mind, so
    // they only feel how it differs from that, such as when their wearer lies down.
    core::Vec3 gravity{0.0f, -9.81f, 0.0f};
    // How hard the wind blows, in the same unit.
    core::Vec3 wind;
    float seconds = 0.0f;
};

// The chains of one body.
class Springs {
public:
    virtual ~Springs() = default;

    // Moves on, and turns the chains' joints, and all that hangs from them, from where the clips
    // put them to where they swing. `joints` are in the model's space.
    virtual void move(const Step& step, std::span<core::Mat4> joints) = 0;
    // They hang still, as the clips have them, at the next move.
    virtual void settle() = 0;
};

// Has hair and cloth swing (ADR 0199).
class SpringBones {
public:
    static constexpr std::string_view k_module_interface = "spring_bones";

    virtual ~SpringBones() = default;

    // Fails for joints that aren't there. Copies what it needs of `desc`.
    [[nodiscard]] virtual core::Result<std::unique_ptr<Springs>>
    create(const SpringsDesc& desc) = 0;
};

} // namespace dream::spring_bones
