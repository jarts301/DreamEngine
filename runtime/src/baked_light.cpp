#include "dream/runtime/baked_light.h"

#include "dream/core/log.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <utility>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Vec3;
using core::Vec4;

static_assert(std::endian::native == std::endian::little, ".light files are little-endian");

// How a .light file starts. The texels follow.
struct Header {
    std::array<char, 8> magic{'D', 'R', 'M', 'L', 'I', 'G', 'H', 'T'};
    std::uint32_t version = 1;
    std::array<std::uint32_t, 3> points{};
    std::uint32_t picture = 0;
    std::array<float, 3> half_size{};
    float inset = 0.0f;
    std::array<float, 3> eye{};
};
static_assert(sizeof(Header) == 56);

// As many as a renderer may take, and far more than a room has use for.
constexpr std::uint32_t k_most_points = 1024;

core::Error file_error(std::string_view why) {
    return core::Error{core::ErrorCode::InvalidArgument, std::format("Not a .light file: {}", why)};
}

core::Result<void> read_component(ComponentContext& context) {
    if (auto known = context.data.check_keys(
            {"map", "size", "spacing", "fade", "brightness", "reflections", "reflection_from"});
        !known.has_value()) {
        return known;
    }
    BakedLight light;
    SettingReader read(context.data);
    read.take([&] { return context.data.text("map"); }, light.file);
    read.vec3("size", light.size);
    read.number("spacing", light.spacing);
    read.number("fade", light.fade);
    read.number("brightness", light.brightness);
    read.flag("reflections", light.reflections);
    read.vec3("reflection_from", light.reflection_from);
    if (!(light.size.x > 0.0f && light.size.y > 0.0f && light.size.z > 0.0f)) {
        read.fail("'size' must be above 0 each way");
    }
    if (!(light.spacing >= 0.05f && light.spacing <= 100.0f)) {
        read.fail("'spacing' must be from 0.05 to 100 meters");
    }
    if (!(light.fade >= 0.0f && light.fade <= 100.0f) || !(light.brightness >= 0.0f)) {
        read.fail("'fade' must be from 0 to 100 meters, and 'brightness' not below 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    core::Result<AssetRef<BakedLightAsset>> map = context.assets.load<BakedLightAsset>(light.file);
    if (map.has_value()) {
        light.map = std::move(map).value();
    } else if (map.error().code == core::ErrorCode::NotFound) {
        // As it is until the first baking, which needs the scene.
        DREAM_LOG_WARNING("A room has no light in '{}' yet: bake it with the editor or LightBaking",
                          light.file);
    } else {
        return map.error();
    }
    context.world.registry().emplace_or_replace<BakedLight>(context.entity, std::move(light));
    return {};
}

} // namespace

Mat4 room_to_world(const Mat4& entity) noexcept {
    Mat4 room = entity;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const Vec4 column = entity.columns[axis];
        const float length =
            std::sqrt(column.x * column.x + column.y * column.y + column.z * column.z);
        if (length > 0.0f) {
            room.columns[axis] = {column.x / length, column.y / length, column.z / length, 0.0f};
        }
    }
    return room;
}

std::vector<std::byte> write_baked_light(const BakedLightAsset& light) {
    const Header header{.points = light.room.points,
                        .picture = light.room.picture ? 1u : 0u,
                        .half_size = {light.half_size.x, light.half_size.y, light.half_size.z},
                        .inset = light.inset,
                        .eye = {light.eye.x, light.eye.y, light.eye.z}};
    std::vector<std::byte> file(sizeof(Header));
    std::memcpy(file.data(), &header, sizeof(Header));
    if (light.room.texels != nullptr) {
        file.insert(file.end(), light.room.texels->begin(), light.room.texels->end());
    }
    return file;
}

