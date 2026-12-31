#include "dream/runtime/plants.h"

#include "dream/core/log.h"
#include "dream/core/math/bounds.h"
#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/virtual_file_system.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <span>
#include <utility>

namespace dream::runtime {

using core::Mat4;
using core::Vec3;

// A model's triangles, in its own space.
struct Vegetation::Shape {
    std::vector<Vec3> corners;
};

namespace {

core::Result<void> read_plants(ComponentContext& context) {
    if (auto known = context.data.check_keys({"model", "size", "spacing", "ground", "keep_off",
                                              "scale", "lift", "tilt", "steepest", "lowest",
                                              "highest", "bare", "patch_size", "shade", "seed",
                                              "tint", "reach", "shadow_reach"});
        !known.has_value()) {
        return known;
    }
    const core::Result<std::string> path = context.data.text("model");
    if (!path.has_value()) {
        return path.error();
    }
    Plants plants;
    SettingReader read(context.data);
    read.vec2("size", plants.size);
    read.number("spacing", plants.spacing);
    if (context.data.has("ground")) {
        read.take([&] { return context.data.strings("ground"); }, plants.ground);
    }
    if (context.data.has("keep_off")) {
        read.take([&] { return context.data.strings("keep_off"); }, plants.keep_off);
    }
    read.vec2("scale", plants.scale);
    read.number("lift", plants.lift);
    read.number("tilt", plants.tilt);
    read.number("steepest", plants.steepest);
    read.number("lowest", plants.lowest);
    read.number("highest", plants.highest);
    read.number("bare", plants.bare);
    read.number("patch_size", plants.patch_size);
    read.number("shade", plants.shade);
    read.whole("seed", plants.seed);
    read.vec3("tint", plants.tint);
    read.number("reach", plants.reach);
    read.number("shadow_reach", plants.shadow_reach);
    const auto share = [](float value) { return value >= 0.0f && value <= 1.0f; };
    if (!(plants.size.x > 0.0f && plants.size.y > 0.0f) || !(plants.spacing > 0.0f)) {
        read.fail("'size' and 'spacing' must be above 0");
    }
    if (!(plants.scale.x > 0.0f && plants.scale.y >= plants.scale.x)) {
        read.fail("'scale' must be two numbers above 0, the smallest first");
    }
    if (!share(plants.tilt) || !share(plants.bare) || !share(plants.shade)) {
        read.fail("'tilt', 'bare' and 'shade' must be from 0 to 1");
    }
    if (!(plants.steepest >= 0.0f && plants.steepest <= 90.0f)) {
        read.fail("'steepest' must be from 0 to 90 degrees");
    }
    if (!(plants.patch_size > 0.0f) || !(plants.reach > 0.0f) || !(plants.shadow_reach >= 0.0f)) {
        read.fail("'patch_size' and 'reach' must be above 0, and 'shadow_reach' at least 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    core::Result<AssetRef<ModelAsset>> model = context.assets.load<ModelAsset>(path.value());
    if (!model.has_value()) {
        return model.error();
    }
    plants.model = std::move(model).value();
    context.world.registry().emplace_or_replace<Plants>(context.entity, std::move(plants));
    return {};
}

// The triangles that plants stand on, sorted into squares seen from above.
class TriangleGround final : public vegetation::Ground {
public:
    // Three corners each, in the world.
    explicit TriangleGround(std::vector<Vec3> corners) : m_corners(std::move(corners)) {
        for (const Vec3& corner : m_corners) {
            m_around.add(corner);
        }
        const std::size_t triangles = m_corners.size() / 3;
        const float wide = std::max(m_around.max.x - m_around.min.x, 1e-3f);
        const float deep = std::max(m_around.max.z - m_around.min.z, 1e-3f);
        // About as many squares as triangles, up to a million.
        const float area =
            wide * deep /
            static_cast<float>(std::clamp<std::size_t>(triangles, 1, std::size_t{1} << 20U));
        m_square = std::max({std::sqrt(area), wide / 1024.0f, deep / 1024.0f});
        m_across = static_cast<std::uint32_t>(wide / m_square) + 1;
        m_along = static_cast<std::uint32_t>(deep / m_square) + 1;

        // Counted, then placed.
        m_starts.assign(std::size_t{m_across} * m_along + 1, 0);
        const auto each_square = [&](std::size_t triangle, const auto& visit) {
            const std::array<Vec3, 3> of = {m_corners[triangle * 3], m_corners[triangle * 3 + 1],
                                            m_corners[triangle * 3 + 2]};
            const auto [low_x, high_x] = std::minmax({of[0].x, of[1].x, of[2].x});
            const auto [low_z, high_z] = std::minmax({of[0].z, of[1].z, of[2].z});
            for (std::uint32_t z = row(low_z); z <= row(high_z); ++z) {
                for (std::uint32_t x = column(low_x); x <= column(high_x); ++x) {
                    visit(std::size_t{z} * m_across + x);
                }
            }
        };
        for (std::size_t triangle = 0; triangle < triangles; ++triangle) {
            each_square(triangle, [&](std::size_t square) { ++m_starts[square + 1]; });
        }
        for (std::size_t square = 1; square < m_starts.size(); ++square) {
            m_starts[square] += m_starts[square - 1];
        }
        m_listed.resize(m_starts.back());
        std::vector<std::uint32_t> next(m_starts.begin(), m_starts.end() - 1);
        for (std::size_t triangle = 0; triangle < triangles; ++triangle) {
            each_square(triangle, [&](std::size_t square) {
                m_listed[next[square]++] = static_cast<std::uint32_t>(triangle);
            });
        }
    }

    std::optional<Spot> at(float x, float z) const override {
        if (m_corners.empty() || x < m_around.min.x || x > m_around.max.x || z < m_around.min.z ||
            z > m_around.max.z) {
            return std::nullopt;
        }
        std::optional<Spot> highest;
        const std::size_t square = std::size_t{row(z)} * m_across + column(x);
        for (std::uint32_t index = m_starts[square]; index < m_starts[square + 1]; ++index) {
            const std::size_t first = std::size_t{m_listed[index]} * 3;
            const Vec3 a = m_corners[first];
            const Vec3 to_b = m_corners[first + 1] - a;
            const Vec3 to_c = m_corners[first + 2] - a;
            const Vec3 normal = core::cross(to_b, to_c);
            // Only what faces up: seen from above, its corners go counter-clockwise.
            if (!(normal.y > 1e-12f)) {
                continue;
            }
            const float dx = x - a.x;
            const float dz = z - a.z;
            const float along_b = (dz * to_c.x - dx * to_c.z) / normal.y;
            const float along_c = (dx * to_b.z - dz * to_b.x) / normal.y;
            constexpr float k_edge = -1e-4f;
            if (along_b < k_edge || along_c < k_edge || along_b + along_c > 1.0f - k_edge) {
                continue;
            }
            const float height = a.y + along_b * to_b.y + along_c * to_c.y;
            if (!highest.has_value() || height > highest->height) {
                highest = Spot{.height = height, .normal = core::normalized(normal)};
            }
        }
        return highest;
    }

private:
    [[nodiscard]] std::uint32_t column(float x) const {
        return std::min(static_cast<std::uint32_t>(std::max(x - m_around.min.x, 0.0f) / m_square),
                        m_across - 1);
    }
    [[nodiscard]] std::uint32_t row(float z) const {
        return std::min(static_cast<std::uint32_t>(std::max(z - m_around.min.z, 0.0f) / m_square),
                        m_along - 1);
    }

    std::vector<Vec3> m_corners;
    core::Aabb m_around;
    float m_square = 1.0f;
    std::uint32_t m_across = 1;
    std::uint32_t m_along = 1;
    std::vector<std::uint32_t> m_starts;
    std::vector<std::uint32_t> m_listed;
};

class LevelGround final : public vegetation::Ground {
public:
    explicit LevelGround(float height) : m_height(height) {}
    std::optional<Spot> at(float /*x*/, float /*z*/) const override {
        return Spot{.height = m_height};
    }

private:
    float m_height;
};

// How far a model reaches from its origin, with what its shaders move.
float reach_of(const ModelAsset& model) {
    float reach = 0.0f;
    for (const ModelPart& part : model.parts) {
        const float moves = part.material < model.material_shaders.size()
                                ? model.material_shaders[part.material].moves
                                : 0.0f;
        if (part.bounds.empty()) {
            continue;
        }
        const Vec3 far{std::max(std::abs(part.bounds.min.x), std::abs(part.bounds.max.x)),
                       std::max(std::abs(part.bounds.min.y), std::abs(part.bounds.max.y)),
                       std::max(std::abs(part.bounds.min.z), std::abs(part.bounds.max.z))};
        reach = std::max(reach, core::length(far) + moves);
    }
    return reach;
}

} // namespace

Vegetation::Vegetation() = default;
Vegetation::~Vegetation() = default;

core::Result<void> Vegetation::initialize(App& app) {
    auto module = app.create_module<vegetation::Vegetation>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> Vegetation::initialize(App& app,
                                          std::unique_ptr<vegetation::Vegetation> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Vegetation needs a module"};
    }
    m_module = std::move(module);
    m_device = app.device();
    m_files = &app.files();

    using core::FieldInfo;
    using core::FieldKind;
    const auto number = [](const char* name, double fallback, float lowest, float highest,
                           const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = core::ConfigValue{fallback},
                         .minimum = lowest,
                         .maximum = highest,
                         .help = help};
    };
    const auto pair = [](const char* name, double x, double y, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Vec2,
                         .fallback = core::ConfigValue{std::vector<double>{x, y}},
                         .help = help};
    };
    app.scenes().register_component(
        "plants", &read_plants,
        {FieldInfo{.name = "model",
                   .kind = FieldKind::Asset,
                   .fallback = std::string(),
                   .help = "A .glb model, drawn thousands of times"},
         pair("size", 20.0, 20.0, "The area around the entity, in meters along X and Z"),
         number("spacing", 1.0, 0.05f, 50.0f, "Meters from one to the next, on average"),
         pair("scale", 0.8, 1.2, "The smallest and the largest"),
         number("lift", 0.0, -5.0f, 20.0f, "Meters over the ground, for one of scale 1"),
         number("tilt", 0.0, 0.0f, 1.0f, "0 stands upright, 1 square to the ground"),
         number("steepest", 40.0, 0.0f, 90.0f,
                "None grows on ground steeper than this, in degrees"),
         number("lowest", -1000.0, -1000.0f, 1000.0f, "None grows lower, such as under water"),
         number("highest", 1000.0, -1000.0f, 1000.0f, "None grows higher"),
         number("bare", 0.0, 0.0f, 1.0f, "How much of the area has none"),
         number("patch_size", 6.0, 0.5f, 100.0f, "How wide bare patches are, in meters"),
         number("shade", 0.2, 0.0f, 1.0f, "How much darker the darkest is"),
         FieldInfo{.name = "seed",
                   .kind = FieldKind::Integer,
                   .fallback = std::int64_t{1},
                   .help = "Another number gives other plants"},
         FieldInfo{.name = "tint",
                   .kind = FieldKind::Color,
                   .fallback = core::ConfigValue{std::vector<double>{1.0, 1.0, 1.0}}},
         number("reach", 80.0, 1.0f, 1000.0f, "How far from the camera they are drawn, in meters"),
         number("shadow_reach", 25.0, 0.0f, 1000.0f, "How far from it they cast shadows")});
    return {};
}

const Vegetation::Shape* Vegetation::shape_of(const std::string& path) {
    const auto [found, added] = m_shapes.try_emplace(path);
    if (!added) {
        return found->second.get();
    }
    const auto file = m_files->read_on_any_thread(path);
    if (!file.has_value()) {
        DREAM_LOG_WARNING("Plants can't stand on '{}': {}", path, file.error().message);
        return nullptr;
    }
    const std::string folder = path.substr(0, path.rfind('/') + 1);
    const core::Result<ModelData> data = parse_glb(
        file.value(), [&](std::string_view relative) -> core::Result<std::vector<std::byte>> {
            auto image = m_files->read_on_any_thread(folder + std::string(relative));
            if (!image.has_value() && !relative.ends_with(".ktx2")) {
                return m_files->read_on_any_thread(
                    cooked_texture_path(folder + std::string(relative)));
            }
            return image;
        });
    if (!data.has_value()) {
        DREAM_LOG_WARNING("Plants can't stand on '{}': {}", path, data.error().message);
        return nullptr;
    }
    auto shape = std::make_unique<Shape>();
    for (const ModelPart& part : data.value().parts) {
        // What a skeleton moves is no ground.
        if (part.skin >= 0) {
            continue;
        }
        for (std::uint32_t index = 0; index < part.index_count; ++index) {
            shape->corners.push_back(
                data.value().vertices[data.value().indices[part.first_index + index]].position);
        }
    }
    found->second = std::move(shape);
    return found->second.get();
}

core::Result<std::shared_ptr<const GrownPlants>> Vegetation::grow(const World& world, Entity entity,
                                                                  const Plants& plants) {
    DREAM_PROFILE_ZONE("Grow plants");
    const Registry& registry = world.registry();
    const Mat4& place = registry.get<const WorldTransform>(entity).matrix;
    const auto& x = place.columns[0];

    vegetation::Planting planting{.middle = core::transform_point(place, Vec3{}),
                                  .half_size = plants.size * 0.5f,
                                  .turn = std::atan2(-x.z, x.x),
                                  .spacing = plants.spacing,
                                  .smallest = plants.scale.x,
                                  .largest = plants.scale.y,
                                  .lift = plants.lift,
                                  .tilt = plants.tilt,
                                  .steepest = core::radians(plants.steepest),
                                  .lowest = plants.lowest,
                                  .highest = plants.highest,
                                  .bare = plants.bare,
                                  .patch_size = plants.patch_size,
                                  .shade = plants.shade,
                                  .seed = plants.seed,
                                  .keep_off = {}};

    const auto named = [&](const std::string& name) -> const MeshRenderer* {
        const Entity found = world.find(name);
        const MeshRenderer* const mesh =
            found == k_no_entity ? nullptr : registry.try_get<const MeshRenderer>(found);
        if (mesh == nullptr || mesh->model == nullptr) {
            DREAM_LOG_WARNING("Plants name '{}', which is no entity with a model", name);
            return nullptr;
        }
        return mesh;
    };
    std::vector<core::Aabb> boxes;
    for (const std::string& name : plants.keep_off) {
        const MeshRenderer* const mesh = named(name);
        if (mesh == nullptr) {
            continue;
        }
        core::Aabb box;
        for (const ModelPart& part : mesh->model->parts) {
            if (!part.bounds.empty()) {
                box.add(part.bounds.min);
                box.add(part.bounds.max);
            }
        }
        boxes.push_back(
            core::transformed(registry.get<const WorldTransform>(world.find(name)).matrix, box));
    }
    planting.keep_off = boxes;

    std::vector<Vec3> corners;
    for (const std::string& name : plants.ground) {
        const MeshRenderer* const mesh = named(name);
        const Shape* const shape = mesh == nullptr ? nullptr : shape_of(mesh->model->path);
        if (shape == nullptr) {
            continue;
        }
        const Mat4& to_world = registry.get<const WorldTransform>(world.find(name)).matrix;
        const bool mirrored =
            core::dot(core::cross(core::transform_direction(to_world, {1.0f, 0.0f, 0.0f}),
                                  core::transform_direction(to_world, {0.0f, 1.0f, 0.0f})),
                      core::transform_direction(to_world, {0.0f, 0.0f, 1.0f})) < 0.0f;
        for (std::size_t first = 0; first + 2 < shape->corners.size(); first += 3) {
            corners.push_back(core::transform_point(to_world, shape->corners[first]));
            corners.push_back(
                core::transform_point(to_world, shape->corners[first + (mirrored ? 2 : 1)]));
            corners.push_back(
                core::transform_point(to_world, shape->corners[first + (mirrored ? 1 : 2)]));
        }
    }
    std::unique_ptr<vegetation::Ground> ground;
    if (plants.ground.empty()) {
        ground = std::make_unique<LevelGround>(planting.middle.y);
    } else {
        ground = std::make_unique<TriangleGround>(std::move(corners));
    }
    core::Result<vegetation::Grown> grown = m_module->grow(planting, *ground);
    if (!grown.has_value()) {
        return grown.error();
    }

    auto kept = std::make_shared<GrownPlants>();
    kept->copies.reserve(grown.value().plants.size());
    for (const vegetation::Plant& plant : grown.value().plants) {
        kept->copies.push_back({.position = plant.position,
                                .scale = plant.scale,
                                .turn = {plant.turn.x, plant.turn.y, plant.turn.z},
                                .shade = plant.shade});
    }
    const float reach = plants.model == nullptr ? 0.0f : reach_of(*plants.model);
    for (const vegetation::Cell& cell : grown.value().cells) {
        const float around = reach * cell.largest;
        const Vec3 room{around, around, around};
        kept->cells.push_back({.first = cell.first,
                               .count = cell.count,
                               .bounds = {cell.around.min - room, cell.around.max + room},
                               .smallest_scale = cell.smallest,
                               .largest_scale = cell.largest});
    }
    if (m_device != nullptr && m_device->supports_compute() && !kept->copies.empty()) {
        const core::Result<rhi::BufferHandle> buffer = m_device->create_buffer(
            rhi::BufferUsage::Storage, std::as_bytes(std::span(kept->copies)));
        if (!buffer.has_value()) {
            return buffer.error();
        }
        kept->buffer.emplace(*m_device, buffer.value());
    }
    return std::shared_ptr<const GrownPlants>(std::move(kept));
}

void Vegetation::update(World& world) {
    m_count = 0;
    if (m_module == nullptr) {
        return;
    }
    for (const auto [entity, plants] : world.registry().view<Plants>().each()) {
        if (plants.grown == nullptr) {
            core::Result<std::shared_ptr<const GrownPlants>> grown = grow(world, entity, plants);
            if (!grown.has_value()) {
                DREAM_LOG_ERROR("Plants can't grow: {}", grown.error().message);
                // None, so that it isn't tried in every frame.
                plants.grown = std::make_shared<const GrownPlants>();
                continue;
            }
            plants.grown = std::move(grown).value();
        }
        m_count += plants.grown->copies.size();
    }
}

void Vegetation::grow_again(World& world, Entity entity) {
    if (Plants* const plants = world.registry().try_get<Plants>(entity)) {
        plants->grown.reset();
    }
}

void Vegetation::grow_again(World& world) {
    for (const auto [entity, plants] : world.registry().view<Plants>().each()) {
        plants.grown.reset();
    }
}

} // namespace dream::runtime
