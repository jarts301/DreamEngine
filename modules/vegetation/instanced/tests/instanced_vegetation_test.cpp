#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/vegetation/vegetation.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <string>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_vegetation_instanced(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::vegetation;
using core::Vec3;
using doctest::Approx;

namespace {

core::Result<Grown> grow(const Planting& planting, const Ground& ground) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_vegetation_instanced(registry).has_value());
    const std::array<std::string, 1> preference{"instanced"};
    auto made = registry.create<Vegetation>(preference, core::Config{});
    REQUIRE(made.has_value());
    return made.value().instance->grow(planting, ground);
}

// Flat to the left of the world's middle, and rising by `slope` meters a meter to its right.
class Hill final : public Ground {
public:
    explicit Hill(float slope = 0.0f) : m_slope(slope) {}
    std::optional<Spot> at(float x, float /*z*/) const override {
        if (x <= 0.0f || m_slope == 0.0f) {
            return Spot{};
        }
        return Spot{.height = x * m_slope, .normal = core::normalized(Vec3{-m_slope, 1.0f, 0.0f})};
    }

private:
    float m_slope;
};

} // namespace

TEST_CASE("plants spread evenly over an area, in cells that hold them all") {
    const auto grown = grow({.middle = {5.0f, 0.0f, -3.0f},
                             .half_size = {20.0f, 10.0f},
                             .spacing = 0.5f,
                             .smallest = 0.5f,
                             .largest = 2.0f},
                            Hill{});
    REQUIRE(grown.has_value());
    const Grown& all = grown.value();
    CHECK(all.plants.size() > 3000);
    CHECK(all.plants.size() <= 3200);
    std::uint32_t next = 0;
    for (const Cell& cell : all.cells) {
        CHECK(cell.first == next);
        next += cell.count;
        for (std::uint32_t index = cell.first; index < next; ++index) {
            const Plant& plant = all.plants[index];
            CHECK(plant.position.x >= cell.around.min.x);
            CHECK(plant.position.z <= cell.around.max.z);
            CHECK(plant.scale >= cell.smallest);
            CHECK(plant.scale <= cell.largest);
            CHECK(plant.turn.w >= 0.0f);
            CHECK(std::abs(plant.position.x - 5.0f) <= 20.0f);
            CHECK(std::abs(plant.position.z + 3.0f) <= 10.0f);
        }
    }
    CHECK(next == all.plants.size());
}

TEST_CASE("the same seed gives the same plants, and another gives others") {
    const Planting planting{.half_size = {4.0f, 4.0f}};
    const Grown first = grow(planting, Hill{}).value();
    const Grown again = grow(planting, Hill{}).value();
    Planting other = planting;
    other.seed = 2;
    const Grown others = grow(other, Hill{}).value();
    REQUIRE(first.plants.size() == again.plants.size());
    CHECK(first.plants[7].position == again.plants[7].position);
    CHECK_FALSE(first.plants[7].position == others.plants[7].position);
}

TEST_CASE("plants stand on the ground, and none where it is too steep, low or high") {
    Planting planting{.half_size = {10.0f, 10.0f}, .steepest = 0.8f, .highest = 2.0f};
    const Grown grown = grow(planting, Hill{0.5f}).value();
    CHECK(std::ranges::any_of(grown.plants, [](const Plant& p) { return p.position.x > 1.0f; }));
    for (const Plant& plant : grown.plants) {
        CHECK(plant.position.y == Approx(std::max(plant.position.x, 0.0f) * 0.5f));
        CHECK(plant.position.x <= 4.0f);
    }
    planting.steepest = 0.4f;
    const Grown flat = grow(planting, Hill{0.5f}).value();
    for (const Plant& plant : flat.plants) {
        CHECK(plant.position.x <= 0.0f);
    }
}

TEST_CASE("plants lean with the ground as far as asked, and stand over it by their lift") {
    Planting planting{.middle = {20.0f, 0.0f, 0.0f},
                      .smallest = 2.0f,
                      .largest = 2.0f,
                      .lift = 1.5f,
                      .tilt = 1.0f};
    const Vec3 normal = core::normalized(Vec3{-0.5f, 1.0f, 0.0f});
    const Plant leaning = grow(planting, Hill{0.5f}).value().plants.front();
    CHECK(core::dot(core::rotate(leaning.turn, Vec3{0.0f, 1.0f, 0.0f}), normal) ==
          Approx(1.0f).epsilon(0.001));
    planting.tilt = 0.0f;
    const Plant upright = grow(planting, Hill{0.5f}).value().plants.front();
    CHECK(core::rotate(upright.turn, Vec3{0.0f, 1.0f, 0.0f}).y == Approx(1.0f).epsilon(0.001));
    CHECK(upright.position.y == Approx(upright.position.x * 0.5f + 3.0f));
}

TEST_CASE("patches are left bare, and boxes are kept free") {
    Planting planting{.half_size = {40.0f, 40.0f}, .steepest = 1.0f};
    const auto all = static_cast<float>(grow(planting, Hill{}).value().plants.size());
    planting.bare = 0.5f;
    const auto some = static_cast<float>(grow(planting, Hill{}).value().plants.size());
    CHECK(some / all > 0.35f);
    CHECK(some / all < 0.65f);

    const std::array<core::Aabb, 1> house{core::Aabb{{-5.0f, 0.0f, -5.0f}, {5.0f, 3.0f, 5.0f}}};
    planting.keep_off = house;
    const Grown again = grow(planting, Hill{}).value();
    for (const Plant& plant : again.plants) {
        CHECK((std::abs(plant.position.x) > 5.0f || std::abs(plant.position.z) > 5.0f));
    }
}

TEST_CASE("an area turns around its middle") {
    const Grown grown = grow({.half_size = {20.0f, 1.0f}, .turn = 1.5707963f}, Hill{}).value();
    CHECK_FALSE(grown.plants.empty());
    for (const Plant& plant : grown.plants) {
        CHECK(std::abs(plant.position.x) < 1.01f);
    }
}

TEST_CASE("numbers that can't be, or far too many plants, fail") {
    CHECK_FALSE(grow({.spacing = 0.0f}, Hill{}).has_value());
    CHECK_FALSE(grow({.smallest = 2.0f, .largest = 1.0f}, Hill{}).has_value());
    CHECK_FALSE(grow({.half_size = {5000.0f, 5000.0f}, .spacing = 0.5f}, Hill{}).has_value());
}
