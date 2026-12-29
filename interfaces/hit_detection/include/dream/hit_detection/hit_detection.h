#pragma once

#include "dream/core/math/vector.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace dream::hit_detection {

// Finds which parts of which characters a weapon touches as it swings (ADR 0162). It knows shapes
// and how they moved since the last frame, and nothing of physics, entities or damage.

// The points within `radius` of the line from `a` to `b`, which may be the same point, for a ball.
struct Capsule {
    core::Vec3 a;
    core::Vec3 b;
    float radius = 0.1f;
};

// A shape, last frame and now. Between them it moves and turns evenly.
struct Moving {
    Capsule before;
    Capsule now;
};

struct Strike {
    Moving shape;
    // Whoever holds it, whose own parts it doesn't hit.
    std::uint64_t owner = 0;
    // The groups of targets it hits, a bit each.
    std::uint32_t groups = 0xffffffffu;
};

struct Target {
    Moving shape;
    // The character it is a part of.
    std::uint64_t owner = 0;
    std::uint32_t groups = 1;
};

struct Hit {
    // Into the lists given.
    std::uint32_t strike = 0;
    std::uint32_t target = 0;
    // When they first touch, from 0, last frame, to 1, now.
    float when = 0.0f;
    // Where on the target's surface, and the direction out of it.
    core::Vec3 point;
    core::Vec3 normal;
};

class HitDetection {
public:
    static constexpr std::string_view k_module_interface = "hit_detection";

    virtual ~HitDetection() = default;

    // Replaces `hits` with one for each strike and target that touch between last frame and now,
    // the earliest first.
    virtual void find(std::span<const Strike> strikes, std::span<const Target> targets,
                      std::vector<Hit>& hits) = 0;
};

} // namespace dream::hit_detection
