// Finds ways with Recast and Detour (ADR 0177). The level is cut into squares, and a thread works
// out where each kind of walker can stand in those that changed, so that areas of a level can come
// and go while the game runs.

#include "build_tile.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/core/profile.h"
#include "dream/navigation/navigation.h"

#include <DetourCommon.h>
#include <DetourLocalBoundary.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <DetourObstacleAvoidance.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace navigation;
using core::Vec3;

// Detour's references hold both in 22 bits.
constexpr int k_most_tiles = 1 << 13;
constexpr int k_most_polygons = 1 << 9;
constexpr int k_most_nodes = 4096;
constexpr int k_longest_path = 512;
constexpr int k_most_corners = 256;
// How near others must be to go around them, in meters, and how many of them count.
constexpr float k_around = 3.0f;
constexpr int k_most_others = 8;

std::array<float, 3> to_detour(Vec3 v) {
    return {v.x, v.y, v.z};
}
Vec3 from_detour(const float* v) {
    return {v[0], v[1], v[2]};
}

struct FreeMesh {
    void operator()(dtNavMesh* mesh) const noexcept {
        dtFreeNavMesh(mesh);
    }
};
struct FreeQuery {
    void operator()(dtNavMeshQuery* query) const noexcept {
        dtFreeNavMeshQuery(query);
    }
};
struct FreeAvoidance {
    void operator()(dtObstacleAvoidanceQuery* query) const noexcept {
        dtFreeObstacleAvoidanceQuery(query);
    }
};

struct Ways {
    WalkerKind walker;
    std::unique_ptr<dtNavMesh, FreeMesh> mesh;
    std::unique_ptr<dtNavMeshQuery, FreeQuery> query;
};

