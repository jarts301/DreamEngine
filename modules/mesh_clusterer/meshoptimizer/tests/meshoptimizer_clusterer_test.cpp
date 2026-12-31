#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/mesh_clusterer/mesh_clusterer.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void>
register_mesh_clusterer_meshoptimizer(core::ModuleRegistry& registry);
}

using namespace dream;
using core::Vec3;

namespace {

std::unique_ptr<mesh_clusterer::MeshClusterer> make_clusterer() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_mesh_clusterer_meshoptimizer(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"meshoptimizer"};
    auto made = registry.create<mesh_clusterer::MeshClusterer>(preference, config);
    REQUIRE(made.has_value());
    return std::move(made.value().instance);
}

struct Ball {
    std::vector<Vec3> vertices;
    std::vector<std::uint32_t> indices;
};

// A ball of radius 1, its triangles seen from outside.
Ball make_ball() {
    constexpr std::uint32_t k_rows = 40;
    constexpr std::uint32_t k_around = 80;
    Ball ball;
    for (std::uint32_t row = 0; row <= k_rows; ++row) {
        for (std::uint32_t at = 0; at < k_around; ++at) {
            const float down =
                std::numbers::pi_v<float> * static_cast<float>(row) / static_cast<float>(k_rows);
            const float turn = 2.0f * std::numbers::pi_v<float> * static_cast<float>(at) /
                               static_cast<float>(k_around);
            ball.vertices.push_back(
                {std::sin(down) * std::cos(turn), std::cos(down), std::sin(down) * std::sin(turn)});
        }
    }
    for (std::uint32_t row = 0; row < k_rows; ++row) {
        for (std::uint32_t at = 0; at < k_around; ++at) {
            const std::uint32_t a = row * k_around + at;
            const std::uint32_t b = row * k_around + (at + 1) % k_around;
            for (const std::uint32_t index : {a, b, a + k_around, b, b + k_around, a + k_around}) {
                ball.indices.push_back(index);
            }
        }
    }
    return ball;
}

mesh_clusterer::Request request_of(const Ball& ball) {
    return {.vertices = std::as_bytes(std::span(ball.vertices)),
            .stride = sizeof(Vec3),
            .indices = ball.indices};
}

std::array<std::uint32_t, 3> from_its_smallest(std::array<std::uint32_t, 3> triangle) {
    std::ranges::rotate(triangle, std::ranges::min_element(triangle));
    return triangle;
}

} // namespace

TEST_CASE("clusters are small, and hold every triangle once, turned the same way") {
    const Ball ball = make_ball();
    const auto made = make_clusterer()->cluster(request_of(ball));
    REQUIRE(made.has_value());
    const mesh_clusterer::Clusters& clusters = made.value();
    CHECK(clusters.clusters.size() >= ball.indices.size() / 3 / mesh_clusterer::k_most_triangles);
    CHECK(clusters.clusters.size() < 200);

    std::vector<std::array<std::uint32_t, 3>> triangles;
    for (const mesh_clusterer::Cluster& cluster : clusters.clusters) {
        REQUIRE(cluster.vertex_count <= mesh_clusterer::k_most_vertices);
        REQUIRE(cluster.triangle_count <= mesh_clusterer::k_most_triangles);
        for (std::uint32_t at = 0; at < cluster.triangle_count; ++at) {
            std::array<std::uint32_t, 3> triangle{};
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const std::uint8_t own = clusters.triangles[cluster.first_triangle + at][corner];
                REQUIRE(own < cluster.vertex_count);
                triangle[corner] = clusters.vertices[cluster.first_vertex + own];
                const Vec3 place = ball.vertices[triangle[corner]];
                CHECK(core::length(place - cluster.center) <= cluster.radius * 1.001f);
            }
            triangles.push_back(from_its_smallest(triangle));
        }
    }
    std::vector<std::array<std::uint32_t, 3>> wanted;
    for (std::size_t at = 0; at < ball.indices.size(); at += 3) {
        wanted.push_back(
            from_its_smallest({ball.indices[at], ball.indices[at + 1], ball.indices[at + 2]}));
    }
    std::ranges::sort(triangles);
    std::ranges::sort(wanted);
    CHECK(triangles == wanted);
}

TEST_CASE("clusters on a ball's far side face away, and those before the eye don't") {
    const Ball ball = make_ball();
    const auto made = make_clusterer()->cluster(request_of(ball));
    REQUIRE(made.has_value());
    const Vec3 eye{0.0f, 0.0f, 5.0f};
    std::size_t away = 0;
    for (const mesh_clusterer::Cluster& cluster : made.value().clusters) {
        const Vec3 way = cluster.center - eye;
        const bool faces_away =
            core::dot(way, cluster.facing) >= cluster.cutoff * core::length(way) + cluster.radius;
        if (faces_away) {
            ++away;
            CHECK(cluster.center.z < 0.3f);
        }
    }
    CHECK(away > made.value().clusters.size() / 5);
}

TEST_CASE("meshes that make no sense are refused, and an empty one has no clusters") {
    const auto clusterer = make_clusterer();
    Ball ball = make_ball();
    const std::vector<std::uint32_t> none;
    auto empty = request_of(ball);
    empty.indices = none;
    const auto made = clusterer->cluster(empty);
    REQUIRE(made.has_value());
    CHECK(made.value().clusters.empty());

    ball.indices[4] = 1'000'000;
    CHECK_FALSE(clusterer->cluster(request_of(ball)).has_value());
    ball.indices[4] = 0;
    ball.indices.pop_back();
    CHECK_FALSE(clusterer->cluster(request_of(ball)).has_value());
}
