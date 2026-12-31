#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cmath>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace dream::water {

// The waves on a lake, a pond or a sea (ADR 0193). They are few and plain enough that the renderer
// draws them and the game asks for the same ones, such as to know how high a boat floats.

// One long, straight wave.
struct Wave {
    // Where it goes, along X and Z, with length 1.
    core::Vec2 way{1.0f, 0.0f};
    // From one crest to the next, in meters.
    float length = 5.0f;
    // Of its crests over still water, in meters.
    float height = 0.05f;
    // Where in its turn it is at the world's middle at time 0, in radians.
    float phase = 0.0f;
};

// The most waves a water has.
inline constexpr std::size_t k_most_waves = 8;

struct Weather {
    // Where the waves mostly go, along X and Z, of any length.
    core::Vec2 way{1.0f, 0.0f};
    // From the lowest trough to the highest crest, in meters, when all waves meet.
    float height = 0.2f;
    // The longest wave's length, in meters.
    float longest = 8.0f;
};

class Waves {
public:
    static constexpr std::string_view k_module_interface = "water";

    virtual ~Waves() = default;

    // At most k_most_waves, longest first. A little change in the weather changes them a little, so
    // that it can blow up over some time. Fails for weather that can't be.
    [[nodiscard]] virtual core::Result<std::vector<Wave>> raise(const Weather& weather) = 0;
};

inline constexpr float k_full_turn = 6.28318530718f;

// How far a wave turns in a second, in radians: longer ones go faster, as in deep water.
[[nodiscard]] inline float turn_rate(float length) noexcept {
    return std::sqrt(9.81f * k_full_turn / length);
}

// Where a wave is in its turn at the world's middle, from 0 to a full turn.
[[nodiscard]] inline float phase_at(const Wave& wave, double seconds) noexcept {
    constexpr double k_turn = 6.283185307179586;
    const double phase =
        std::fmod(wave.phase - seconds * static_cast<double>(turn_rate(wave.length)), k_turn);
    return static_cast<float>(phase < 0.0 ? phase + k_turn : phase);
}

struct Spot {
    // Over still water, in meters.
    float height = 0.0f;
    // Of length 1.
    core::Vec3 normal{0.0f, 1.0f, 0.0f};
};

// What the waves make of a place, as the renderer draws it: crests are sharper than troughs.
[[nodiscard]] inline Spot spot_at(std::span<const Wave> waves, float x, float z,
                                  double seconds) noexcept {
    Spot spot;
    float slope_x = 0.0f;
    float slope_z = 0.0f;
    for (const Wave& wave : waves) {
        const float steps = k_full_turn / wave.length;
        const float angle = (wave.way.x * x + wave.way.y * z) * steps + phase_at(wave, seconds);
        const float steep = steps * wave.height;
        spot.height += wave.height * (std::cos(angle) + 0.5f * steep * std::cos(2.0f * angle));
        const float slope = -steep * (std::sin(angle) + steep * std::sin(2.0f * angle));
        slope_x += slope * wave.way.x;
        slope_z += slope * wave.way.y;
    }
    spot.normal = core::normalized(core::Vec3{-slope_x, 1.0f, -slope_z});
    return spot;
}

} // namespace dream::water
