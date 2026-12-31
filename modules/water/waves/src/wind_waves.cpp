// Waves as a steady wind raises them: a few long ones along it, and shorter, lower ones that spread
// out to its sides, none a round share of another, so that they never seem to repeat (ADR 0192).

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/water/water.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

namespace dream::modules {
namespace {

using water::Wave;
using water::Weather;

struct Share {
    // Of the longest wave's length.
    float length;
    // Turned from the wind, in radians.
    float turn;
    float phase;
};
constexpr std::array<Share, water::k_most_waves> k_shares{{{1.0f, 0.13f, 0.0f},
                                                           {0.734f, -0.38f, 1.9f},
                                                           {0.547f, 0.52f, 4.1f},
                                                           {0.413f, -0.17f, 2.7f},
                                                           {0.309f, 0.81f, 5.6f},
                                                           {0.227f, -0.72f, 0.8f},
                                                           {0.171f, 0.31f, 3.4f},
                                                           {0.128f, -1.05f, 5.0f}}};
// Steeper than this, water breaks, and a wave this simple would look like a saw.
constexpr float k_steepest = 0.35f;

class WindWaves final : public water::Waves {
public:
    core::Result<std::vector<Wave>> raise(const Weather& weather) override {
        if (!std::isfinite(weather.height) || weather.height < 0.0f ||
            !std::isfinite(weather.longest) || weather.longest <= 0.0f ||
            !std::isfinite(weather.way.x) || !std::isfinite(weather.way.y)) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                "Waves need a height of 0 or more, a length above 0 and a way to go"};
        }
        if (weather.height == 0.0f) {
            return std::vector<Wave>{};
        }
        const float around = weather.way.x == 0.0f && weather.way.y == 0.0f
                                 ? 0.0f
                                 : std::atan2(weather.way.y, weather.way.x);
        // As high as they are long, but for the shortest, which wind raises less.
        const auto weight = [](const Share& share) {
            return share.length * std::sqrt(share.length);
        };
        float sum = 0.0f;
        for (const Share& share : k_shares) {
            sum += weight(share);
        }
        std::vector<Wave> waves;
        waves.reserve(k_shares.size());
        for (const Share& share : k_shares) {
            const float length = weather.longest * share.length;
            const float turned = around + share.turn;
            waves.push_back({.way = {std::cos(turned), std::sin(turned)},
                             .length = length,
                             .height = std::min(weather.height * 0.5f * weight(share) / sum,
                                                k_steepest * length / water::k_full_turn),
                             .phase = share.phase});
        }
        return waves;
    }
};

core::Result<std::unique_ptr<water::Waves>> create(const core::Config& /*config*/) {
    return std::unique_ptr<water::Waves>{std::make_unique<WindWaves>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_water_waves(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<water::Waves>{.name = "waves", .create = &create});
}

} // namespace dream::modules
