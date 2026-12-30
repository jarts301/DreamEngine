#include "build_tile.h"

#include <DetourAlloc.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <Recast.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <numbers>
#include <string>

namespace dream::modules {
namespace {

using core::Vec3;

template <auto Free> struct Freer {
    template <typename T> void operator()(T* object) const noexcept {
        Free(object);
    }
};
template <typename T, auto Free> using Owned = std::unique_ptr<T, Freer<Free>>;

// The triangles that touch a box seen from above, as Recast takes them.
struct Triangles {
    std::vector<float> vertices;
    std::vector<int> indices;
    float lowest = std::numeric_limits<float>::max();
    float highest = std::numeric_limits<float>::lowest();
};

void gather(const LevelPiece& piece, const rcConfig& config, Triangles& into) {
    const auto& [vertices, indices] = piece.surface;
    for (std::size_t first = 0; first + 2 < indices.size(); first += 3) {
        const Vec3 corners[3] = {vertices[indices[first]], vertices[indices[first + 1]],
                                 vertices[indices[first + 2]]};
        const auto [min_x, max_x] = std::minmax({corners[0].x, corners[1].x, corners[2].x});
        const auto [min_z, max_z] = std::minmax({corners[0].z, corners[1].z, corners[2].z});
        if (max_x < config.bmin[0] || min_x > config.bmax[0] || max_z < config.bmin[2] ||
            min_z > config.bmax[2]) {
            continue;
        }
        for (const Vec3 corner : corners) {
            into.indices.push_back(static_cast<int>(into.vertices.size() / 3));
            into.vertices.insert(into.vertices.end(), {corner.x, corner.y, corner.z});
            into.lowest = std::min(into.lowest, corner.y);
            into.highest = std::max(into.highest, corner.y);
        }
    }
}

core::Error failed(const TileJob& job, const char* step) {
    return core::Error{core::ErrorCode::Unknown,
                       std::format("The ways in square {}, {} for the walker '{}' couldn't be "
                                   "worked out: {}",
                                   job.x, job.z, job.walker.name, step)};
}

} // namespace

void FreeDetour::operator()(unsigned char* data) const noexcept {
    dtFree(data);
}

int TileSizes::border(const navigation::WalkerKind& kind) const noexcept {
    // Recast's own advice: what the walker's size takes off, and a little for simplified edges.
    return static_cast<int>(std::ceil(kind.radius / cell - 1e-3f)) + 3;
}

core::Result<BuiltTile> build_tile(const TileJob& job, const TileSizes& sizes) {
    const navigation::WalkerKind& walker = job.walker;
    rcConfig config{};
    config.cs = sizes.cell;
    config.ch = sizes.cell_height;
    config.walkableSlopeAngle = walker.max_slope_radians * 180.0f / std::numbers::pi_v<float>;
    config.walkableHeight =
        std::max(static_cast<int>(std::ceil(walker.height / config.ch - 1e-3f)), 3);
    config.walkableClimb = static_cast<int>(std::lround(walker.step_height / config.ch));
    config.walkableRadius = static_cast<int>(std::ceil(walker.radius / config.cs - 1e-3f));
    config.maxEdgeLen = static_cast<int>(12.0f / config.cs);
    config.maxSimplificationError = 1.3f;
    config.minRegionArea = 64;
    config.mergeRegionArea = 400;
    config.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
    config.tileSize = sizes.cells;
    config.borderSize = sizes.border(walker);
    config.width = config.tileSize + config.borderSize * 2;
    config.height = config.width;
    config.detailSampleDist = config.cs * 6.0f;
    config.detailSampleMaxError = config.ch;

    const float side = sizes.side();
    const float around = static_cast<float>(config.borderSize) * config.cs;
    config.bmin[0] = static_cast<float>(job.x) * side - around;
    config.bmin[2] = static_cast<float>(job.z) * side - around;
    config.bmax[0] = static_cast<float>(job.x + 1) * side + around;
    config.bmax[2] = static_cast<float>(job.z + 1) * side + around;

    Triangles triangles;
    for (const auto& piece : job.pieces) {
        gather(*piece, config, triangles);
    }
    if (triangles.indices.empty()) {
        return BuiltTile{};
    }
    // On whole cells, so that squares side by side agree on how high things are.
    config.bmin[1] = (std::floor(triangles.lowest / config.ch) - 1.0f) * config.ch;
    config.bmax[1] = triangles.highest + walker.height + config.ch;

    rcContext context(false);
    const int vertex_count = static_cast<int>(triangles.vertices.size() / 3);
    const int triangle_count = static_cast<int>(triangles.indices.size() / 3);
    std::vector<unsigned char> areas(static_cast<std::size_t>(triangle_count), 0);
    rcMarkWalkableTriangles(&context, config.walkableSlopeAngle, triangles.vertices.data(),
                            vertex_count, triangles.indices.data(), triangle_count, areas.data());

    Owned<rcHeightfield, rcFreeHeightField> solid(rcAllocHeightfield());
    if (solid == nullptr ||
        !rcCreateHeightfield(&context, *solid, config.width, config.height, config.bmin,
                             config.bmax, config.cs, config.ch) ||
        !rcRasterizeTriangles(&context, triangles.vertices.data(), vertex_count,
                              triangles.indices.data(), areas.data(), triangle_count, *solid,
                              config.walkableClimb)) {
        return failed(job, "its surfaces");
    }
    rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, *solid);
    rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, *solid);
    rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, *solid);

    Owned<rcCompactHeightfield, rcFreeCompactHeightfield> open(rcAllocCompactHeightfield());
    if (open == nullptr ||
        !rcBuildCompactHeightfield(&context, config.walkableHeight, config.walkableClimb, *solid,
                                   *open) ||
        !rcErodeWalkableArea(&context, config.walkableRadius, *open) ||
        !rcBuildDistanceField(&context, *open) ||
        !rcBuildRegions(&context, *open, config.borderSize, config.minRegionArea,
                        config.mergeRegionArea)) {
        return failed(job, "its open space");
    }

    Owned<rcContourSet, rcFreeContourSet> contours(rcAllocContourSet());
    if (contours == nullptr || !rcBuildContours(&context, *open, config.maxSimplificationError,
                                                config.maxEdgeLen, *contours)) {
        return failed(job, "its outlines");
    }
    if (contours->nconts == 0) {
        return BuiltTile{};
    }
    Owned<rcPolyMesh, rcFreePolyMesh> mesh(rcAllocPolyMesh());
    Owned<rcPolyMeshDetail, rcFreePolyMeshDetail> detail(rcAllocPolyMeshDetail());
    if (mesh == nullptr || detail == nullptr ||
        !rcBuildPolyMesh(&context, *contours, config.maxVertsPerPoly, *mesh) ||
        !rcBuildPolyMeshDetail(&context, *mesh, *open, config.detailSampleDist,
                               config.detailSampleMaxError, *detail)) {
        return failed(job, "its polygons");
    }
    if (mesh->npolys == 0) {
        return BuiltTile{};
    }
    std::fill_n(mesh->flags, mesh->npolys, static_cast<unsigned short>(1));

    dtNavMeshCreateParams params{};
    params.verts = mesh->verts;
    params.vertCount = mesh->nverts;
    params.polys = mesh->polys;
    params.polyAreas = mesh->areas;
    params.polyFlags = mesh->flags;
    params.polyCount = mesh->npolys;
    params.nvp = mesh->nvp;
    params.detailMeshes = detail->meshes;
    params.detailVerts = detail->verts;
    params.detailVertsCount = detail->nverts;
    params.detailTris = detail->tris;
    params.detailTriCount = detail->ntris;
    params.walkableHeight = walker.height;
    params.walkableRadius = walker.radius;
    params.walkableClimb = static_cast<float>(config.walkableClimb) * config.ch;
    params.tileX = job.x;
    params.tileY = job.z;
    std::copy_n(mesh->bmin, 3, params.bmin);
    std::copy_n(mesh->bmax, 3, params.bmax);
    params.cs = config.cs;
    params.ch = config.ch;
    params.buildBvTree = true;

    unsigned char* data = nullptr;
    BuiltTile tile;
    if (!dtCreateNavMeshData(&params, &data, &tile.size)) {
        return failed(job, "its data");
    }
    tile.data.reset(data);
    return tile;
}

} // namespace dream::modules