// Between the interface's handles and the pool's.
template <typename From> [[nodiscard]] auto retag(core::Handle<From> handle) {
    using To = std::conditional_t<std::is_same_v<From, PieceTag>, std::shared_ptr<const LevelPiece>,
                                  PieceTag>;
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

struct Place {
    std::uint32_t kind = 0;
    int x = 0;
    int z = 0;

    auto operator<=>(const Place&) const = default;
};

struct Finished {
    Place place;
    std::uint64_t serial = 0;
    BuiltTile tile;
};

// Works squares out on a thread of its own.
class Builder {
public:
    explicit Builder(TileSizes sizes) : m_sizes(sizes) {}
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;
    ~Builder() {
        {
            const std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_wake.notify_all();
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    // Replaces a job for the same place that hasn't begun.
    void add(TileJob job) {
        {
            const std::lock_guard lock(m_mutex);
            const auto same = std::ranges::find_if(m_jobs, [&](const TileJob& other) {
                return other.kind == job.kind && other.x == job.x && other.z == job.z;
            });
            if (same != m_jobs.end()) {
                *same = std::move(job);
            } else {
                m_jobs.push_back(std::move(job));
            }
        }
        if (!m_thread.joinable()) {
            m_thread = std::thread([this] { work(); });
        }
        m_wake.notify_one();
    }

    [[nodiscard]] std::vector<Finished> take() {
        const std::lock_guard lock(m_mutex);
        return std::exchange(m_finished, {});
    }

    // Helps with what is left, and waits for the thread's last one.
    void finish() {
        std::unique_lock lock(m_mutex);
        while (!m_jobs.empty()) {
            do_one(lock);
        }
        m_idle.wait(lock, [&] { return m_busy == 0; });
    }

private:
    void do_one(std::unique_lock<std::mutex>& lock) {
        const TileJob job = std::move(m_jobs.front());
        m_jobs.pop_front();
        ++m_busy;
        lock.unlock();
        core::Result<BuiltTile> tile = build_tile(job, m_sizes);
        if (!tile.has_value()) {
            DREAM_LOG_ERROR("{}", tile.error().message);
        }
        lock.lock();
        m_finished.push_back({.place = {job.kind, job.x, job.z},
                              .serial = job.serial,
                              .tile = tile.has_value() ? std::move(tile).value() : BuiltTile{}});
        --m_busy;
        if (m_busy == 0) {
            m_idle.notify_all();
        }
    }

    void work() {
        std::unique_lock lock(m_mutex);
        while (true) {
            m_wake.wait(lock, [&] { return m_stopping || !m_jobs.empty(); });
            if (m_stopping) {
                return;
            }
            do_one(lock);
        }
    }

    TileSizes m_sizes;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::deque<TileJob> m_jobs;
    std::vector<Finished> m_finished;
    int m_busy = 0;
    bool m_stopping = false;
    std::thread m_thread;
};

// Detour asks for random numbers through a function without a state of its own.
thread_local std::uint32_t t_random = 1;
float next_random() {
    // xorshift32
    t_random ^= t_random << 13;
    t_random ^= t_random >> 17;
    t_random ^= t_random << 5;
    return static_cast<float>(t_random >> 8) / static_cast<float>(1u << 24);
}

class RecastNavigation final : public Navigation {
public:
    explicit RecastNavigation(TileSizes sizes)
        : m_sizes(sizes), m_avoidance(dtAllocObstacleAvoidanceQuery()), m_builder(sizes) {
        m_avoidance->init(k_most_others, 8);
    }

    [[nodiscard]] core::Result<void> set_kinds(std::span<const WalkerKind> kinds) override {
        if (auto valid = validate(kinds); !valid.has_value()) {
            return valid;
        }
        if (!m_ways.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The kinds of walkers can't change once they are set"};
        }
        for (const WalkerKind& kind : kinds) {
            // Far too fine or coarse a look at the level for its size.
            if (kind.radius / m_sizes.cell > 60.0f) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("The walker '{}' is too large for the setting "
                                               "'navigation.recast.cell': make that larger",
                                               kind.name)};
            }
            Ways ways{.walker = kind,
                      .mesh = std::unique_ptr<dtNavMesh, FreeMesh>(dtAllocNavMesh()),
                      .query = std::unique_ptr<dtNavMeshQuery, FreeQuery>(dtAllocNavMeshQuery())};
            dtNavMeshParams params{};
            params.tileWidth = m_sizes.side();
            params.tileHeight = m_sizes.side();
            params.maxTiles = k_most_tiles;
            params.maxPolys = k_most_polygons;
            if (ways.mesh == nullptr || ways.query == nullptr ||
                dtStatusFailed(ways.mesh->init(&params)) ||
                dtStatusFailed(ways.query->init(ways.mesh.get(), k_most_nodes))) {
                m_ways.clear();
                return core::Error{core::ErrorCode::Unknown, "Detour couldn't start"};
            }
            m_ways.push_back(std::move(ways));
        }
        return {};
    }

    PieceHandle add_piece(Surface surface) override {
        LevelPiece piece{.surface = std::move(surface), .min = {}, .max = {}};
        const std::vector<Vec3>& vertices = piece.surface.vertices;
        const bool whole =
            !vertices.empty() && !piece.surface.indices.empty() &&
            std::ranges::all_of(piece.surface.indices,
                                [&](std::uint32_t i) { return i < vertices.size(); }) &&
            std::ranges::all_of(vertices, [](Vec3 v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            });
        if (!whole) {
            DREAM_LOG_ERROR("A piece of the level without whole triangles is left out of its ways");
            return {};
        }
        piece.min = piece.max = vertices.front();
        for (const Vec3 v : vertices) {
            piece.min = {std::min(piece.min.x, v.x), std::min(piece.min.y, v.y),
                         std::min(piece.min.z, v.z)};
            piece.max = {std::max(piece.max.x, v.x), std::max(piece.max.y, v.y),
                         std::max(piece.max.z, v.z)};
        }
        const float across = (piece.max.x - piece.min.x) / m_sizes.side() + 1.0f;
        const float along = (piece.max.z - piece.min.z) / m_sizes.side() + 1.0f;
        if (!(across * along <= static_cast<float>(k_most_tiles)) ||
            std::max({std::abs(piece.min.x), std::abs(piece.max.x), std::abs(piece.min.z),
                      std::abs(piece.max.z)}) > 1e6f) {
            DREAM_LOG_ERROR(
                "A piece of the level {:.0f} by {:.0f} meters is too large to find ways "
                "on, and is left out: cut it up, or raise 'navigation.recast.tile'",
                piece.max.x - piece.min.x, piece.max.z - piece.min.z);
            return {};
        }
        touch(piece);
        return retag(m_pieces.create(std::make_shared<const LevelPiece>(std::move(piece))));
    }

    void remove_piece(PieceHandle handle) override {
        if (const auto* piece = m_pieces.get(retag(handle))) {
            touch(**piece);
            m_pieces.destroy(retag(handle));
        }
    }

    void update() override {
        DREAM_PROFILE_ZONE("Navigation tiles");
        start_changed();
        take_finished();
    }

    void finish() override {
        start_changed();
        m_builder.finish();
        take_finished();
    }

    [[nodiscard]] std::uint64_t version() const override {
        return m_version;
    }

    [[nodiscard]] std::optional<Vec3> nearest(std::uint32_t kind, Vec3 point,
                                              float reach) const override {
        const std::optional<Standing> found = stand(kind, point, reach, reach);
        return found.has_value() ? std::optional<Vec3>(found->at) : std::nullopt;
    }

    Found find_path(std::uint32_t kind, Vec3 from, Vec3 to,
                    std::vector<Vec3>& corners) const override {
        corners.clear();
        if (kind >= m_ways.size()) {
            return Found::Nothing;
        }
        const Ways& ways = m_ways[kind];
        // As far off as a character that was pushed, or someone up on a table.
        const float reach = ways.walker.radius * 2.0f + 1.0f;
        const std::optional<Standing> start = stand(kind, from, reach, ways.walker.height);
        const std::optional<Standing> end = stand(kind, to, reach, ways.walker.height);
        if (!start.has_value() || !end.has_value()) {
            return Found::Nothing;
        }
        std::array<dtPolyRef, k_longest_path> path{};
        int count = 0;
        const auto start_at = to_detour(start->at);
        auto end_at = to_detour(end->at);
        const dtStatus status =
            ways.query->findPath(start->polygon, end->polygon, start_at.data(), end_at.data(),
                                 &m_filter, path.data(), &count, k_longest_path);
        if (dtStatusFailed(status) || count == 0) {
            return Found::Nothing;
        }
        const auto last = path[static_cast<std::size_t>(count) - 1];
        const bool whole = last == end->polygon;
        if (!whole) {
            const auto aim = end_at;
            ways.query->closestPointOnPoly(last, aim.data(), end_at.data(), nullptr);
        }
        std::array<float, std::size_t{3} * k_most_corners> points{};
        int corner_count = 0;
        const dtStatus straight = ways.query->findStraightPath(
            start_at.data(), end_at.data(), path.data(), count, points.data(), nullptr, nullptr,
            &corner_count, k_most_corners);
        if (dtStatusFailed(straight) || corner_count == 0) {
            return Found::Nothing;
        }
        // The first is where it starts, unless it is there already.
        for (int i = corner_count > 1 ? 1 : 0; i < corner_count; ++i) {
            corners.push_back(from_detour(&points[static_cast<std::size_t>(i) * 3]));
        }
        return whole && !dtStatusDetail(straight, DT_BUFFER_TOO_SMALL) ? Found::Whole : Found::Part;
    }

    [[nodiscard]] std::optional<Vec3> random_place(std::uint32_t kind, Vec3 around, float radius,
                                                   std::uint32_t seed) const override {
        if (kind >= m_ways.size() || !(radius > 0.0f)) {
            return std::nullopt;
        }
        const Ways& ways = m_ways[kind];
        const std::optional<Standing> start =
            stand(kind, around, ways.walker.radius * 2.0f + 1.0f, ways.walker.height);
        if (!start.has_value()) {
            return std::nullopt;
        }
        t_random = seed * 2654435761u + 1u;
        t_random = t_random == 0 ? 1 : t_random;
        dtPolyRef polygon = 0;
        std::array<float, 3> found{};
        const auto at = to_detour(start->at);
        if (dtStatusFailed(ways.query->findRandomPointAroundCircle(start->polygon, at.data(),
                                                                   radius, &m_filter, &next_random,
                                                                   &polygon, found.data()))) {
            return std::nullopt;
        }
        return from_detour(found.data());
    }

    void steer(std::span<Mover> movers) const override {
        m_wanted.clear();
        for (const Mover& mover : movers) {
            m_wanted.push_back(avoid(mover, movers));
        }
        for (std::size_t i = 0; i < movers.size(); ++i) {
            movers[i].wanted = m_wanted[i];
        }
    }

    void outline(std::uint32_t kind, std::vector<Vec3>& edges) const override {
        edges.clear();
        if (kind >= m_ways.size()) {
            return;
        }
        const dtNavMesh& mesh = *m_ways[kind].mesh;
        for (int i = 0; i < mesh.getMaxTiles(); ++i) {
            const dtMeshTile* const tile = mesh.getTile(i);
            if (tile->header == nullptr) {
                continue;
            }
            for (int p = 0; p < tile->header->polyCount; ++p) {
                const dtPoly& polygon = tile->polys[p];
                for (unsigned v = 0; v < polygon.vertCount; ++v) {
                    // Each inner edge once.
                    const unsigned short beside = polygon.neis[v];
                    if (beside != 0 && (beside & DT_EXT_LINK) == 0 && beside - 1 < p) {
                        continue;
                    }
                    for (const unsigned end : {v, (v + 1) % polygon.vertCount}) {
                        edges.push_back(from_detour(&tile->verts[polygon.verts[end] * 3]));
                    }
                }
            }
        }
    }

private:
    using Pieces = core::HandlePool<std::shared_ptr<const LevelPiece>>;

    struct Standing {
        dtPolyRef polygon = 0;
        Vec3 at;
    };

    [[nodiscard]] std::optional<Standing> stand(std::uint32_t kind, Vec3 point, float reach,
                                                float up_or_down) const {
        if (kind >= m_ways.size() || !std::isfinite(point.x + point.y + point.z)) {
            return std::nullopt;
        }
        const auto at = to_detour(point);
        const std::array<float, 3> half{reach, up_or_down, reach};
        Standing found;
        std::array<float, 3> nearest{};
        if (dtStatusFailed(m_ways[kind].query->findNearestPoly(at.data(), half.data(), &m_filter,
                                                               &found.polygon, nearest.data())) ||
            found.polygon == 0) {
            return std::nullopt;
        }
        found.at = from_detour(nearest.data());
        const Vec3 off = found.at - point;
        // Detour looks at whole polygons that touch the box, so their nearest point may be outside.
        if (off.x * off.x + off.z * off.z > reach * reach * 1.0001f ||
            std::abs(off.y) > up_or_down + m_sizes.cell_height) {
            return std::nullopt;
        }
        return found;
    }

    // The squares whose ways a piece changes, for every kind.
    void touch(const LevelPiece& piece) {
        for (std::uint32_t kind = 0; kind < m_ways.size(); ++kind) {
            const float around =
                static_cast<float>(m_sizes.border(m_ways[kind].walker)) * m_sizes.cell;
            const auto square = [&](float at) {
                return static_cast<int>(std::floor(at / m_sizes.side()));
            };
            for (int z = square(piece.min.z - around); z <= square(piece.max.z + around); ++z) {
                for (int x = square(piece.min.x - around); x <= square(piece.max.x + around); ++x) {
                    m_changed.insert({kind, x, z});
                }
            }
        }
    }

    void start_changed() {
        for (const Place place : m_changed) {
            const WalkerKind& walker = m_ways[place.kind].walker;
            TileJob job{.walker = walker,
                        .kind = place.kind,
                        .x = place.x,
                        .z = place.z,
                        .serial = ++m_serial,
                        .pieces = {}};
            const float side = m_sizes.side();
            const float around = static_cast<float>(m_sizes.border(walker)) * m_sizes.cell;
            const float min_x = static_cast<float>(place.x) * side - around;
            const float min_z = static_cast<float>(place.z) * side - around;
            const float width = side + around * 2.0f;
            m_pieces.for_each([&](auto, const std::shared_ptr<const LevelPiece>& piece) {
                if (piece->max.x >= min_x && piece->min.x <= min_x + width &&
                    piece->max.z >= min_z && piece->min.z <= min_z + width) {
                    job.pieces.push_back(piece);
                }
            });
            m_latest[place] = job.serial;
            m_builder.add(std::move(job));
        }
        m_changed.clear();
    }

    void take_finished() {
        for (Finished& done : m_builder.take()) {
            const auto latest = m_latest.find(done.place);
            if (latest == m_latest.end() || latest->second != done.serial) {
                continue; // A newer one is on its way.
            }
            m_latest.erase(latest);
            dtNavMesh& mesh = *m_ways[done.place.kind].mesh;
            const dtTileRef old = mesh.getTileRefAt(done.place.x, done.place.z, 0);
            if (old != 0) {
                mesh.removeTile(old, nullptr, nullptr);
            }
            if (done.tile.data == nullptr) {
                m_version += old != 0 ? 1 : 0;
                continue;
            }
            ++m_version;
            if (dtStatusSucceed(mesh.addTile(done.tile.data.get(), done.tile.size,
                                             DT_TILE_FREE_DATA, 0, nullptr))) {
                (void)done.tile.data.release();
            } else {
                DREAM_LOG_ERROR("The level has too much ground at once to find ways on around "
                                "{:.0f}, {:.0f}: raise 'navigation.recast.tile' or "
                                "'navigation.recast.cell'",
                                static_cast<float>(done.place.x) * m_sizes.side(),
                                static_cast<float>(done.place.z) * m_sizes.side());
            }
        }
    }

    [[nodiscard]] Vec3 avoid(const Mover& mover, std::span<const Mover> movers) const {
        const float speed = std::hypot(mover.wanted.x, mover.wanted.z);
        if (!mover.steers || speed < 1e-3f || mover.kind >= m_ways.size()) {
            return mover.wanted;
        }
        const auto at = to_detour(mover.position);
        const auto wanted = to_detour({mover.wanted.x, 0.0f, mover.wanted.z});
        const float height = m_ways[mover.kind].walker.height;
        m_avoidance->reset();
        bool any = false;
        for (const Mover& other : movers) {
            const Vec3 way = other.position - mover.position;
            if (&other == &mover || std::abs(way.y) > height ||
                std::hypot(way.x, way.z) > k_around + mover.radius + other.radius) {
                continue;
            }
            const auto other_at = to_detour(other.position);
            const auto velocity = to_detour({other.velocity.x, 0.0f, other.velocity.z});
            const auto other_wants = to_detour({other.wanted.x, 0.0f, other.wanted.z});
            m_avoidance->addCircle(other_at.data(), other.radius, velocity.data(),
                                   other_wants.data());
            any = true;
        }
        if (!any) {
            return mover.wanted;
        }
        // Not into a wall to let another pass.
        if (const auto here = stand(mover.kind, mover.position, 1.0f, height)) {
            m_boundary.reset();
            m_boundary.update(here->polygon, at.data(), k_around, m_ways[mover.kind].query.get(),
                              &m_filter);
            for (int i = 0; i < m_boundary.getSegmentCount(); ++i) {
                const float* const segment = m_boundary.getSegment(i);
                if (dtTriArea2D(at.data(), segment, segment + 3) >= 0.0f) {
                    m_avoidance->addSegment(segment, segment + 3);
                }
            }
        }
        // As DetourCrowd has them.
        dtObstacleAvoidanceParams params{};
        params.velBias = 0.4f;
        params.weightDesVel = 2.0f;
        params.weightCurVel = 0.75f;
        params.weightSide = 0.75f;
        params.weightToi = 2.5f;
        params.horizTime = 2.5f;
        params.gridSize = 33;
        params.adaptiveDivs = 7;
        params.adaptiveRings = 2;
        params.adaptiveDepth = 3;
        const auto velocity = to_detour({mover.velocity.x, 0.0f, mover.velocity.z});
        std::array<float, 3> chosen{};
        m_avoidance->sampleVelocityAdaptive(at.data(), mover.radius, speed, velocity.data(),
                                            wanted.data(), chosen.data(), &params);
        return {chosen[0], mover.wanted.y, chosen[2]};
    }

    TileSizes m_sizes;
    dtQueryFilter m_filter;
    std::vector<Ways> m_ways;
    Pieces m_pieces;
    std::set<Place> m_changed;
    // The newest job of each square that is being worked out.
    std::map<Place, std::uint64_t> m_latest;
    std::uint64_t m_serial = 0;
    std::uint64_t m_version = 1;
    // Kept to reuse their memory.
    std::unique_ptr<dtObstacleAvoidanceQuery, FreeAvoidance> m_avoidance;
    mutable dtLocalBoundary m_boundary;
    mutable std::vector<Vec3> m_wanted;
    // Last, so its thread ends first.
    Builder m_builder;
};

core::Result<std::unique_ptr<Navigation>> create(const core::Config& config) {
    TileSizes sizes;
    float cells = static_cast<float>(sizes.cells);
    struct Setting {
        std::string_view key;
        float* into;
        float least;
        float most;
    };
    for (const Setting& setting : {Setting{"cell", &sizes.cell, 0.02f, 2.0f},
                                   Setting{"cell_height", &sizes.cell_height, 0.02f, 2.0f},
                                   Setting{"tile", &cells, 16.0f, 256.0f}}) {
        const std::string name = std::format("navigation.recast.{}", setting.key);
        if (!config.contains(name)) {
            continue;
        }
        const auto value = config.get_float(name);
        if (!value.has_value() || !(*value >= setting.least) || !(*value <= setting.most)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be a number from {} to {}", name,
                                           setting.least, setting.most)};
        }
        *setting.into = static_cast<float>(*value);
    }
    sizes.cells = static_cast<int>(cells);
    return std::unique_ptr<Navigation>{std::make_unique<RecastNavigation>(sizes)};
}

} // namespace

[[nodiscard]] core::Result<void> register_navigation_recast(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Navigation>{.name = "recast", .create = &create});
}

} // namespace dream::modules
