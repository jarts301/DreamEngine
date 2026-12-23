#pragma once

#include "dream/core/math/vector.h"
#include "dream/ui/draw_list.h"

#include <cstdint>
#include <span>
#include <vector>

namespace dream::modules {

// Triangles with premultiplied colors, as RmlUi makes them.
struct Shape {
    std::vector<ui::Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

// The convex outline around a shape's vertices, going one way around it, or nothing for a shape
// without an area. RmlUi's boxes are convex, with rounded corners or without, so it is theirs.
[[nodiscard]] std::vector<core::Vec2> outline_of(std::span<const ui::Vertex> vertices);

// The part of a shape outside a convex outline, such as a shadow without what its box covers.
[[nodiscard]] Shape outside_of(const Shape& shape, std::span<const core::Vec2> outline);

// A box in one color, with rounded corners or without, whose edge fades out over `radius` pixels
// on both sides of where it was: near to what blurring it would give, without drawing it into a
// texture first.
[[nodiscard]] Shape softened_box(const Shape& box, float radius);

} // namespace dream::modules
