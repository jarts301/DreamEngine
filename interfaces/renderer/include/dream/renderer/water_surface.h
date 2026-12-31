#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"

#include <array>
#include <cstddef>

namespace dream::renderer {

inline constexpr std::size_t k_most_water_waves = 8;

// A level stretch of water with waves on it (ADR 0192).
struct WaterSurface {
    // From its own space, where it lies around the origin at y = 0, to the world: a place and a
    // turn around +Y.
    core::Mat4 to_world;
    // How far it goes from the middle, in meters along its X and Z, or as an ellipse.
    core::Vec2 half_size{10.0f, 10.0f};
    bool round = false;
    // The light it gives back where it is deep, of white light, linear.
    core::Vec3 color{0.02f, 0.1f, 0.11f};
    // How many meters through it 37% of the light passes.
    float clarity = 4.0f;
    float roughness = 0.05f;
    float refraction = 1.0f;
    // How deep it is where the foam at its edges ends, in meters.
    float foam = 0.3f;
    // Each wave's turn at a place in the world is x * world.x + y * world.z + z, and w is how high
    // its crests are, in meters. Those with a w of 0 are left out.
    std::array<core::Vec4, k_most_water_waves> waves{};
    // How steep the small ripples on them are, 0 for none, and how far two layers of them have
    // drifted, in meters along X and Z. They repeat every 512 meters.
    float ripples = 0.0f;
    std::array<core::Vec2, 2> drift{};
};

} // namespace dream::renderer
