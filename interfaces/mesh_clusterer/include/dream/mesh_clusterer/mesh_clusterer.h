#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace dream::mesh_clusterer {

// Splits detailed meshes into clusters of a few triangles beside each other, which a graphics card
// with mesh shaders leaves out one by one where they aren't seen (ADR 0194). The runtime asks for
// them as a model loads.

// As many as mesh shaders are best at.
inline constexpr std::size_t k_most_vertices = 64;
inline constexpr std::size_t k_most_triangles = 124;

struct Cluster {
    // Of Clusters::vertices and Clusters::triangles.
    std::uint32_t first_vertex = 0;
    std::uint32_t first_triangle = 0;
    std::uint32_t vertex_count = 0;
    std::uint32_t triangle_count = 0;
    // A ball around it, in the vertices' units.
    core::Vec3 center;
    float radius = 0.0f;
    // Which way its triangles face. Seen from `eye`, they all face away where
    // dot(center - eye, facing) >= cutoff * length(center - eye) + radius. With 1, that never is.
    core::Vec3 facing{0.0f, 0.0f, 1.0f};
    float cutoff = 1.0f;
};

struct Clusters {
    std::vector<Cluster> clusters;
    // Each cluster's vertices, as indices of the mesh's.
    std::vector<std::uint32_t> vertices;
    // Each cluster's triangles, as indices of its own vertices.
    std::vector<std::array<std::uint8_t, 3>> triangles;
};

struct Request {
    // The vertices' positions, three floats each at the start of every `stride` bytes.
    std::span<const std::byte> vertices;
    std::size_t stride = 0;
    // Three per triangle.
    std::span<const std::uint32_t> indices;
};

class MeshClusterer {
public:
    static constexpr std::string_view k_module_interface = "mesh_clusterer";

    virtual ~MeshClusterer() = default;

    // The request's mesh in clusters, which hold all of its triangles, or none if this makes none.
    // Loading threads call it, several at once (ADR 0170).
    [[nodiscard]] virtual core::Result<Clusters> cluster(const Request& request) = 0;
};

} // namespace dream::mesh_clusterer
