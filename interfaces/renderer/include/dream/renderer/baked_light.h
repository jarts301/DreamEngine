#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace dream::renderer {

// Light worked out for a room beforehand (ADR 0187): what comes to points all over it, and what it
// looks like from one of them, for reflections. The runtime makes it, and only some renderers draw
// it, such as 'forward_hd'.

// It is kept as rows of Rgba16Float, k_baked_width texels each, in the room's own axes. With a
// picture, that comes first:
//
// - The picture, k_baked_picture_rows high: its levels 0 to 4 side by side, as surfaces of
// roughness
//   0 to 1 reflect it, 256, 128, 64, 32 and 16 wide and half as high. Each has the texels beside it
//   once more all around, from its other end across.
//
// Then the points, k_baked_points_across to a band, X first, then Y, then Z. Each has
// k_baked_point_side texels across:
//
// - 8 rows of how far it sees, unfolded as light_baker::unfold does, with the texels beside it
//   once more all around: the distance and its square.
// - 1 row of light: evenly from everywhere, with how much the point counts in the opacity; then
//   along X, Y and Z.
inline constexpr std::uint32_t k_baked_width = 512;
inline constexpr std::uint32_t k_baked_picture_levels = 5;
inline constexpr std::uint32_t k_baked_picture_width = 256;
inline constexpr std::uint32_t k_baked_picture_rows = 130;
inline constexpr std::uint32_t k_baked_point_side = 8;
inline constexpr std::uint32_t k_baked_point_rows = 9;
inline constexpr std::uint32_t k_baked_points_across = k_baked_width / k_baked_point_side;
inline constexpr std::size_t k_baked_texel_bytes = 8;

// Where a level of the picture starts, with its edge.
[[nodiscard]] constexpr std::uint32_t baked_picture_left(std::uint32_t level) noexcept {
    return k_baked_width - (k_baked_width >> level) + 2 * level;
}

// The rows that so many points along X, Y and Z take.
[[nodiscard]] constexpr std::uint32_t
baked_point_rows(const std::array<std::uint32_t, 3>& points) noexcept {
    const std::uint32_t count = points[0] * points[1] * points[2];
    return (count + k_baked_points_across - 1) / k_baked_points_across * k_baked_point_rows;
}

struct BakedRoom {
    // At least 2 along each axis, or none at all.
    std::array<std::uint32_t, 3> points{};
    bool picture = false;
    // As above. A renderer lets go of it once the graphics card has it.
    std::shared_ptr<const std::vector<std::byte>> texels;
};

// From SceneRenderer::load_baked_light. 0 is none.
using BakedRoomId = std::uint32_t;

// A room in a frame. Where it is, its light takes the place of the environment's, or of the sun's
// `ambient`. Lamps and the sun are still drawn over it.
struct BakedLight {
    BakedRoomId room = 0;
    // From the world to the room's own axes, around its middle, in meters.
    core::Mat4 to_room;
    core::Vec3 half_size{1.0f, 1.0f, 1.0f};
    // How far inside of its sides the outer points are.
    float inset = 0.1f;
    // How far outside of its sides it goes, fading over the second half.
    float fade = 0.25f;
    float brightness = 1.0f;
    // Where the picture was seen from, in the room.
    core::Vec3 eye;
};

} // namespace dream::renderer
