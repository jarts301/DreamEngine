// Plants in a grid, each moved at random within its square, which spreads them evenly without
// looking planted (ADR 0192). Everything about one follows from its square and the seed, and not
// from those before it, so moving a hill changes only what grows on it.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/vegetation/vegetation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>

namespace dream::modules {
namespace {

using core::Vec2;
using core::Vec3;
using vegetation::Cell;
using vegetation::Ground;
using vegetation::Grown;
using vegetation::Plant;
using vegetation::Planting;

constexpr float k_full_turn = 6.28318530718f;
// More than any renderer draws, and less than fills a computer's memory by mistake.
constexpr double k_most_squares = 2.0e6;
// How wide a cell is, about, and the most squares across one.
constexpr float k_cell_meters = 8.0f;
constexpr float k_most_across = 16.0f;

core::Error invalid(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

// Well mixed bits from a square, the seed and which of its numbers is asked for: the finish of
// MurmurHash3.
std::uint32_t mixed(std::int32_t x, std::int32_t z, std::uint32_t seed, std::uint32_t which) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x9E3779B1U ^
                      (static_cast<std::uint32_t>(z) * 0x85EBCA77U + 0x165667B1U) ^
                      (seed * 0xC2B2AE3DU + which * 0x27D4EB2FU);
    h ^= h >> 16U;
    h *= 0x85EBCA6BU;
    h ^= h >> 13U;
    h *= 0xC2B2AE35U;
    h ^= h >> 16U;
    return h;
}

// From 0 up to 1.
float chance(std::int32_t x, std::int32_t z, std::uint32_t seed, std::uint32_t which) {
    return static_cast<float>(mixed(x, z, seed, which) >> 8U) / 16777216.0f;
}

// Smooth hills and hollows from 0 to 1, one unit apart, spread evenly enough that a share of the
// ground lies under about that height.
float patches(float x, float z, std::uint32_t seed) {
    const float left = std::floor(x);
    const float back = std::floor(z);
    const auto ease = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float across = ease(x - left);
    const float along = ease(z - back);
    const auto corner = [&](int dx, int dz) {
        return chance(static_cast<std::int32_t>(left) + dx, static_cast<std::int32_t>(back) + dz,
                      seed, 101);
    };
    const float value = std::lerp(std::lerp(corner(0, 0), corner(1, 0), across),
                                  std::lerp(corner(0, 1), corner(1, 1), across), along);
    // Blending pulls the values to the middle; this spreads them again.
    return std::clamp((value - 0.5f) * 1.5f + 0.5f, 0.0f, 1.0f);
}

core::Result<void> check(const Planting& planting) {
    const auto real = [](float value) { return std::isfinite(value); };
    if (!real(planting.spacing) || planting.spacing <= 0.0f) {
        return invalid("Plants need a spacing above 0");
    }
    if (!real(planting.half_size.x) || !real(planting.half_size.y) || planting.half_size.x < 0.0f ||
        planting.half_size.y < 0.0f) {
        return invalid("Plants need an area of 0 meters or more");
    }
    if (!real(planting.smallest) || !real(planting.largest) || planting.smallest <= 0.0f ||
        planting.largest < planting.smallest) {
        return invalid("Plants' sizes are above 0, the smallest first");
    }
    if (planting.bare > 0.0f && !(planting.patch_size > 0.0f)) {
        return invalid("Bare patches need a size above 0");
    }
    const double squares = 4.0 * static_cast<double>(planting.half_size.x) *
                           static_cast<double>(planting.half_size.y) /
                           (static_cast<double>(planting.spacing) * planting.spacing);
    if (squares > k_most_squares) {
        return invalid(
            std::format("{:.0f} plants are too many; the most is {:.0f}", squares, k_most_squares));
    }
    return {};
}

std::optional<Plant> plant_in(std::int32_t x, std::int32_t z, const Planting& planting,
                              const Ground& ground) {
    const auto number = [&](std::uint32_t which) { return chance(x, z, planting.seed, which); };
    // From the area's middle, along its own sides.
    const Vec2 in_area{(static_cast<float>(x) + number(0)) * planting.spacing,
                       (static_cast<float>(z) + number(1)) * planting.spacing};
    if (std::abs(in_area.x) > planting.half_size.x || std::abs(in_area.y) > planting.half_size.y) {
        return std::nullopt;
    }
    float size = std::lerp(planting.smallest, planting.largest, number(2));
    if (planting.bare > 0.0f) {
        const float height = patches(in_area.x / planting.patch_size,
                                     in_area.y / planting.patch_size, planting.seed);
        if (height <= planting.bare) {
            return std::nullopt;
        }
        // Smaller toward the edge of a bare patch.
        size = std::lerp(planting.smallest, size, std::min((height - planting.bare) * 6.0f, 1.0f));
    }
    const float cosine = std::cos(planting.turn);
    const float sine = std::sin(planting.turn);
    const float world_x = planting.middle.x + in_area.x * cosine + in_area.y * sine;
    const float world_z = planting.middle.z - in_area.x * sine + in_area.y * cosine;
    for (const core::Aabb& box : planting.keep_off) {
        if (world_x >= box.min.x && world_x <= box.max.x && world_z >= box.min.z &&
            world_z <= box.max.z) {
            return std::nullopt;
        }
    }
    const std::optional<Ground::Spot> spot = ground.at(world_x, world_z);
    if (!spot.has_value() || spot->height < planting.lowest || spot->height > planting.highest ||
        spot->normal.y < std::cos(planting.steepest)) {
        return std::nullopt;
    }

    const Vec3 up{0.0f, 1.0f, 0.0f};
    const core::Quat tilt =
        core::slerp(core::Quat{}, core::rotation_between(up, spot->normal), planting.tilt);
    core::Quat turn =
        core::normalized(tilt * core::quat_from_axis_angle(up, number(3) * k_full_turn));
    if (turn.w < 0.0f) {
        turn = {-turn.x, -turn.y, -turn.z, -turn.w};
    }
    return Plant{.position = Vec3{world_x, spot->height, world_z} +
                             core::rotate(turn, up) * (planting.lift * size),
                 .scale = size,
                 .turn = turn,
                 .shade = 1.0f - planting.shade * number(4)};
}

class InstancedVegetation final : public vegetation::Vegetation {
public:
    core::Result<Grown> grow(const Planting& planting, const Ground& ground) override {
        if (auto checked = check(planting); !checked.has_value()) {
            return checked.error();
        }
        const auto squares = [&](float half) {
            return static_cast<std::int32_t>(std::ceil(half / planting.spacing));
        };
        const std::int32_t across = squares(planting.half_size.x);
        const std::int32_t along = squares(planting.half_size.y);
        const auto step = static_cast<std::int32_t>(
            std::clamp(std::round(k_cell_meters / planting.spacing), 1.0f, k_most_across));

        Grown grown;
        for (std::int32_t cell_z = -along; cell_z < along; cell_z += step) {
            for (std::int32_t cell_x = -across; cell_x < across; cell_x += step) {
                Cell cell{.first = static_cast<std::uint32_t>(grown.plants.size())};
                for (std::int32_t z = cell_z; z < std::min(cell_z + step, along); ++z) {
                    for (std::int32_t x = cell_x; x < std::min(cell_x + step, across); ++x) {
                        const std::optional<Plant> plant = plant_in(x, z, planting, ground);
                        if (!plant.has_value()) {
                            continue;
                        }
                        cell.smallest =
                            cell.count == 0 ? plant->scale : std::min(cell.smallest, plant->scale);
                        cell.largest =
                            cell.count == 0 ? plant->scale : std::max(cell.largest, plant->scale);
                        cell.around.add(plant->position);
                        grown.plants.push_back(*plant);
                        ++cell.count;
                    }
                }
                if (cell.count > 0) {
                    grown.cells.push_back(cell);
                }
            }
        }
        return grown;
    }
};

core::Result<std::unique_ptr<vegetation::Vegetation>> create(const core::Config& /*config*/) {
    return std::unique_ptr<vegetation::Vegetation>{std::make_unique<InstancedVegetation>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_vegetation_instanced(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<vegetation::Vegetation>{.name = "instanced", .create = &create});
}

} // namespace dream::modules
