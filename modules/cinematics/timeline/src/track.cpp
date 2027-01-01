#include "track.h"

#include <algorithm>
#include <cmath>

namespace dream::modules::timeline {
namespace {

// How fast a value changes at a moment between two others, for a curve that goes past neither
// (Fritsch and Carlson's).
float slope(float before, float here, float after, float seconds_before, float seconds_after) {
    const float first = (here - before) / seconds_before;
    const float second = (after - here) / seconds_after;
    if (first * second <= 0.0f) {
        return 0.0f;
    }
    const float one = 2.0f * seconds_after + seconds_before;
    const float other = seconds_after + 2.0f * seconds_before;
    return (one + other) / (one / first + other / second);
}

} // namespace

std::array<float, 3> sample(const Track& track, std::span<const float> times, Ease ease, float at) {
    std::array<float, 3> result{};
    const auto value = [&](std::size_t moment, std::size_t part) {
        return track.values[moment * track.width + part];
    };
    // The first moment that is still to come.
    const auto next = static_cast<std::size_t>(std::ranges::upper_bound(times, at) - times.begin());
    if (next == 0 || next == times.size() || ease == Ease::Step) {
        const std::size_t moment = next == 0 ? 0 : next - 1;
        for (std::size_t part = 0; part < track.width; ++part) {
            result[part] = value(moment, part);
        }
        return result;
    }

    const std::size_t last = next - 1;
    const float seconds = times[next] - times[last];
    const float t = (at - times[last]) / seconds;
    for (std::size_t part = 0; part < track.width; ++part) {
        const float from = value(last, part);
        const float to = value(next, part);
        if (ease == Ease::Linear) {
            result[part] = std::lerp(from, to, t);
            continue;
        }
        const float leaves = last == 0 ? 0.0f
                                       : slope(value(last - 1, part), from, to,
                                               times[last] - times[last - 1], seconds);
        const float arrives =
            next + 1 == times.size()
                ? 0.0f
                : slope(from, to, value(next + 1, part), seconds, times[next + 1] - times[next]);
        // A cubic Hermite curve.
        const float t2 = t * t;
        const float t3 = t2 * t;
        const float curve = (2.0f * t3 - 3.0f * t2 + 1.0f) * from +
                            (t3 - 2.0f * t2 + t) * seconds * leaves + (3.0f * t2 - 2.0f * t3) * to +
                            (t3 - t2) * seconds * arrives;
        // Not past them by a rounding either.
        result[part] = std::clamp(curve, std::min(from, to), std::max(from, to));
    }
    return result;
}

} // namespace dream::modules::timeline
