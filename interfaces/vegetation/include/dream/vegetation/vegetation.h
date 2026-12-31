#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace dream::vegetation {

// Works out where thousands of plants, stones and the like stand on the ground (ADR 0191), from a
// few numbers, so that nobody places each by hand and no file holds them. The same numbers give the
// same plants on every machine.

// What they stand on.
class Ground {
public:
    struct Spot {
        float height = 0.0f;
        // Of length 1.
        core::Vec3 normal{0.0f, 1.0f, 0.0f};
    };

    virtual ~Ground() = default;

    // The highest ground over or under a place, or none.
    [[nodiscard]] virtual std::optional<Spot> at(float x, float z) const = 0;
};

struct Planting {
    // The middle of the area, how far it goes each way in meters, and how far it is turned around
    // +Y, in radians.
    core::Vec3 middle;
    core::Vec2 half_size{10.0f, 10.0f};
    float turn = 0.0f;
    // From one plant to the next, on average, in meters.
    float spacing = 1.0f;
    float smallest = 0.8f;
    float largest = 1.2f;
    // How far over the ground each stands, for one of its size 1.
    float lift = 0.0f;
    // From 0, upright, to 1, square to the ground.
    float tilt = 0.0f;
    // None grows where the ground is steeper, in radians, lower or higher.
    float steepest = 0.7f;
    float lowest = -1.0e9f;
    float highest = 1.0e9f;
    // How much of the area is left bare, from 0 to 1, in patches about this many meters wide.
    float bare = 0.0f;
    float patch_size = 6.0f;
    // How much darker the darkest is, from 0 to 1.
    float shade = 0.2f;
    std::uint32_t seed = 1;
    // None grows inside of these, seen from above.
    std::span<const core::Aabb> keep_off;
};

struct Plant {
    core::Vec3 position;
    float scale = 1.0f;
    // Its w is never negative.
    core::Quat turn;
    // Multiplies its color.
    float shade = 1.0f;
};

// Plants beside each other, which a renderer can leave out together.
struct Cell {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    // Around their positions, without their size.
    core::Aabb around;
    float smallest = 1.0f;
    float largest = 1.0f;
};

struct Grown {
    std::vector<Plant> plants;
    std::vector<Cell> cells;
};

class Vegetation {
public:
    static constexpr std::string_view k_module_interface = "vegetation";

    virtual ~Vegetation() = default;

    // Fails for numbers that can't be, such as no spacing, or more plants than any game draws.
    [[nodiscard]] virtual core::Result<Grown> grow(const Planting& planting,
                                                   const Ground& ground) = 0;
};

} // namespace dream::vegetation
