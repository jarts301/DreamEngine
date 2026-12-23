#include "shapes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace dream::modules {
namespace {

using core::Vec2;
using ui::Vertex;

// How far left of the line from `a` to `b` a point is, times the line's length.
float side(Vec2 a, Vec2 b, Vec2 point) {
    return (b.x - a.x) * (point.y - a.y) - (b.y - a.y) * (point.x - a.x);
}

std::uint32_t mix(std::uint32_t a, std::uint32_t b, float share) {
    std::uint32_t mixed = 0;
    for (std::uint32_t shift = 0; shift < 32; shift += 8) {
        const auto from = static_cast<float>((a >> shift) & 0xffu);
        const auto to = static_cast<float>((b >> shift) & 0xffu);
        mixed |= static_cast<std::uint32_t>(std::lround(from + (to - from) * share)) << shift;
    }
    return mixed;
}

// A polygon's part on one side of a line: its left, or its right for `keep_left` false.
std::vector<Vertex> cut(const std::vector<Vertex>& polygon, Vec2 a, Vec2 b, bool keep_left) {
    std::vector<Vertex> kept;
    kept.reserve(polygon.size() + 1);
    for (std::size_t index = 0; index < polygon.size(); ++index) {
        const Vertex& from = polygon[index];
        const Vertex& to = polygon[(index + 1) % polygon.size()];
        const float from_side = side(a, b, from.position) * (keep_left ? 1.0f : -1.0f);
        const float to_side = side(a, b, to.position) * (keep_left ? 1.0f : -1.0f);
        if (from_side >= 0.0f) {
            kept.push_back(from);
        }
        if ((from_side > 0.0f && to_side < 0.0f) || (from_side < 0.0f && to_side > 0.0f)) {
            const float share = from_side / (from_side - to_side);
            kept.push_back(Vertex{.position = from.position + (to.position - from.position) * share,
                                  .uv = from.uv + (to.uv - from.uv) * share,
                                  .color = mix(from.color, to.color, share)});
        }
    }
    return kept;
}

void add_fan(Shape& shape, const std::vector<Vertex>& polygon) {
    if (polygon.size() < 3) {
        return;
    }
    const auto first = static_cast<std::uint32_t>(shape.vertices.size());
    shape.vertices.insert(shape.vertices.end(), polygon.begin(), polygon.end());
    for (std::uint32_t index = 2; index < polygon.size(); ++index) {
        shape.indices.insert(shape.indices.end(), {first, first + index - 1, first + index});
    }
}

} // namespace

