#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace dream::modules::timeline {

// How a value goes from one of its moments to the next.
enum class Ease : std::uint8_t {
    // Without a jerk, at rest at both ends, and never past the values it is given.
    Smooth,
    Linear,
    // Stays until the next, and is there at once.
    Step,
};

// Numbers that change over time, `width` of them at each moment.
struct Track {
    std::size_t width = 1;
    std::vector<float> values;

    [[nodiscard]] bool empty() const noexcept {
        return values.empty();
    }
};

// Up to 3 of them. Before the first of `times` it is the first value, and after the last the last.
[[nodiscard]] std::array<float, 3> sample(const Track& track, std::span<const float> times,
                                          Ease ease, float at);

} // namespace dream::modules::timeline
