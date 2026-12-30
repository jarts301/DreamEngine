#include "dream/core/config.h"
#include "dream/core/math/vector.h"
#include "dream/core/module_registry.h"
#include "dream/core/profile.h"
#include "dream/core/result.h"
#include "dream/sky/sky.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <vector>

// The sky from how sunlight scatters in the air (ADR 0185): Rayleigh's scattering by the air
// itself, which makes it blue, Mie's by haze, which whitens it around the sun, and ozone, which
// keeps it blue at dusk. The first scattering is added up along each line of sight, and all later
// ones are taken as alike from every side, after Hillaire, "A Scalable and Production Ready Sky and
// Atmosphere Rendering Technique" (2020). Lengths are in kilometers.

namespace dream::modules {
namespace {

using core::Vec3;

constexpr float k_pi = 3.14159265358979f;
constexpr float k_ground = 6360.0f;
constexpr float k_top = 6460.0f;

// Per kilometer at the sea's height, for red, green and blue.
constexpr Vec3 k_air_scatters{0.005802f, 0.013558f, 0.0331f};
constexpr float k_haze_scatters = 0.003996f;
constexpr float k_haze_absorbs = 0.0044f;
constexpr Vec3 k_ozone_absorbs{0.00065f, 0.001881f, 0.000085f};
// How high up there is 37% as much.
constexpr float k_air_height = 8.0f;
constexpr float k_haze_height = 1.2f;
// How much of the light that haze scatters goes on forward.
constexpr float k_haze_forward = 0.8f;

constexpr std::size_t k_through_heights = 32;
constexpr std::size_t k_through_angles = 128;
constexpr std::size_t k_later_heights = 24;
constexpr std::size_t k_later_angles = 48;

Vec3 times(Vec3 a, Vec3 b) {
    return {a.x * b.x, a.y * b.y, a.z * b.z};
}

Vec3 over(Vec3 a, Vec3 b) {
    return {a.x / b.x, a.y / b.y, a.z / b.z};
}

Vec3 exp_of_minus(Vec3 v) {
    return {std::exp(-v.x), std::exp(-v.y), std::exp(-v.z)};
}

float smooth(float from, float to, float value) {
    const float t = std::clamp((value - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// How far from a point `radius` from the planet's middle to a sphere around it, going `rise` (the
// cosine to straight up), or below 0 when it isn't met.
float to_sphere(float radius, float rise, float sphere, bool from_inside) {
    const float middle = radius * rise;
    const float inside = middle * middle - (radius - sphere) * (radius + sphere);
    if (inside < 0.0f) {
        return -1.0f;
    }
    return from_inside ? -middle + std::sqrt(inside) : -middle - std::sqrt(inside);
}

// The cosine to straight up of the lowest line of sight that misses the ground.
float horizon(float radius) {
    const float share = k_ground / radius;
    return -std::sqrt(std::max(1.0f - share * share, 0.0f));
}

// A table over two values from 0 to 1, blended between its entries.
struct Table {
    std::size_t across = 0;
    std::size_t down = 0;
    std::vector<Vec3> entries;

    Table(std::size_t across_, std::size_t down_)
        : across(across_), down(down_), entries(across_ * down_) {}

    [[nodiscard]] Vec3 at(float x, float y) const {
        const float fx = std::clamp(x, 0.0f, 1.0f) * static_cast<float>(across - 1);
        const float fy = std::clamp(y, 0.0f, 1.0f) * static_cast<float>(down - 1);
        const std::size_t x0 = std::min(static_cast<std::size_t>(fx), across - 2);
        const std::size_t y0 = std::min(static_cast<std::size_t>(fy), down - 2);
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);
        const Vec3* const row = &entries[y0 * across + x0];
        return core::lerp(core::lerp(row[0], row[1], tx),
                          core::lerp(row[across], row[across + 1], tx), ty);
    }
};

class Atmosphere final : public sky::Sky {
public:
    explicit Atmosphere(const sky::Air& air)
        : m_haze(air.haze), m_albedo(air.ground),
          // A little over the ground, where a line of sight straight out still misses it.
          m_eye(k_ground + std::clamp(air.altitude * 0.001f, 0.002f, 60.0f)),
          m_through(k_through_angles, k_through_heights), m_later(k_later_angles, k_later_heights) {
        DREAM_PROFILE_ZONE("Work out the air");
        fill_through();
        // The sun is as bright as makes it white, and 1, straight overhead on a clear day.
        const Vec3 clear = exp_of_minus(thickness(k_ground, 1.0f, 1.0f));
        m_sun = over(Vec3{1.0f, 1.0f, 1.0f}, clear);
        fill_later();
    }

    void look(Vec3 to_sun, std::span<const Vec3> directions, std::span<Vec3> light) const override {
        const Vec3 lit = ground_light(to_sun);
        const std::size_t count = std::min(directions.size(), light.size());
        for (std::size_t index = 0; index < count; ++index) {
            light[index] = seen(directions[index], to_sun, lit);
        }
    }

    [[nodiscard]] Vec3 sunlight(Vec3 to_sun) const override {
        return times(m_sun, from_sun(m_eye, to_sun.y));
    }

private:
    struct Matter {
        Vec3 air;          // What the air itself scatters,
        float haze = 0.0f; // and what haze does.
        Vec3 stops;        // All that is lost on the way, scattered or absorbed.
    };

    [[nodiscard]] static Matter matter(float radius, float haze) {
        const float height = std::max(radius - k_ground, 0.0f);
        const float mist = haze * std::exp(-height / k_haze_height);
        // Ozone is thickest 25 km up, and gone 15 km from there.
        const float ozone = std::max(0.0f, 1.0f - std::abs(height - 25.0f) / 15.0f);
        Matter result;
        result.air = k_air_scatters * std::exp(-height / k_air_height);
        result.haze = k_haze_scatters * mist;
        const float lost = (k_haze_scatters + k_haze_absorbs) * mist;
        result.stops = result.air + k_ozone_absorbs * ozone + Vec3{lost, lost, lost};
        return result;
    }

    // How much there is in the way from a point out to space.
    [[nodiscard]] static Vec3 thickness(float radius, float rise, float haze) {
        constexpr int k_steps = 48;
        const float length = std::max(to_sphere(radius, rise, k_top, true), 0.0f);
        Vec3 sum{};
        float before = 0.0f;
        for (int step = 0; step < k_steps; ++step) {
            // Shorter steps near the start, where the air is thickest.
            const float share = static_cast<float>(step + 1) / static_cast<float>(k_steps);
            const float after = length * share * share;
            const float middle = (before + after) * 0.5f;
            const float there =
                std::sqrt(radius * radius + middle * middle + 2.0f * radius * rise * middle);
            sum = sum + matter(there, haze).stops * (after - before);
            before = after;
        }
        return sum;
    }

    // The table's rows are heights, closer together near the ground, and its columns go from the
    // horizon there to straight up, closer together near the horizon.
    void fill_through() {
        for (std::size_t y = 0; y < m_through.down; ++y) {
            const float v = static_cast<float>(y) / static_cast<float>(m_through.down - 1);
            const float radius = k_ground + v * v * (k_top - k_ground);
            const float lowest = horizon(radius);
            for (std::size_t x = 0; x < m_through.across; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(m_through.across - 1);
                const float rise = lowest + u * u * (1.0f - lowest);
                m_through.entries[y * m_through.across + x] =
                    exp_of_minus(thickness(radius, rise, m_haze));
            }
        }
    }

    // The share of the sun's light that reaches a point: none once the ground hides it, which takes
    // as long as its disc is wide.
    [[nodiscard]] Vec3 from_sun(float radius, float rise) const {
        constexpr float k_half_disc = 0.0047f;
        const float lowest = horizon(radius);
        const float shown = smooth(-k_half_disc, k_half_disc, rise - lowest);
        if (shown <= 0.0f) {
            return {};
        }
        const float u = std::sqrt(std::max(rise - lowest, 0.0f) / (1.0f - lowest));
        const float v = std::sqrt(std::max(radius - k_ground, 0.0f) / (k_top - k_ground));
        return m_through.at(u, v) * shown;
    }

    // The light that later scatterings bring to a point, from every side alike.
    [[nodiscard]] Vec3 later(float radius, float sun_rise) const {
        return m_later.at((sun_rise + 1.0f) * 0.5f,
                          std::sqrt(std::max(radius - k_ground, 0.0f) / (k_top - k_ground)));
    }

    void fill_later() {
        constexpr int k_around = 8;
        constexpr int k_up = 8;
        constexpr int k_steps = 20;
        constexpr float k_alike = 1.0f / (4.0f * k_pi);
        for (std::size_t y = 0; y < m_later.down; ++y) {
            const float v = static_cast<float>(y) / static_cast<float>(m_later.down - 1);
            const float radius =
                std::min(k_ground + v * v * (k_top - k_ground) + 0.001f, k_top - 0.001f);
            for (std::size_t x = 0; x < m_later.across; ++x) {
                const float sun_rise =
                    2.0f * static_cast<float>(x) / static_cast<float>(m_later.across - 1) - 1.0f;
                const Vec3 to_sun{std::sqrt(std::max(1.0f - sun_rise * sun_rise, 0.0f)), sun_rise,
                                  0.0f};
                // What the second scattering brings, and how much of what goes in comes out again.
                Vec3 second{};
                Vec3 again{};
                for (int up = 0; up < k_up; ++up) {
                    const float rise =
                        2.0f * (static_cast<float>(up) + 0.5f) / static_cast<float>(k_up) - 1.0f;
                    const float level = std::sqrt(1.0f - rise * rise);
                    for (int around = 0; around < k_around; ++around) {
                        const float turn = 2.0f * k_pi * (static_cast<float>(around) + 0.5f) /
                                           static_cast<float>(k_around);
                        const Vec3 way{level * std::cos(turn), rise, level * std::sin(turn)};
                        gather(radius, way, to_sun, k_steps, k_alike, second, again);
                    }
                }
                const float share = 1.0f / static_cast<float>(k_up * k_around);
                second = second * share;
                again = again * share;
                // Every later one as the one before it, added up without end.
                m_later.entries[y * m_later.across + x] =
                    over(second, Vec3{1.0f, 1.0f, 1.0f} - again);
            }
        }
    }

    // Adds what comes along one way after one scattering, or off the ground.
    void gather(float radius, Vec3 way, Vec3 to_sun, int steps, float phase, Vec3& second,
                Vec3& again) const {
        const float down = to_sphere(radius, way.y, k_ground, false);
        const bool lands = down > 0.0f;
        const float length = lands ? down : to_sphere(radius, way.y, k_top, true);
        const float step = length / static_cast<float>(steps);
        Vec3 left{1.0f, 1.0f, 1.0f};
        for (int index = 0; index < steps; ++index) {
            const float along = (static_cast<float>(index) + 0.5f) * step;
            const Vec3 place = Vec3{0.0f, radius, 0.0f} + way * along;
            const float there = core::length(place);
            const Matter here = matter(there, m_haze);
            const Vec3 scatters = here.air + Vec3{here.haze, here.haze, here.haze};
            const Vec3 passes = exp_of_minus(here.stops * step);
            const Vec3 stays = times(left, over(Vec3{1.0f, 1.0f, 1.0f} - passes, here.stops));
            const Vec3 sun = from_sun(there, core::dot(place, to_sun) / there);
            second = second + times(times(stays, scatters), sun) * phase;
            again = again + times(stays, scatters);
            left = times(left, passes);
        }
        if (lands) {
            const Vec3 place = Vec3{0.0f, radius, 0.0f} + way * down;
            const float rise = core::dot(place, to_sun) / core::length(place);
            second = second + times(times(left, m_albedo), from_sun(k_ground, rise)) *
                                  (std::max(rise, 0.0f) / k_pi);
        }
    }

    // What the ground around the scene sends up, lit by the sun and the sky.
    [[nodiscard]] Vec3 ground_light(Vec3 to_sun) const {
        constexpr int k_around = 12;
        constexpr int k_up = 6;
        Vec3 sky{};
        for (int up = 0; up < k_up; ++up) {
            // Evenly over what a flat ground receives.
            const float rise =
                std::sqrt((static_cast<float>(up) + 0.5f) / static_cast<float>(k_up));
            const float level = std::sqrt(1.0f - rise * rise);
            for (int around = 0; around < k_around; ++around) {
                const float turn = 2.0f * k_pi * (static_cast<float>(around) + 0.5f) /
                                   static_cast<float>(k_around);
                sky = sky + seen(Vec3{level * std::cos(turn), rise, level * std::sin(turn)}, to_sun,
                                 Vec3{});
            }
        }
        const Vec3 sun = sunlight(to_sun) * std::max(to_sun.y, 0.0f);
        return times(m_albedo, sky * (1.0f / static_cast<float>(k_up * k_around)) + sun);
    }

    // The light from one direction. `lit` is what the ground sends up.
    [[nodiscard]] Vec3 seen(Vec3 way, Vec3 to_sun, Vec3 lit) const {
        constexpr int k_steps = 32;
        const float down = to_sphere(m_eye, way.y, k_ground, false);
        const bool lands = down > 0.0f;
        const float length = lands ? down : to_sphere(m_eye, way.y, k_top, true);
        const float toward = std::clamp(core::dot(way, to_sun), -1.0f, 1.0f);
        const float air_phase = 3.0f / (16.0f * k_pi) * (1.0f + toward * toward);
        const float g = k_haze_forward;
        const float spread = 1.0f + g * g - 2.0f * g * toward;
        // Cornette and Shanks's phase function.
        const float haze_phase = 3.0f / (8.0f * k_pi) * (1.0f - g * g) * (1.0f + toward * toward) /
                                 ((2.0f + g * g) * spread * std::sqrt(spread));
        Vec3 sum{};
        Vec3 left{1.0f, 1.0f, 1.0f};
        float before = 0.0f;
        for (int index = 0; index < k_steps; ++index) {
            const float share = static_cast<float>(index + 1) / static_cast<float>(k_steps);
            const float after = length * share * share;
            const float step = after - before;
            const Vec3 place = Vec3{0.0f, m_eye, 0.0f} + way * ((before + after) * 0.5f);
            before = after;
            const float there = core::length(place);
            const Matter here = matter(there, m_haze);
            const float sun_rise = core::dot(place, to_sun) / there;
            const Vec3 passes = exp_of_minus(here.stops * step);
            const Vec3 stays = times(left, over(Vec3{1.0f, 1.0f, 1.0f} - passes, here.stops));
            const float mist = here.haze * haze_phase;
            const Vec3 first =
                times(from_sun(there, sun_rise), here.air * air_phase + Vec3{mist, mist, mist});
            const Vec3 rest =
                times(later(there, sun_rise), here.air + Vec3{here.haze, here.haze, here.haze});
            sum = sum + times(stays, first + rest);
            left = times(left, passes);
        }
        // The sun's light is measured by what a white surface sends on, which is a pi of it.
        Vec3 result = times(sum, m_sun) * k_pi;
        if (lands) {
            result = result + times(left, lit);
        }
        return result;
    }

    float m_haze;
    Vec3 m_albedo;
    float m_eye;
    Vec3 m_sun;
    Table m_through;
    Table m_later;
};

class AtmosphereSkies final : public sky::Skies {
public:
    core::Result<std::unique_ptr<sky::Sky>> create(const sky::Air& air) override {
        const auto share = [](float value) { return value >= 0.0f && value <= 1.0f; };
        if (!(air.haze >= 0.0f && air.haze <= 100.0f)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The air's haze must be from 0 to 100"};
        }
        if (!share(air.ground.x) || !share(air.ground.y) || !share(air.ground.z)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The ground's color must be from 0 to 1"};
        }
        if (!std::isfinite(air.altitude)) {
            return core::Error{core::ErrorCode::InvalidArgument, "The altitude must be a number"};
        }
        return std::unique_ptr<sky::Sky>{std::make_unique<Atmosphere>(air)};
    }
};

core::Result<std::unique_ptr<sky::Skies>> create(const core::Config& /*config*/) {
    return std::unique_ptr<sky::Skies>{std::make_unique<AtmosphereSkies>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_sky_atmosphere(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<sky::Skies>{.name = "atmosphere", .create = &create});
}

} // namespace dream::modules
