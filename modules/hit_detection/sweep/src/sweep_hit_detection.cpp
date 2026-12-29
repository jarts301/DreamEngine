// Moves each weapon and body part along the way they went since the last frame, and finds the first
// moment they touch, so a fast swing doesn't pass through anyone between two frames (ADR 0162).

#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/module_registry.h"
#include "dream/hit_detection/hit_detection.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>

namespace dream::modules {
namespace {

using namespace hit_detection;
using core::Vec3;

// Nearer than this counts as touching, in meters.
constexpr float k_touch = 0.001f;
constexpr int k_most_steps = 256;

Vec3 middle_of(const Capsule& capsule) {
    return (capsule.a + capsule.b) * 0.5f;
}

// A capsule on its way from one place to another. One that turned goes around the point it turned
// about, such as the shoulder behind a sword, so its end goes along an arc as the sword's does, and
// not straight across.
class Path {
public:
    explicit Path(const Moving& moving) : m_moving(moving) {
        const Vec3 before = moving.before.b - moving.before.a;
        const Vec3 now = moving.now.b - moving.now.a;
        m_length_before = core::length(before);
        m_length_now = core::length(now);
        if (!(m_length_before > 0.0f) || !(m_length_now > 0.0f)) {
            return;
        }
        m_direction = before / m_length_before;
        const Vec3 to = now / m_length_now;
        const Vec3 axis = core::cross(m_direction, to);
        const float sine = core::length(axis);
        const float angle = std::atan2(sine, core::dot(m_direction, to));
        // Hardly turned, or right around, which could be either way, it goes straight.
        if (angle < 1e-3f || sine < 1e-4f) {
            return;
        }
        m_turns = true;
        m_angle = angle;
        m_axis = axis / sine;
        // The one point in the plane it turns in that puts its middle where it is now.
        const Vec3 moved = middle_of(moving.now) - middle_of(moving.before);
        m_along = core::dot(moved, m_axis);
        const Vec3 flat = moved - m_axis * m_along;
        const Vec3 to_pivot =
            flat * 0.5f + core::cross(m_axis, flat) * (0.5f / std::tan(0.5f * angle));
        m_pivot = middle_of(moving.before) + to_pivot;
    }

    [[nodiscard]] Capsule at(float t) const {
        const float radius = std::lerp(m_moving.before.radius, m_moving.now.radius, t);
        if (!m_turns) {
            return Capsule{core::lerp(m_moving.before.a, m_moving.now.a, t),
                           core::lerp(m_moving.before.b, m_moving.now.b, t), radius};
        }
        const core::Quat turn = core::quat_from_axis_angle(m_axis, m_angle * t);
        const Vec3 middle = m_pivot + core::rotate(turn, middle_of(m_moving.before) - m_pivot) +
                            m_axis * (m_along * t);
        const Vec3 half =
            core::rotate(turn, m_direction) * (0.5f * std::lerp(m_length_before, m_length_now, t));
        return Capsule{middle - half, middle + half, radius};
    }

    // No point of it goes further than this in all, its growing included.
    [[nodiscard]] float reach() const {
        const float grows = std::abs(m_moving.now.radius - m_moving.before.radius);
        if (!m_turns) {
            return grows + std::max(core::length(m_moving.now.a - m_moving.before.a),
                                    core::length(m_moving.now.b - m_moving.before.b));
        }
        const float furthest = core::length(middle_of(m_moving.before) - m_pivot) +
                               0.5f * std::max(m_length_before, m_length_now);
        return grows + m_angle * furthest + std::abs(m_along) +
               0.5f * std::abs(m_length_now - m_length_before);
    }

private:
    const Moving& m_moving;
    Vec3 m_direction;
    Vec3 m_axis;
    Vec3 m_pivot;
    float m_length_before = 0.0f;
    float m_length_now = 0.0f;
    float m_angle = 0.0f;
    float m_along = 0.0f;
    bool m_turns = false;
};

struct Nearest {
    Vec3 on_first;
    Vec3 on_second;
};

// The points of two lines, each from `a` to `b`, that are nearest each other.
Nearest nearest(const Capsule& first, const Capsule& second) {
    const Vec3 u = first.b - first.a;
    const Vec3 v = second.b - second.a;
    const Vec3 w = first.a - second.a;
    const float uu = core::dot(u, u);
    const float vv = core::dot(v, v);
    const float uv = core::dot(u, v);
    const float uw = core::dot(u, w);
    const float vw = core::dot(v, w);
    float s = 0.0f;
    float t = 0.0f;
    constexpr float k_point = 1e-10f;
    if (uu > k_point) {
        const float across = uu * vv - uv * uv;
        // Side by side, any point of the overlap is as near.
        s = across > 1e-6f * uu * vv ? std::clamp((uv * vw - vv * uw) / across, 0.0f, 1.0f) : 0.0f;
    }
    if (vv > k_point) {
        t = std::clamp((uv * s + vw) / vv, 0.0f, 1.0f);
    }
    if (uu > k_point) {
        s = std::clamp((uv * t - uw) / uu, 0.0f, 1.0f);
    }
    return Nearest{first.a + u * s, second.a + v * t};
}

std::optional<Hit> meet(const Path& strike, const Path& target) {
    // Going on by the gap over the speed never passes the moment they touch.
    const float speed = strike.reach() + target.reach();
    float when = 0.0f;
    for (int i = 0; i <= k_most_steps; ++i) {
        const Capsule weapon = strike.at(when);
        const Capsule part = target.at(when);
        const Nearest points = nearest(weapon, part);
        const Vec3 way = points.on_first - points.on_second;
        const float distance = core::length(way);
        const float gap = distance - weapon.radius - part.radius;
        if (gap <= k_touch) {
            // Crossing each other's middles there is no way out to tell, so up.
            const Vec3 normal = distance > 1e-5f ? way / distance : Vec3{0.0f, 1.0f, 0.0f};
            return Hit{
                .when = when, .point = points.on_second + normal * part.radius, .normal = normal};
        }
        if (when >= 1.0f || gap > speed * (1.0f - when)) {
            return std::nullopt;
        }
        // Sliding along close by, the gap alone would take forever. The least step still can't jump
        // over anything thicker than a 256th of the way.
        when = std::min(when + std::max(gap / speed, 1.0f / k_most_steps), 1.0f);
    }
    return std::nullopt;
}

class SweepHitDetection final : public HitDetection {
public:
    void find(std::span<const Strike> strikes, std::span<const Target> targets,
              std::vector<Hit>& hits) override {
        hits.clear();
        for (std::uint32_t s = 0; s < strikes.size(); ++s) {
            const Path strike(strikes[s].shape);
            for (std::uint32_t t = 0; t < targets.size(); ++t) {
                if (targets[t].owner == strikes[s].owner ||
                    (targets[t].groups & strikes[s].groups) == 0) {
                    continue;
                }
                if (std::optional<Hit> hit = meet(strike, Path(targets[t].shape))) {
                    hit->strike = s;
                    hit->target = t;
                    hits.push_back(*hit);
                }
            }
        }
        std::ranges::stable_sort(hits, {}, &Hit::when);
    }
};

core::Result<std::unique_ptr<HitDetection>> create(const core::Config& /*config*/) {
    return std::unique_ptr<HitDetection>{std::make_unique<SweepHitDetection>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_hit_detection_sweep(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<HitDetection>{.name = "sweep", .create = &create});
}

} // namespace dream::modules