std::vector<Vec2> outline_of(std::span<const Vertex> vertices) {
    std::vector<Vec2> points;
    points.reserve(vertices.size());
    for (const Vertex& vertex : vertices) {
        points.push_back(vertex.position);
    }
    std::ranges::sort(points, [](Vec2 a, Vec2 b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    // Andrew's monotone chain: the points along one side, then back along the other.
    std::vector<Vec2> outline;
    const auto add = [&](Vec2 point, std::size_t start) {
        while (outline.size() >= start + 2 &&
               side(outline[outline.size() - 2], outline.back(), point) <= 1e-4f) {
            outline.pop_back();
        }
        outline.push_back(point);
    };
    for (const Vec2 point : points) {
        add(point, 0);
    }
    const std::size_t half = outline.empty() ? 0 : outline.size() - 1;
    for (std::size_t index = points.size(); index-- > 0;) {
        add(points[index], half);
    }
    if (!outline.empty()) {
        outline.pop_back(); // The first point again.
    }
    if (outline.size() < 3) {
        outline.clear();
    }
    return outline;
}

Shape outside_of(const Shape& shape, std::span<const Vec2> outline) {
    if (outline.size() < 3) {
        return shape;
    }
    Shape result;
    for (std::size_t index = 0; index + 2 < shape.indices.size(); index += 3) {
        std::vector<Vertex> rest{shape.vertices[shape.indices[index]],
                                 shape.vertices[shape.indices[index + 1]],
                                 shape.vertices[shape.indices[index + 2]]};
        // Most triangles are wholly past one of the outline's edges, and stay whole.
        bool apart = false;
        for (std::size_t edge = 0; edge < outline.size() && !apart; ++edge) {
            const Vec2 a = outline[edge];
            const Vec2 b = outline[(edge + 1) % outline.size()];
            apart = std::ranges::all_of(
                rest, [&](const Vertex& vertex) { return side(a, b, vertex.position) <= 0.0f; });
        }
        if (apart) {
            add_fan(result, rest);
            continue;
        }
        // What is past each edge is kept, and what is left after the last is inside.
        for (std::size_t edge = 0; edge < outline.size() && rest.size() >= 3; ++edge) {
            const Vec2 a = outline[edge];
            const Vec2 b = outline[(edge + 1) % outline.size()];
            add_fan(result, cut(rest, a, b, false));
            rest = cut(rest, a, b, true);
        }
    }
    return result;
}

Shape softened_box(const Shape& box, float radius) {
    if (box.vertices.empty() || !(radius > 0.0f)) {
        return box;
    }
    Vec2 low = box.vertices.front().position;
    Vec2 high = low;
    for (const Vertex& vertex : box.vertices) {
        low = Vec2{std::min(low.x, vertex.position.x), std::min(low.y, vertex.position.y)};
        high = Vec2{std::max(high.x, vertex.position.x), std::max(high.y, vertex.position.y)};
    }
    // Each corner is as round as the nearest vertex along the box's top or bottom is far from it:
    // top left, top right, bottom right, bottom left.
    const std::array<Vec2, 4> corners{Vec2{low.x, low.y}, Vec2{high.x, low.y}, Vec2{high.x, high.y},
                                      Vec2{low.x, high.y}};
    std::array<float, 4> round{};
    for (std::size_t corner = 0; corner < corners.size(); ++corner) {
        float nearest = high.x - low.x;
        for (const Vertex& vertex : box.vertices) {
            if (std::abs(vertex.position.y - corners[corner].y) < 0.01f) {
                nearest = std::min(nearest, std::abs(vertex.position.x - corners[corner].x));
            }
        }
        round[corner] = nearest;
    }

    // Rings from inside the edge to outside it, each with its share of the color: how much of a
    // blur's bell curve is on the box's side there, stretched to reach all and nothing.
    struct Ring {
        float offset; // times the radius
        float share;
    };
    constexpr std::array<Ring, 7> k_rings{{{-1.0f, 1.0f},
                                           {-0.6f, 0.89f},
                                           {-0.3f, 0.73f},
                                           {0.0f, 0.5f},
                                           {0.3f, 0.27f},
                                           {0.6f, 0.11f},
                                           {1.0f, 0.0f}}};
    constexpr std::uint32_t k_corner_steps = 8;
    constexpr std::uint32_t k_ring_size = 4 * (k_corner_steps + 1);
    const std::uint32_t color = box.vertices.front().color;
    const float narrowest = std::min(high.x - low.x, high.y - low.y) * 0.5f;
    Shape soft;
    for (const Ring& ring : k_rings) {
        // A box narrower than the fade has less to fade from.
        const float offset = std::max(ring.offset * radius, -narrowest);
        for (std::size_t corner = 0; corner < corners.size(); ++corner) {
            const float across = corner == 0 || corner == 3 ? 1.0f : -1.0f;
            const float down = corner < 2 ? 1.0f : -1.0f;
            const float bend =
                std::clamp(round[corner] + offset, 0.0f, narrowest + std::max(offset, 0.0f));
            const Vec2 center{corners[corner].x + across * (bend - offset),
                              corners[corner].y + down * (bend - offset)};
            for (std::uint32_t step = 0; step <= k_corner_steps; ++step) {
                const float angle =
                    std::numbers::pi_v<float> *
                    (1.0f + 0.5f * (static_cast<float>(corner) +
                                    static_cast<float>(step) / static_cast<float>(k_corner_steps)));
                soft.vertices.push_back(
                    Vertex{.position = center + Vec2{std::cos(angle), std::sin(angle)} * bend,
                           .uv = {},
                           .color = mix(0, color, ring.share)});
            }
        }
    }
    for (std::uint32_t index = 2; index < k_ring_size; ++index) {
        soft.indices.insert(soft.indices.end(), {0, index - 1, index});
    }
    for (std::uint32_t ring = 0; ring + 1 < k_rings.size(); ++ring) {
        for (std::uint32_t index = 0; index < k_ring_size; ++index) {
            const std::uint32_t next = (index + 1) % k_ring_size;
            const std::uint32_t inner = ring * k_ring_size;
            const std::uint32_t outer = inner + k_ring_size;
            soft.indices.insert(soft.indices.end(), {inner + index, outer + index, outer + next,
                                                     inner + index, outer + next, inner + next});
        }
    }
    return soft;
}

} // namespace dream::modules