core::Result<BakedLightAsset> read_baked_light(std::span<const std::byte> file) {
    Header header;
    if (file.size() < sizeof(Header)) {
        return file_error("it ends early");
    }
    std::memcpy(&header, file.data(), sizeof(Header));
    if (header.magic != Header{}.magic) {
        return file_error("it starts otherwise");
    }
    if (header.version != Header{}.version) {
        return file_error(std::format("its version is {}, not {}: bake the light again",
                                      header.version, Header{}.version));
    }
    bool none = true;
    bool some = true;
    for (const std::uint32_t count : header.points) {
        none = none && count == 0;
        some = some && count >= 2 && count <= k_most_points;
    }
    if (!(none || some) || header.picture > 1) {
        return file_error("its points make no grid");
    }
    // At most 2^30 points, so these fit.
    const std::uint64_t points =
        std::uint64_t{header.points[0]} * header.points[1] * header.points[2];
    const std::uint64_t rows = (points + renderer::k_baked_points_across - 1) /
                                   renderer::k_baked_points_across * renderer::k_baked_point_rows +
                               (header.picture != 0 ? renderer::k_baked_picture_rows : 0);
    const std::uint64_t bytes = rows * renderer::k_baked_width * renderer::k_baked_texel_bytes;
    if (rows == 0 || file.size() - sizeof(Header) != bytes) {
        return file_error("it has another size than its points take");
    }
    const auto finite = [](const std::array<float, 3>& v, float above) {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && v[0] > above &&
               v[1] > above && v[2] > above;
    };
    if (!finite(header.half_size, 0.0f) || !finite(header.eye, -1e9f) ||
        !(header.inset >= 0.0f && header.inset < 1e6f)) {
        return file_error("its room has no size");
    }
    const std::span<const std::byte> texels = file.subspan(sizeof(Header));
    return BakedLightAsset{
        .room = {.points = header.points,
                 .picture = header.picture != 0,
                 .texels =
                     std::make_shared<const std::vector<std::byte>>(texels.begin(), texels.end())},
        .half_size = {header.half_size[0], header.half_size[1], header.half_size[2]},
        .inset = header.inset,
        .eye = {header.eye[0], header.eye[1], header.eye[2]}};
}

void register_baked_light(SceneLoader& scenes, AssetManager& assets) {
    assets.register_background_loader<BakedLightAsset>(
        [](AssetPrepareContext& context) -> core::Result<AssetFinisher<BakedLightAsset>> {
            const auto file = context.files.read(context.path);
            if (!file.has_value()) {
                return file.error();
            }
            core::Result<BakedLightAsset> light = read_baked_light(file.value());
            if (!light.has_value()) {
                return core::Error{light.error().code,
                                   std::format("'{}': {}", context.path, light.error().message)};
            }
            return AssetFinisher<BakedLightAsset>(
                [light = std::move(light).value()](
                    AssetLoadContext&) -> core::Result<std::optional<BakedLightAsset>> {
                    return std::optional<BakedLightAsset>(light);
                });
        });

    using core::FieldInfo;
    using core::FieldKind;
    const auto vec3 = [](double x, double y, double z) {
        return core::ConfigValue{std::vector<double>{x, y, z}};
    };
    scenes.register_component(
        "baked_light", &read_component,
        {FieldInfo{.name = "map",
                   .kind = FieldKind::Asset,
                   .fallback = std::string(),
                   .help = "Where baking keeps the light, such as assets:/light/hall.light"},
         FieldInfo{.name = "size",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(8, 4, 8),
                   .help = "The room's, from wall to wall, in meters"},
         FieldInfo{.name = "spacing",
                   .kind = FieldKind::Number,
                   .fallback = 1.0,
                   .minimum = 0.25f,
                   .maximum = 5.0f,
                   .help = "Meters from one point where light is kept to the next"},
         FieldInfo{.name = "fade",
                   .kind = FieldKind::Number,
                   .fallback = 0.25,
                   .minimum = 0.0f,
                   .maximum = 5.0f,
                   .help = "How far outside the room its light still shows, in meters"},
         FieldInfo{.name = "brightness",
                   .kind = FieldKind::Number,
                   .fallback = 1.0,
                   .minimum = 0.0f,
                   .maximum = 5.0f},
         FieldInfo{.name = "reflections",
                   .kind = FieldKind::Flag,
                   .fallback = true,
                   .help = "Whether a picture of the room is kept for smooth things to mirror"},
         FieldInfo{.name = "reflection_from",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(0, 0, 0),
                   .help = "Where that picture is seen from, from the room's middle"}});
}

} // namespace dream::runtime
