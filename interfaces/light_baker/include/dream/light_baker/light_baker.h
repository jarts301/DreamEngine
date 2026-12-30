#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace dream::light_baker {

// Works out how light spreads in a place that stands still (ADR 0187): what lamps, the sun and the
// sky give each wall, and what the walls then give each other. It takes seconds, so it is done
// while a level is made, and the game only reads the answer.
//
// Light is measured as the renderer does: a white surface that faces the sun gives off the sun's
// light, and one that faces a lamp from a meter away the lamp's. So what a surface receives and
// what a white one gives off are the same number.

// Colors with their opacity, linear, row by row from the top.
struct Image {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<core::Vec4> texels;
};

struct Surface {
    core::Vec3 color{0.8f, 0.8f, 0.8f};
    // The light it gives off by itself.
    core::Vec3 glow{0.0f, 0.0f, 0.0f};
    // Into Place::images, or below 0. They multiply the color and the glow, and repeat.
    std::int32_t image = -1;
    std::int32_t glow_image = -1;
    // Where the image's opacity is below this, there is a hole.
    float cutoff = 0.0f;
    // Seen from both sides. Otherwise light passes its back, and a place that sees many backs is
    // taken to be inside of something.
    bool double_sided = false;
};

struct Vertex {
    core::Vec3 position;
    core::Vec2 uv;
};

// Its corners go counter-clockwise, seen from its front.
struct Triangle {
    std::array<std::uint32_t, 3> corners{};
    std::uint32_t surface = 0;
};

struct Lamp {
    core::Vec3 position;
    // Its color times its strength.
    core::Vec3 light{1.0f, 1.0f, 1.0f};
    // Where it fades to nothing.
    float range = 10.0f;
    // For a spot, where it points, and the cosines of the angles where its cone starts and has
    // finished fading. A lamp that shines every way has none.
    std::optional<core::Vec3> direction;
    float inner_cosine = 1.0f;
    float outer_cosine = 0.0f;
};

struct Sun {
    // Of length 1.
    core::Vec3 to_sun{0.0f, 1.0f, 0.0f};
    core::Vec3 light{1.0f, 1.0f, 1.0f};
};

struct Place {
    std::vector<Vertex> vertices;
    std::vector<Triangle> triangles;
    std::vector<Surface> surfaces;
    std::vector<Image> images;
    std::vector<Lamp> lamps;
    std::optional<Sun> sun;
    // What is all around: longitude across, with -Z in the middle, and latitude down. Without one,
    // `around` comes from everywhere.
    Image sky;
    core::Vec3 around{0.0f, 0.0f, 0.0f};
};

// How far a point sees, on a square that a ball is unfolded to: k_distance_side texels a side.
inline constexpr std::uint32_t k_distance_side = 6;

// The light that comes to a point, without what comes straight from lamps and the sun, which the
// renderer draws itself, with shadows.
struct Probe {
    // What a white matte surface there that faces `n` gives off: light[0] + light[1] * n.x +
    // light[2] * n.y + light[3] * n.z. Never below 0.
    std::array<core::Vec3, 4> light{};
    // How many of the ways out meet the back of something, from 0 to 1.
    float buried = 0.0f;
    // How far it is to what is there, on average, and the average of its square.
    std::array<core::Vec2, std::size_t{k_distance_side} * k_distance_side> distances{};
};

struct Effort {
    // How many ways out are followed from each point, or for each direction looked in.
    std::uint32_t rays = 256;
    // How many times light goes from one surface to the next.
    std::uint32_t bounces = 4;
    // No distance is taken to be longer.
    float farthest = 1000.0f;
};

// A place with its light. Every function may be called from several threads at once, and gives the
// same each time.
class LitPlace {
public:
    virtual ~LitPlace() = default;

    // `probes` is as long as `points`.
    virtual void gather(std::span<const core::Vec3> points, const Effort& effort,
                        std::span<Probe> probes) const = 0;

    // The light that comes to `from` from each of `directions`, which have length 1, as a picture
    // of the place is. `light` is as long as `directions`.
    virtual void look(core::Vec3 from, std::span<const core::Vec3> directions, const Effort& effort,
                      std::span<core::Vec3> light) const = 0;
};

class LightBaker {
public:
    static constexpr std::string_view k_module_interface = "light_baker";

    virtual ~LightBaker() = default;

    // Fails when the place doesn't hold together, such as a triangle of a vertex that isn't there.
    [[nodiscard]] virtual core::Result<std::unique_ptr<LitPlace>> light(Place place) = 0;
};

// Where on the unfolded square a direction of length 1 is, from 0 to 1 each way.
[[nodiscard]] inline core::Vec2 unfold(core::Vec3 d) noexcept {
    const auto size = [](float v) { return v < 0.0f ? -v : v; };
    const float sum = size(d.x) + size(d.y) + size(d.z);
    float x = d.x / sum;
    float y = d.y / sum;
    if (d.z < 0.0f) {
        const float over_x = (1.0f - size(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float over_y = (1.0f - size(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = over_x;
        y = over_y;
    }
    return {x * 0.5f + 0.5f, y * 0.5f + 0.5f};
}

// The direction, of length 1, at a place on the square.
[[nodiscard]] inline core::Vec3 fold(core::Vec2 at) noexcept {
    const auto size = [](float v) { return v < 0.0f ? -v : v; };
    const float x = at.x * 2.0f - 1.0f;
    const float y = at.y * 2.0f - 1.0f;
    core::Vec3 d{x, y, 1.0f - size(x) - size(y)};
    if (d.z < 0.0f) {
        d.x = (1.0f - size(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        d.y = (1.0f - size(x)) * (y >= 0.0f ? 1.0f : -1.0f);
    }
    return core::normalized(d);
}

} // namespace dream::light_baker
