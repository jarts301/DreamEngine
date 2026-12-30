#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <memory>
#include <span>
#include <string_view>

namespace dream::sky {

// The air over a scene (ADR 0185).
struct Air {
    // How much dust and water hangs in it: 1 is a clear day, 0 none, and 5 and more a milky one.
    float haze = 1.0f;
    // The color of the ground all around, which shows below the horizon and lights the air from
    // below. Linear, from 0 to 1.
    core::Vec3 ground{0.2f, 0.19f, 0.17f};
    // How high the scene is, in meters over the sea.
    float altitude = 0.0f;
};

// What a sky looks like through some air. Made once for the air, for any place of the sun. Every
// function may be called from several threads at once.
//
// Light is measured against the sun's: 1 is what it gives when it stands straight overhead, on a
// clear day, to a white surface that faces it.
class Sky {
public:
    virtual ~Sky() = default;

    // The light that comes from each of `directions`, without the sun's own disc. They have length
    // 1 and point away from the scene, with +Y up. `to_sun` points to the sun, with length 1, and
    // may point below the horizon. `light` is as long as `directions`.
    virtual void look(core::Vec3 to_sun, std::span<const core::Vec3> directions,
                      std::span<core::Vec3> light) const = 0;

    // The sun's own light once it is through the air: white when it stands high, redder and weaker
    // as it sinks, and none below the horizon.
    [[nodiscard]] virtual core::Vec3 sunlight(core::Vec3 to_sun) const = 0;
};

class Skies {
public:
    static constexpr std::string_view k_module_interface = "sky";

    virtual ~Skies() = default;

    // May be called from any thread, but from one at a time.
    // Fails when a setting isn't a number, or can't be, such as a haze below 0.
    [[nodiscard]] virtual core::Result<std::unique_ptr<Sky>> create(const Air& air) = 0;
};

} // namespace dream::sky
