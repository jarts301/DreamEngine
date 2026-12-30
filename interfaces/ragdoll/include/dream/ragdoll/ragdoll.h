#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/physics3d/physics3d.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace dream::ragdoll {

// A part of a body that is stiff, such as an upper arm: a capsule from its joint to its end, held
// by the bone over it in the skeleton.
struct Bone {
    std::int32_t joint = -1;
    // Where it ends, in the model's space at rest. The joint's own place makes a ball.
    core::Vec3 end;
    float radius = 0.1f;
    float mass = 1.0f;

    // How far it bends from how it is at rest, in degrees: with a hinge, only around that axis of
    // the model's space, from least to most, by the right-hand rule, such as a knee. Without one,
    // up to `swing` in every direction, and `twist` either way around its length.
    std::optional<core::Vec3> hinge;
    float least = 0.0f;
    float most = 0.0f;
    float swing = 30.0f;
    float twist = 20.0f;
};

struct RagdollDesc {
    // Each joint's parent, or -1, in any order, and where each is at rest, in the model's space.
    std::span<const std::int32_t> parents;
    std::span<const core::Mat4> rest;
    std::span<const Bone> bones;
    float friction = 0.7f;
    // How hard its joints are to move, in newton-meters for each kilogram they hold.
    float stiffness = 0.05f;
    // Its parts overlap where they meet, so they must be in a layer that they don't collide with.
    std::uint32_t layers = 1u << 31;
    std::uint32_t collides_with = physics3d::k_all_layers & ~(1u << 31);
    std::uint64_t user_data = 0;
};

// Each joint in the world as it falls, and `seconds` before, for how fast it moves. Without
// `before`, it falls from rest.
struct Start {
    std::span<const core::Mat4> now;
    std::span<const core::Mat4> before;
    float seconds = 0.0f;
};

// A body that fell, in a physics world, until it is destroyed.
class Ragdoll {
public:
    virtual ~Ragdoll() = default;

    // After each step of the physics.
    virtual void stepped(float seconds) = 0;

    // Puts each bone's joint, and those under it, where they are in the world, `alpha` of the way
    // from the last step but one to the last. The others, over the first bone, are left alone.
    virtual void pose(float alpha, std::span<core::Mat4> joints) const = 0;

    // Pushes the part nearest to a point, in newton-seconds.
    virtual void push(core::Vec3 point, core::Vec3 impulse) = 0;

    // Whether it has lain still for a while.
    [[nodiscard]] virtual bool resting() const = 0;

    [[nodiscard]] virtual std::span<const physics3d::BodyHandle> bodies() const = 0;
};

// Makes bodies go limp (ADR 0184).
class Ragdolls {
public:
    static constexpr std::string_view k_module_interface = "ragdoll";

    virtual ~Ragdolls() = default;

    // The world must outlive what this makes.
    [[nodiscard]] virtual core::Result<std::unique_ptr<Ragdoll>>
    create(physics3d::PhysicsWorld& world, const RagdollDesc& desc, const Start& start) = 0;
};

} // namespace dream::ragdoll
