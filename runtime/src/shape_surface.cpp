#include "shape_surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <set>
#include <utility>
#include <variant>
#include <vector>

namespace dream::runtime {
namespace {

using core::Vec3;
using navigation::Surface;
using namespace physics3d;

Surface box_surface(Vec3 half) {
    Surface surface;
    for (int i = 0; i < 8; ++i) {
        surface.vertices.push_back({(i & 1) != 0 ? half.x : -half.x,
                                    (i & 2) != 0 ? half.y : -half.y,
                                    (i & 4) != 0 ? half.z : -half.z});
    }
    surface.indices = {0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4,
                       2, 6, 7, 2, 7, 3, 0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6};
    return surface;
}

// Rings of points around Y, from the bottom up, closed at both ends.
Surface round_surface(float half_height, float radius) {
    constexpr std::uint32_t k_sides = 10;
    constexpr std::uint32_t k_rings = 3; // Of each half ball.
    Surface surface;
    std::uint32_t rings = 0;
    const auto add_half = [&](float sign) {
        for (std::uint32_t i = 0; i < k_rings; ++i) {
            // A ball's halves share the ring in the middle.
            if (half_height <= 0.0f && sign > 0.0f && i == 0) {
                continue;
            }
            const float part =
                static_cast<float>(sign < 0.0f ? k_rings - 1 - i : i) / static_cast<float>(k_rings);
            const float angle = part * std::numbers::pi_v<float> * 0.5f;
            for (std::uint32_t side = 0; side < k_sides; ++side) {
                const float around = static_cast<float>(side) * 2.0f * std::numbers::pi_v<float> /
                                     static_cast<float>(k_sides);
                surface.vertices.push_back({std::cos(around) * std::cos(angle) * radius,
                                            sign * (half_height + std::sin(angle) * radius),
                                            std::sin(around) * std::cos(angle) * radius});
            }
            ++rings;
        }
    };
    add_half(-1.0f);
    add_half(1.0f);
    const auto bottom = static_cast<std::uint32_t>(surface.vertices.size());
    surface.vertices.push_back({0.0f, -half_height - radius, 0.0f});
    surface.vertices.push_back({0.0f, half_height + radius, 0.0f});
    for (std::uint32_t side = 0; side < k_sides; ++side) {
        const std::uint32_t next = (side + 1) % k_sides;
        for (std::uint32_t ring = 0; ring + 1 < rings; ++ring) {
            const std::uint32_t low = ring * k_sides;
            const std::uint32_t high = low + k_sides;
            surface.indices.insert(surface.indices.end(), {low + side, high + side, high + next,
                                                           low + side, high + next, low + next});
        }
        const std::uint32_t last = (rings - 1) * k_sides;
        surface.indices.insert(surface.indices.end(),
                               {bottom, side, next, bottom + 1, last + next, last + side});
    }
    return surface;
}

// The smallest shape without hollows around `points`, one point after the other: those of its faces
// that a new point can see make way for new ones from their edge to it.
Surface hull_surface(const std::vector<Vec3>& points) {
    struct Face {
        std::array<std::uint32_t, 3> corners;
        Vec3 normal;
        float offset = 0.0f;
    };
    const auto face = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        const Vec3 normal =
            core::normalized(core::cross(points[b] - points[a], points[c] - points[a]));
        return Face{{a, b, c}, normal, core::dot(normal, points[a])};
    };
    const auto farthest = [&](auto&& distance) {
        std::uint32_t best = 0;
        for (std::uint32_t i = 1; i < points.size(); ++i) {
            best = distance(points[i]) > distance(points[best]) ? i : best;
        }
        return best;
    };

    // Four that are far from each other, to begin with.
    const std::uint32_t a = farthest([](Vec3 p) { return p.x; });
    const std::uint32_t b = farthest([&](Vec3 p) { return core::length(p - points[a]); });
    const Vec3 along = core::normalized(points[b] - points[a]);
    const std::uint32_t c =
        farthest([&](Vec3 p) { return core::length(core::cross(p - points[a], along)); });
    const Vec3 up = core::normalized(core::cross(points[b] - points[a], points[c] - points[a]));
    const std::uint32_t d =
        farthest([&](Vec3 p) { return std::abs(core::dot(p - points[a], up)); });
    const float size = core::length(points[b] - points[a]);
    const float slack = std::max(size * 1e-4f, 1e-6f);
    if (std::abs(core::dot(points[d] - points[a], up)) <= slack) {
        return {}; // All in one plane, which physics refuses.
    }
    const bool above = core::dot(points[d] - points[a], up) > 0.0f;
    const std::uint32_t second = above ? c : b;
    const std::uint32_t third = above ? b : c;
    std::vector<Face> faces{face(a, second, third), face(a, third, d), face(third, second, d),
                            face(second, a, d)};

    for (std::uint32_t i = 0; i < points.size(); ++i) {
        const auto sees = [&](const Face& one) {
            return core::dot(one.normal, points[i]) - one.offset > slack;
        };
        std::set<std::pair<std::uint32_t, std::uint32_t>> edges;
        for (const Face& one : faces) {
            if (sees(one)) {
                for (std::size_t k = 0; k < 3; ++k) {
                    edges.emplace(one.corners[k], one.corners[(k + 1) % 3]);
                }
            }
        }
        if (edges.empty()) {
            continue;
        }
        std::erase_if(faces, sees);
        for (const auto& [from, to] : edges) {
            // One between two faces that both go is inside.
            if (!edges.contains({to, from})) {
                faces.push_back(face(from, to, i));
            }
        }
    }
    Surface surface;
    surface.vertices = points;
    for (const Face& one : faces) {
        surface.indices.insert(surface.indices.end(), one.corners.begin(), one.corners.end());
    }
    return surface;
}

} // namespace

Surface surface_of(const Shape& shape, Vec3 position, core::Quat rotation) {
    Surface surface;
    if (const auto* box = std::get_if<BoxShape>(&shape)) {
        surface = box_surface(box->half_extents);
    } else if (const auto* sphere = std::get_if<SphereShape>(&shape)) {
        surface = round_surface(0.0f, sphere->radius);
    } else if (const auto* capsule = std::get_if<CapsuleShape>(&shape)) {
        surface = round_surface(capsule->half_height, capsule->radius);
    } else if (const auto* convex = std::get_if<ConvexShape>(&shape)) {
        if (convex->points != nullptr && convex->points->size() >= 4) {
            surface = hull_surface(*convex->points);
        }
    } else if (const auto* mesh = std::get_if<MeshShape>(&shape); mesh->mesh != nullptr) {
        surface.vertices = mesh->mesh->vertices;
        surface.indices = mesh->mesh->indices;
    }
    for (Vec3& vertex : surface.vertices) {
        vertex = position + core::rotate(rotation, vertex);
    }
    return surface;
}

} // namespace dream::runtime
