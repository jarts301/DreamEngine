#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/shape_keys/shape_keys.h"

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_shape_keys_sparse(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::shape_keys;
using core::Vec3;
using doctest::Approx;

struct Vertex {
    float color = 7.0f; // Which no key moves.
    Vec3 position;
    Vec3 normal{0.0f, 0.0f, 1.0f};
    Vec3 tangent{1.0f, 0.0f, 0.0f};
};

constexpr Layout k_layout{.stride = sizeof(Vertex),
                          .position = offsetof(Vertex, position),
                          .normal = offsetof(Vertex, normal),
                          .tangent = offsetof(Vertex, tangent)};

std::unique_ptr<ShapeKeys> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_shape_keys_sparse(registry).has_value());
    const std::vector<std::string> preference{"sparse"};
    const core::Config config = core::Config::parse("").value();
    return std::move(registry.create<ShapeKeys>(preference, config).value().instance);
}

} // namespace

TEST_CASE("Keys add up, each as far as it shows, and move no other vertex") {
    const auto module = make();
    std::array<Vertex, 3> rest{};
    rest[2].position = {1.0f, 2.0f, 3.0f};
    const std::array smile{Move{.vertex = 0, .position = {0.0f, 2.0f, 0.0f}},
                           Move{.vertex = 1, .position = {0.0f, 1.0f, 0.0f}, .normal = {1, 0, -1}},
                           Move{.vertex = 9, .position = {1.0f, 1.0f, 1.0f}}};
    const std::array open{Move{.vertex = 0, .position = {4.0f, 0.0f, 0.0f}}};
    const std::array unseen{Move{.vertex = 2, .position = {4.0f, 0.0f, 0.0f}}};
    const std::array keys{Key{smile, 0.5f}, Key{open, 1.0f}, Key{unseen, 0.0f}};
    std::array<Vertex, 3> shaped{};
    REQUIRE(module->shape(k_layout, std::as_bytes(std::span(rest)), keys,
                          std::as_writable_bytes(std::span(shaped))));
    CHECK(shaped[0].position == Vec3{4.0f, 1.0f, 0.0f});
    CHECK(shaped[0].color == 7.0f);
    CHECK(shaped[2].position == rest[2].position);
    // Normals stay as long as they were.
    CHECK(core::length(shaped[1].normal) == Approx(1.0f));
    CHECK(shaped[1].normal.x == Approx(shaped[1].normal.z));
    CHECK(shaped[1].tangent == Vec3{1.0f, 0.0f, 0.0f});
}

TEST_CASE("There is no shape without a place for it") {
    const auto module = make();
    const std::array<Vertex, 2> rest{};
    std::array<Vertex, 1> shaped{};
    CHECK_FALSE(module->shape(k_layout, std::as_bytes(std::span(rest)), {},
                              std::as_writable_bytes(std::span(shaped))));
}
