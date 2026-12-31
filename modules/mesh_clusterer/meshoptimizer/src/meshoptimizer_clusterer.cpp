// Splits meshes into clusters with meshoptimizer (MIT), which grows each from triangles that are
// near and face alike, so that more of them can be left out.

#include "dream/core/module_registry.h"
#include "dream/mesh_clusterer/mesh_clusterer.h"

#include <meshoptimizer.h>

#include <cstddef>
#include <memory>
#include <string>

namespace dream::modules {
namespace {

using namespace mesh_clusterer;

// How much facing alike counts against being near, from 0 to 1.
constexpr float k_facing_weight = 0.5f;

core::Error invalid(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

class MeshoptimizerClusterer final : public MeshClusterer {
public:
    core::Result<Clusters> cluster(const Request& request) override {
        if (request.stride < 3 * sizeof(float) || request.stride % sizeof(float) != 0 ||
            request.stride > 256 || request.vertices.size() % request.stride != 0) {
            return invalid("The vertices don't divide into positions of the stride given");
        }
        if (request.indices.size() % 3 != 0) {
            return invalid("A mesh to split into clusters must be made of triangles");
        }
        const std::size_t vertex_count = request.vertices.size() / request.stride;
        for (const std::uint32_t index : request.indices) {
            if (index >= vertex_count) {
                return invalid("A mesh to split into clusters has an index past its vertices");
            }
        }
        Clusters result;
        if (request.indices.empty()) {
            return result;
        }

        const auto* const positions = reinterpret_cast<const float*>(request.vertices.data());
        std::vector<meshopt_Meshlet> meshlets(
            meshopt_buildMeshletsBound(request.indices.size(), k_most_vertices, k_most_triangles));
        std::vector<unsigned int> vertices(request.indices.size());
        std::vector<unsigned char> triangles(request.indices.size());
        meshlets.resize(meshopt_buildMeshlets(meshlets.data(), vertices.data(), triangles.data(),
                                              request.indices.data(), request.indices.size(),
                                              positions, vertex_count, request.stride,
                                              k_most_vertices, k_most_triangles, k_facing_weight));

        result.clusters.reserve(meshlets.size());
        for (const meshopt_Meshlet& meshlet : meshlets) {
            unsigned int* const own_vertices = &vertices[meshlet.vertex_offset];
            unsigned char* const own_triangles = &triangles[meshlet.triangle_offset];
            meshopt_optimizeMeshlet(own_vertices, own_triangles, meshlet.triangle_count,
                                    meshlet.vertex_count);
            const meshopt_Bounds bounds =
                meshopt_computeMeshletBounds(own_vertices, own_triangles, meshlet.triangle_count,
                                             positions, vertex_count, request.stride);
            result.clusters.push_back(Cluster{
                .first_vertex = static_cast<std::uint32_t>(result.vertices.size()),
                .first_triangle = static_cast<std::uint32_t>(result.triangles.size()),
                .vertex_count = meshlet.vertex_count,
                .triangle_count = meshlet.triangle_count,
                .center = {bounds.center[0], bounds.center[1], bounds.center[2]},
                .radius = bounds.radius,
                .facing = {bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2]},
                .cutoff = bounds.cone_cutoff,
            });
            result.vertices.insert(result.vertices.end(), own_vertices,
                                   own_vertices + meshlet.vertex_count);
            for (std::size_t triangle = 0; triangle < meshlet.triangle_count; ++triangle) {
                const unsigned char* const corners = own_triangles + triangle * 3;
                result.triangles.push_back({corners[0], corners[1], corners[2]});
            }
        }
        return result;
    }
};

core::Result<std::unique_ptr<MeshClusterer>> create(const core::Config& /*config*/) {
    return std::unique_ptr<MeshClusterer>{std::make_unique<MeshoptimizerClusterer>()};
}

} // namespace

[[nodiscard]] core::Result<void>
register_mesh_clusterer_meshoptimizer(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<MeshClusterer>{.name = "meshoptimizer", .create = &create});
}

} // namespace dream::modules
