#include "dream/runtime/water.h"

#include "dream/core/log.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Vec2;
using core::Vec3;

core::Result<void> read_water(ComponentContext& context) {
    if (auto known = context.data.check_keys({"size", "round", "color", "clarity", "roughness",
                                              "waves", "wave_length", "direction", "follows_wind",
                                              "refraction", "foam"});
        !known.has_value()) {
        return known;
    }
    Water water;
    SettingReader read(context.data);
    read.vec2("size", water.size);
    read.flag("round", water.round);
    read.vec3("color", water.color);
    read.number("clarity", water.clarity);
    read.number("roughness", water.roughness);
    read.number("waves", water.waves);
    read.number("wave_length", water.wave_length);
    read.vec3("direction", water.direction);
    read.flag("follows_wind", water.follows_wind);
    read.number("refraction", water.refraction);
    read.number("foam", water.foam);
    if (!(water.size.x > 0.0f && water.size.y > 0.0f) || !(water.clarity > 0.0f) ||
        !(water.wave_length > 0.0f)) {
        read.fail("'size', 'clarity' and 'wave_length' must be above 0");
    }
    if (!(water.waves >= 0.0f) || !(water.refraction >= 0.0f) || !(water.foam >= 0.0f)) {
        read.fail("'waves', 'refraction' and 'foam' can't be below 0");
    }
    if (!(water.roughness >= 0.0f && water.roughness <= 1.0f)) {
        read.fail("'roughness' must be from 0 to 1");
    }
    if (!(water.color.x >= 0.0f && water.color.y >= 0.0f && water.color.z >= 0.0f)) {
        read.fail("'color' can't be below 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Water>(context.entity, std::move(water));
    return {};
}

core::Result<void> read_floats(ComponentContext& context) {
    if (auto known = context.data.check_keys({"over", "size"}); !known.has_value()) {
        return known;
    }
    Floats floats;
    SettingReader read(context.data);
    read.number("over", floats.over);
    read.vec2("size", floats.size);
    if (!(floats.size.x > 0.0f && floats.size.y > 0.0f)) {
        read.fail("'size' must be above 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Floats>(context.entity, floats);
    return {};
}

core::Result<std::shared_ptr<const FlatWater>> make_flat(rhi::Device& device) {
    std::vector<ModelVertex> vertices;
    std::vector<std::uint32_t> indices;
    const auto add = [&](float x, float z) {
        vertices.push_back({.position = {x, 0.0f, z},
                            .normal = {0.0f, 1.0f, 0.0f},
                            .uv = {x * 0.5f + 0.5f, z * 0.5f + 0.5f},
                            .tangent = {1.0f, 0.0f, 0.0f, 1.0f}});
    };
    add(-1.0f, -1.0f);
    add(-1.0f, 1.0f);
    add(1.0f, 1.0f);
    add(1.0f, -1.0f);
    indices = {0, 1, 2, 0, 2, 3};
    constexpr std::uint32_t k_sides = 64;
    add(0.0f, 0.0f);
    for (std::uint32_t side = 0; side < k_sides; ++side) {
        const float turn =
            static_cast<float>(side) / static_cast<float>(k_sides) * water::k_full_turn;
        add(std::sin(turn), std::cos(turn));
        indices.insert(indices.end(), {4, 5 + side, 5 + (side + 1) % k_sides});
    }
    const core::Result<rhi::BufferHandle> points =
        device.create_buffer(rhi::BufferUsage::Vertex, std::as_bytes(std::span(vertices)));
    if (!points.has_value()) {
        return points.error();
    }
    GpuBuffer kept(device, points.value());
    const core::Result<rhi::BufferHandle> order =
        device.create_buffer(rhi::BufferUsage::Index, std::as_bytes(std::span(indices)));
    if (!order.has_value()) {
        return order.error();
    }
    return std::shared_ptr<const FlatWater>(
        new FlatWater{.vertices = std::move(kept),
                      .indices = GpuBuffer(device, order.value()),
                      .square_indices = 6,
                      .circle_indices = k_sides * 3});
}

} // namespace

Waters::Waters() = default;
Waters::~Waters() = default;

core::Result<void> Waters::initialize(App& app) {
    auto module = app.create_module<water::Waves>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> Waters::initialize(App& app, std::unique_ptr<water::Waves> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Waters needs a module"};
    }
    m_module = std::move(module);
    m_failed = false;
    if (app.device() != nullptr) {
        auto flat = make_flat(*app.device());
        if (!flat.has_value()) {
            return flat.error();
        }
        m_flat = std::move(flat).value();
    }

    using core::FieldInfo;
    using core::FieldKind;
    const auto number = [](const char* name, double fallback, float highest, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = core::ConfigValue{fallback},
                         .minimum = 0.0f,
                         .maximum = highest,
                         .help = help};
    };
    app.scenes().register_component(
        "water", &read_water,
        {FieldInfo{.name = "size",
                   .kind = FieldKind::Vec2,
                   .fallback = core::ConfigValue{std::vector<double>{20.0, 20.0}},
                   .help = "In meters along X and Z"},
         FieldInfo{.name = "round",
                   .kind = FieldKind::Flag,
                   .fallback = core::ConfigValue{false},
                   .help = "Fills the ellipse inside its size"},
         FieldInfo{.name = "color",
                   .kind = FieldKind::Color,
                   .fallback = core::ConfigValue{std::vector<double>{0.02, 0.1, 0.11}},
                   .help = "What it looks like where it is deep"},
         number("clarity", 4.0, 100.0f, "How many meters one sees through it"),
         number("roughness", 0.05, 1.0f, "More spreads what it mirrors"),
         number("waves", 0.15, 5.0f, "From the lowest trough to the highest crest, in meters"),
         number("wave_length", 6.0, 200.0f, "The longest wave's, in meters"),
         FieldInfo{.name = "direction",
                   .kind = FieldKind::Vec3,
                   .fallback = core::ConfigValue{std::vector<double>{1.0, 0.0, 0.0}},
                   .help = "Where waves go, without a wind"},
         FieldInfo{.name = "follows_wind",
                   .kind = FieldKind::Flag,
                   .fallback = core::ConfigValue{true},
                   .help = "Has the scene's wind choose where waves go, and how high they are"},
         number("refraction", 1.0, 5.0f, "How much waves bend what is seen through them"),
         number("foam", 0.3, 5.0f, "How deep the water is where foam ends, in meters")});
    app.scenes().register_component(
        "floats", &read_floats,
        {FieldInfo{.name = "over",
                   .kind = FieldKind::Number,
                   .fallback = core::ConfigValue{0.0},
                   .minimum = -10.0f,
                   .maximum = 10.0f,
                   .help = "Meters that its origin is over the water"},
         FieldInfo{.name = "size",
                   .kind = FieldKind::Vec2,
                   .fallback = core::ConfigValue{std::vector<double>{1.0, 1.0}},
                   .help = "How wide and long it is, in meters"}});
    return {};
}

void Waters::update(World& world, double seconds, bool carry) {
    if (m_module == nullptr || m_failed) {
        return;
    }
    DREAM_PROFILE_ZONE("Move the water");
    Registry& registry = world.registry();
    const Entity breeze = registry.view<const Wind>().front();
    for (const auto [entity, water] : registry.view<Water>().each()) {
        water::Weather weather{.way = {water.direction.x, water.direction.z},
                               .height = water.waves,
                               .longest = water.wave_length};
        if (water.follows_wind && breeze != k_no_entity) {
            const Wind& wind = registry.get<const Wind>(breeze);
            weather.way = {wind.direction.x, wind.direction.z};
            weather.height *= std::max(wind.strength, 0.0f);
        }
        core::Result<std::vector<water::Wave>> raised = m_module->raise(weather);
        if (!raised.has_value()) {
            DREAM_LOG_ERROR("Water can't have waves: {}", raised.error().message);
            m_failed = true;
            return;
        }
        water.raised = std::move(raised).value();
        water.seconds = seconds;
        water.flat = m_flat;
    }
    if (!carry) {
        return;
    }

    for (const auto [entity, floats, transform] : registry.view<const Floats, Transform>().each()) {
        // Where the water is at its sides, across and along it as it is turned.
        const Vec3 forward = core::rotate(transform.rotation, Vec3{0.0f, 0.0f, 1.0f});
        const float around = std::atan2(forward.x, forward.z);
        const Vec3 along{std::sin(around), 0.0f, std::cos(around)};
        const Vec3 across{along.z, 0.0f, -along.x};
        const Vec3 middle = transform.position;
        const auto height = [&](Vec3 way, float far) {
            const std::optional<Spot> spot = at(world, middle + way * far);
            return spot.has_value() ? std::optional(spot->height) : std::nullopt;
        };
        const std::optional<Spot> here = at(world, middle);
        if (!here.has_value()) {
            continue;
        }
        const float half_wide = floats.size.x * 0.5f;
        const float half_long = floats.size.y * 0.5f;
        const float right = height(across, half_wide).value_or(here->height);
        const float left = height(across, -half_wide).value_or(here->height);
        const float front = height(along, half_long).value_or(here->height);
        const float back = height(along, -half_long).value_or(here->height);
        const Vec3 rise =
            across * ((right - left) / floats.size.x) + along * ((front - back) / floats.size.y);
        const Vec3 up = core::normalized(Vec3{-rise.x, 1.0f, -rise.z});
        transform.position.y =
            (here->height * 2.0f + right + left + front + back) / 6.0f + floats.over;
        transform.rotation =
            core::normalized(core::rotation_between(Vec3{0.0f, 1.0f, 0.0f}, up) *
                             core::quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, around));
    }
}

std::optional<Waters::Spot> Waters::at(const World& world, Vec3 place) {
    std::optional<Spot> highest;
    for (const auto [entity, at, water] :
         world.registry().view<const WorldTransform, const Water>().each()) {
        const Vec3 middle = core::transform_point(at.matrix, Vec3{});
        const Vec3 off = place - middle;
        const Vec3 across =
            core::normalized(Vec3{at.matrix.columns[0].x, 0.0f, at.matrix.columns[0].z});
        const Vec2 share{(off.x * across.x + off.z * across.z) / (water.size.x * 0.5f),
                         (off.z * across.x - off.x * across.z) / (water.size.y * 0.5f)};
        const bool inside = water.round ? share.x * share.x + share.y * share.y <= 1.0f
                                        : std::abs(share.x) <= 1.0f && std::abs(share.y) <= 1.0f;
        if (!inside) {
            continue;
        }
        const water::Spot spot = water::spot_at(water.raised, place.x, place.z, water.seconds);
        const float height = middle.y + spot.height;
        if (!highest.has_value() || height > highest->height) {
            highest = Spot{.height = height,
                           .normal = spot.normal,
                           .depth = height - place.y,
                           .water = entity};
        }
    }
    return highest;
}

} // namespace dream::runtime
