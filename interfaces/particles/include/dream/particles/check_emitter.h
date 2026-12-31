#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/particles/particles.h"

#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

namespace dream::particles {

// More than this many in one emitter is almost always a mistake, and would fill the renderer's
// per-frame memory on its own.
inline constexpr std::uint32_t k_max_particles_per_emitter = 65536;

// The most points one particle's trail keeps.
inline constexpr std::uint32_t k_max_trail_points = 32;

namespace detail {

// Keys at times from 0 to 1, in order, at most k_max_curve_keys of them, whose values `value_ok`
// accepts.
template <typename CurveType, typename Check>
bool curve_ok(const CurveType& curve, Check value_ok) {
    if (curve.count > k_max_curve_keys) {
        return false;
    }
    float last = 0.0f;
    for (std::uint32_t index = 0; index < curve.count; ++index) {
        const auto& key = curve.keys[index];
        if (!std::isfinite(key.time) || key.time < last || key.time > 1.0f ||
            !value_ok(key.value)) {
            return false;
        }
        last = key.time;
    }
    return true;
}

inline bool curve_ok(const Curve& curve) {
    return curve_ok(curve, [](float value) { return std::isfinite(value) && value >= 0.0f; });
}

inline bool curve_ok(const ColorCurve& curve) {
    return curve_ok(curve, [](const core::Vec3& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
               value.x >= 0.0f && value.y >= 0.0f && value.z >= 0.0f;
    });
}

} // namespace detail

// Whether an emitter can be made from these settings, or an error saying which can't be. Every
// module takes and refuses the same ones, so a game can change between them.
[[nodiscard]] inline core::Result<void> check_emitter(const EmitterDesc& desc) {
    const auto invalid = [](std::string message) {
        return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
    };
    const auto range_ok = [](Range range) {
        return std::isfinite(range.min) && std::isfinite(range.max) && range.min <= range.max;
    };
    if (!std::isfinite(desc.rate) || desc.rate < 0.0f) {
        return invalid("A particle emitter's rate must be 0 or more");
    }
    if (!std::isfinite(desc.duration) || desc.duration < 0.0f) {
        return invalid("A particle emitter's duration must be 0 or more");
    }
    if (desc.max_particles == 0 || desc.max_particles > k_max_particles_per_emitter) {
        return invalid(std::format("A particle emitter's max_particles must be from 1 to {}",
                                   k_max_particles_per_emitter));
    }
    if (!range_ok(desc.lifetime) || desc.lifetime.min <= 0.0f) {
        return invalid("A particle emitter's lifetime must be above 0, with its smallest first");
    }
    for (const Range range : {desc.speed, desc.size, desc.rotation, desc.spin}) {
        if (!range_ok(range)) {
            return invalid("A particle emitter's ranges must have their smallest value first");
        }
    }
    if (desc.size.min < 0.0f || !std::isfinite(desc.end_size) || desc.end_size < 0.0f) {
        return invalid("A particle emitter's sizes must be 0 or more");
    }
    if (!std::isfinite(desc.cone_angle) || desc.cone_angle < 0.0f || desc.cone_angle > core::k_pi) {
        return invalid("A particle emitter's cone angle must be from 0 to pi radians");
    }
    if (!std::isfinite(desc.drag) || desc.drag < 0.0f) {
        return invalid("A particle emitter's drag must be 0 or more");
    }
    for (const float extent : {desc.extents.x, desc.extents.y, desc.extents.z}) {
        if (!std::isfinite(extent) || extent < 0.0f) {
            return invalid("A particle emitter's extents must be 0 or more");
        }
    }
    const std::uint64_t grid = std::uint64_t{desc.frame_columns} * desc.frame_rows;
    if (desc.frame_columns == 0 || desc.frame_rows == 0 || grid > 4096 || desc.frame_count > grid) {
        return invalid("A particle emitter's flipbook has 1 to 4096 frames in its grid, and uses "
                       "no more than it has");
    }
    if (!std::isfinite(desc.trail_seconds) || desc.trail_seconds < 0.0f ||
        !std::isfinite(desc.trail_width) || desc.trail_width < 0.0f || desc.trail_points < 2 ||
        desc.trail_points > k_max_trail_points) {
        return invalid(std::format("A particle emitter's trail lasts 0 seconds or more, with 2 to "
                                   "{} points, and a width of 0 or more",
                                   k_max_trail_points));
    }
    if (!std::isfinite(desc.frame_rate) || desc.frame_rate < 0.0f) {
        return invalid("A particle emitter's frame_rate must be 0 or more");
    }
    if (!detail::curve_ok(desc.color_over_life) || !detail::curve_ok(desc.alpha_over_life) ||
        !detail::curve_ok(desc.size_over_life) || !detail::curve_ok(desc.speed_over_life)) {
        return invalid(std::format("A particle emitter's curves have at most {} keys, at times "
                                   "from 0 to 1 in order, with values of 0 or more",
                                   k_max_curve_keys));
    }
    return {};
}

} // namespace dream::particles
