#include "dream/runtime/renderer.h"

#include "dream/core/assert.h"
#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/environment.h"
#include "dream/runtime/faces.h"
#include "dream/runtime/particles.h"
#include "dream/runtime/plants.h"
#include "dream/runtime/sight.h"
#include "dream/runtime/sprites.h"
#include "dream/runtime/texture.h"
#include "dream/runtime/tile_map_files.h"
#include "dream/runtime/water.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Vec3;
using core::Vec4;

Vec4 multiply(Vec4 a, Vec4 b) {
    return Vec4{a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w};
}

Vec4 extend(Vec3 v, float w) {
    return Vec4{v.x, v.y, v.z, w};
}

core::Result<void> read_mesh(ComponentContext& context);
core::Result<void> read_camera(ComponentContext& context);
core::Result<void> read_directional_light(ComponentContext& context);
core::Result<void> read_fog(ComponentContext& context);
core::Result<void> read_wind(ComponentContext& context);
core::Result<void> read_point_light(ComponentContext& context);
core::Result<void> read_spot_light(ComponentContext& context);
core::Result<void> read_decal(ComponentContext& context);
core::Result<void> read_fog_patch(ComponentContext& context);
core::Result<void> read_color_grading(ComponentContext& context);

// What a decal and a fog patch fill, before they are placed and scaled.
constexpr core::Aabb k_unit_box{{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}};

// The renderer's components, with their fields described for tools (ADR 0046).
void register_components(SceneLoader& scenes) {
    using core::FieldInfo;
    using core::FieldKind;
    const auto vec3 = [](double x, double y, double z) {
        return core::ConfigValue{std::vector<double>{x, y, z}};
    };
    const FieldInfo color{.name = "color", .kind = FieldKind::Color, .fallback = vec3(1, 1, 1)};
    const FieldInfo casts_shadows{
        .name = "casts_shadows", .kind = FieldKind::Flag, .fallback = true};
    scenes.register_component(
        "mesh", &read_mesh,
        {FieldInfo{.name = "model",
                   .kind = FieldKind::Asset,
                   .fallback = std::string(),
                   .help = "A .glb model, such as assets:/models/crate.glb"},
         FieldInfo{.name = "tint", .kind = FieldKind::Color, .fallback = vec3(1, 1, 1)},
         casts_shadows,
         FieldInfo{.name = "entity_values",
                   .kind = FieldKind::Vec2,
                   .fallback = std::vector<double>{0.0, 0.0},
                   .help = "Two numbers for the game's material shaders to read"},
         FieldInfo{.name = "more_entity_values",
                   .kind = FieldKind::Vec2,
                   .fallback = std::vector<double>{0.0, 0.0},
                   .help = "Two more numbers for the game's material shaders to read"},
         FieldInfo{.name = "takes_decals",
                   .kind = FieldKind::Flag,
                   .fallback = true,
                   .help = "Whether decals show on it"},
         FieldInfo{.name = "in_baked_light",
                   .kind = FieldKind::Flag,
                   .fallback = true,
                   .help = "Whether light is baked with it in place; off for what moves"}});
    scenes.register_component(
        "camera", &read_camera,
        {FieldInfo{.name = "vertical_fov",
                   .kind = FieldKind::Number,
                   .fallback = 60.0,
                   .minimum = 5.0f,
                   .maximum = 170.0f,
                   .help = "Degrees"},
         FieldInfo{.name = "target",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(0, 0, 0),
                   .help = "A point to look at; without one, it looks along its -Z axis"},
         FieldInfo{.name = "priority",
                   .kind = FieldKind::Integer,
                   .fallback = std::int64_t{0},
                   .help = "The camera with the highest priority draws the scene"}});
    scenes.register_component(
        "directional_light", &read_directional_light,
        {FieldInfo{.name = "direction", .kind = FieldKind::Vec3, .fallback = vec3(-0.4, -1, -0.5)},
         color,
         FieldInfo{.name = "intensity",
                   .kind = FieldKind::Number,
                   .fallback = 1.3,
                   .minimum = 0.0f,
                   .maximum = 10.0f},
         FieldInfo{.name = "ambient",
                   .kind = FieldKind::Number,
                   .fallback = 0.3,
                   .minimum = 0.0f,
                   .maximum = 2.0f},
         casts_shadows});
    scenes.register_component(
        "fog", &read_fog,
        {FieldInfo{.name = "color", .kind = FieldKind::Color, .fallback = vec3(0.75, 0.82, 0.9)},
         FieldInfo{.name = "density",
                   .kind = FieldKind::Number,
                   .fallback = 0.03,
                   .minimum = 0.0f,
                   .maximum = 1.0f,
                   .help = "How much it thickens with each meter"},
         FieldInfo{.name = "start",
                   .kind = FieldKind::Number,
                   .fallback = 0.0,
                   .minimum = 0.0f,
                   .maximum = 200.0f,
                   .help = "Meters from the camera that stay clear"},
         FieldInfo{.name = "height",
                   .kind = FieldKind::Number,
                   .fallback = 0.0,
                   .minimum = -100.0f,
                   .maximum = 100.0f,
                   .help = "The height where its density is as given"},
         FieldInfo{.name = "falloff",
                   .kind = FieldKind::Number,
                   .fallback = 0.0,
                   .minimum = 0.0f,
                   .maximum = 5.0f,
                   .help = "How fast it thins with height; 0 is the same everywhere"},
         FieldInfo{.name = "most",
                   .kind = FieldKind::Number,
                   .fallback = 1.0,
                   .minimum = 0.0f,
                   .maximum = 1.0f,
                   .help = "The most it hides"},
         FieldInfo{.name = "sky",
                   .kind = FieldKind::Number,
                   .fallback = 0.5,
                   .minimum = 0.0f,
                   .maximum = 1.0f,
                   .help = "How much of it covers the sky overhead"},
         FieldInfo{.name = "sun_color",
                   .kind = FieldKind::Color,
                   .fallback = vec3(0, 0, 0),
                   .help = "Added to its color toward the sun"},
         FieldInfo{.name = "scattering",
                   .kind = FieldKind::Number,
                   .fallback = 0.0,
                   .minimum = 0.0f,
                   .maximum = 4.0f,
                   .help = "How much of the lights' light shows in it, with forward_hd"},
         FieldInfo{.name = "forwardness",
                   .kind = FieldKind::Number,
                   .fallback = 0.4,
                   .minimum = -0.9f,
                   .maximum = 0.9f,
                   .help = "0 shows alike from all sides, near 1 mostly toward the light"},
         FieldInfo{.name = "reach",
                   .kind = FieldKind::Number,
                   .fallback = 64.0,
                   .minimum = 1.0f,
                   .maximum = 500.0f,
                   .help = "Meters from the camera that light shows in it"},
         FieldInfo{.name = "patchiness",
                   .kind = FieldKind::Number,
                   .fallback = 0.0,
                   .minimum = 0.0f,
                   .maximum = 1.0f,
                   .help = "How much it gathers in patches, with forward_hd"},
         FieldInfo{.name = "patch_size",
                   .kind = FieldKind::Number,
                   .fallback = 6.0,
                   .minimum = 0.1f,
                   .maximum = 100.0f,
                   .help = "How wide its patches are, in meters"},
         FieldInfo{.name = "drift",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(0, 0, 0),
                   .help = "How its patches move, in meters each second"}});
    scenes.register_component("fog_patch", &read_fog_patch,
                              {FieldInfo{.name = "size",
                                         .kind = FieldKind::Vec3,
                                         .fallback = vec3(4, 2, 4),
                                         .help = "In meters, before the entity's scale"},
                               FieldInfo{.name = "round",
                                         .kind = FieldKind::Flag,
                                         .fallback = true,
                                         .help = "A ball that fills its size, or a box"},
                               FieldInfo{.name = "color",
                                         .kind = FieldKind::Color,
                                         .fallback = vec3(1, 1, 1),
                                         .help = "Over the color of the scene's fog"},
                               FieldInfo{.name = "glow",
                                         .kind = FieldKind::Color,
                                         .fallback = vec3(0, 0, 0),
                                         .help = "The light it sends out by itself"},
                               FieldInfo{.name = "density",
                                         .kind = FieldKind::Number,
                                         .fallback = 0.3,
                                         .minimum = 0.0f,
                                         .maximum = 5.0f,
                                         .help = "How much it thickens with each meter"},
                               FieldInfo{.name = "edge",
                                         .kind = FieldKind::Number,
                                         .fallback = 0.6,
                                         .minimum = 0.0f,
                                         .maximum = 1.0f,
                                         .help = "How much of the way to its middle it thins out"},
                               FieldInfo{.name = "patchiness",
                                         .kind = FieldKind::Number,
                                         .fallback = 0.0,
                                         .minimum = 0.0f,
                                         .maximum = 1.0f,
                                         .help = "How much it gathers in wisps"},
                               FieldInfo{.name = "patch_size",
                                         .kind = FieldKind::Number,
                                         .fallback = 2.0,
                                         .minimum = 0.1f,
                                         .maximum = 100.0f,
                                         .help = "How wide its wisps are, in meters"},
                               FieldInfo{.name = "drift",
                                         .kind = FieldKind::Vec3,
                                         .fallback = vec3(0, 0, 0),
                                         .help = "How its wisps move, in meters each second"}});
    scenes.register_component("wind", &read_wind,
                              {FieldInfo{.name = "direction",
                                         .kind = FieldKind::Vec3,
                                         .fallback = vec3(1, 0, 0),
                                         .minimum = -1.0f,
                                         .maximum = 1.0f,
                                         .help = "Where it blows, along the ground"},
                               FieldInfo{.name = "strength",
                                         .kind = FieldKind::Number,
                                         .fallback = 1.0,
                                         .minimum = 0.0f,
                                         .maximum = 3.0f,
                                         .help = "1 is the wind that shaders are made for"},
                               FieldInfo{.name = "gusts",
                                         .kind = FieldKind::Number,
                                         .fallback = 0.5,
                                         .minimum = 0.0f,
                                         .maximum = 1.0f,
                                         .help = "How much gusts add and take away"}});
    const std::vector<FieldInfo> light{
        color,
        FieldInfo{.name = "intensity",
                  .kind = FieldKind::Number,
                  .fallback = 1.0,
                  .minimum = 0.0f,
                  .maximum = 50.0f},
        FieldInfo{.name = "range",
                  .kind = FieldKind::Number,
                  .fallback = 10.0,
                  .minimum = 0.1f,
                  .maximum = 100.0f,
                  .help = "Meters"}};
    std::vector<FieldInfo> point = light;
    point.push_back(FieldInfo{.name = "casts_shadows",
                              .kind = FieldKind::Flag,
                              .fallback = false,
                              .help = "Each one draws the scene's shadow casters six times"});
    const FieldInfo in_baked_light{.name = "in_baked_light",
                                   .kind = FieldKind::Flag,
                                   .fallback = true,
                                   .help = "Off for what the game moves or changes"};
    point.push_back(in_baked_light);
    scenes.register_component("point_light", &read_point_light, std::move(point));
    std::vector<FieldInfo> spot = light;
    spot.push_back(FieldInfo{.name = "inner_angle",
                             .kind = FieldKind::Number,
                             .fallback = 20.0,
                             .minimum = 0.0f,
                             .maximum = 89.0f,
                             .help = "Degrees from the middle of the cone"});
    spot.push_back(FieldInfo{.name = "outer_angle",
                             .kind = FieldKind::Number,
                             .fallback = 35.0,
                             .minimum = 1.0f,
                             .maximum = 89.0f,
                             .help = "Degrees from the middle of the cone"});
    spot.push_back(FieldInfo{.name = "casts_shadows",
                             .kind = FieldKind::Flag,
                             .fallback = false,
                             .help = "Each one draws the scene's shadow casters again"});
    spot.push_back(FieldInfo{.name = "pattern",
                             .kind = FieldKind::Asset,
                             .fallback = std::string(),
                             .help = "A picture it shines through, with forward_hd"});
    spot.push_back(in_baked_light);
    scenes.register_component("spot_light", &read_spot_light, std::move(spot));

    const auto number = [](const char* name, double fallback, float minimum, float maximum,
                           const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = fallback,
                         .minimum = minimum,
                         .maximum = maximum,
                         .help = help};
    };
    scenes.register_component(
        "decal", &read_decal,
        {FieldInfo{.name = "texture",
                   .kind = FieldKind::Asset,
                   .fallback = std::string(),
                   .help = "Colors, with alpha where it doesn't cover the surface"},
         FieldInfo{.name = "normal_texture",
                   .kind = FieldKind::Asset,
                   .fallback = std::string(),
                   .help = "Tangent-space normals, in a folder not named textures"},
         number("normal_scale", 1.0, 0.0f, 4.0f, "How strongly its normals tilt the surface"),
         FieldInfo{.name = "size",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(1, 1, 1),
                   .minimum = 0.01f,
                   .maximum = 50.0f,
                   .help = "Meters across, up and in depth"},
         color, number("opacity", 1.0, 0.0f, 1.0f, "How much it covers"),
         number("roughness", 0.8, 0.0f, 1.0f, "Low for what is wet or glossy"),
         number("fade_angle", 75.0, 1.0f, 89.0f,
                "Degrees a surface may be turned from facing it before it no longer shows"),
         FieldInfo{.name = "order",
                   .kind = FieldKind::Integer,
                   .fallback = std::int64_t{0},
                   .help = "Higher ones go over lower ones"}});
    scenes.register_component(
        "color_grading", &read_color_grading,
        {number("exposure", 0.0, -5.0f, 5.0f, "In stops: each 1 doubles the light"),
         number("temperature", 0.0, -1.0f, 1.0f, "From cold to warm"),
         number("tint", 0.0, -1.0f, 1.0f, "From green to magenta"),
         number("contrast", 1.0, 0.0f, 2.0f, ""),
         number("saturation", 1.0, 0.0f, 2.0f, "0 is black and white"),
         FieldInfo{.name = "lift",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(0, 0, 0),
                   .minimum = -0.5f,
                   .maximum = 0.5f,
                   .help = "Added to the dark parts"},
         FieldInfo{.name = "gamma",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(1, 1, 1),
                   .minimum = 0.2f,
                   .maximum = 5.0f,
                   .help = "The middle: above 1 is brighter"},
         FieldInfo{.name = "gain",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(1, 1, 1),
                   .minimum = 0.0f,
                   .maximum = 4.0f,
                   .help = "A factor on the bright parts"},
         FieldInfo{.name = "table",
                   .kind = FieldKind::Asset,
                   .fallback = std::string(),
                   .help = "A color table, in a folder not named textures"},
         number("table_strength", 1.0, 0.0f, 1.0f, "How much of the table to use")});
}

// An entity's own parameters that none of its model's shaders takes. A shader that couldn't be
// loaded may take any, and a model has none with a renderer module that draws none, such as a
// server's, so nothing is said then.
void warn_about_parameters(const ModelAsset& model, const MaterialParameters& parameters,
                           std::string_view path) {
    if (model.material_shaders.empty()) {
        return;
    }
    for (const MaterialParameters::Value& value : parameters.values()) {
        const bool taken =
            std::ranges::any_of(model.material_shaders, [&](const ModelMaterialShader& material) {
                if (!material.shader) {
                    return false;
                }
                const renderer::MaterialShaderInfo& info = material.shader->info;
                return info.id == 0 ||
                       std::ranges::any_of(info.parameters, [&](const auto& parameter) {
                           return parameter.name == value.name &&
                                  parameter.components == value.count;
                       });
            });
        if (!taken) {
            DREAM_LOG_WARNING(
                "An entity gives '{}' the parameter '{}' with {} number{}, which none "
                "of its materials' shaders takes",
                path, value.name, value.count, value.count == 1 ? "" : "s");
        }
    }
}

// Loads the image a setting names, if it names one.
template <typename Texture> void read_texture(SettingReader& read, AssetManager& assets,
                                              std::string_view key, AssetRef<Texture>& into) {
    std::string path;
    read.text(key, path);
    if (path.empty()) {
        return;
    }
    read.take(
        [&]() -> core::Result<AssetRef<Texture>> {
            core::Result<AssetRef<Texture>> loaded = assets.load<Texture>(path);
            if (!loaded.has_value()) {
                return core::Error{loaded.error().code, std::format("The {} '{}': {}", key, path,
                                                                    loaded.error().message)};
            }
            return loaded;
        },
        into);
}

core::Result<void> read_mesh(ComponentContext& context) {
    const core::Result<std::string> path = context.data.text("model");
    if (!path.has_value()) {
        return path.error();
    }
    const core::Result<Vec3> tint = context.data.vec3("tint", Vec3{1.0f, 1.0f, 1.0f});
    if (!tint.has_value()) {
        return tint.error();
    }
    core::Result<AssetRef<ModelAsset>> model = context.assets.load<ModelAsset>(path.value());
    if (!model.has_value()) {
        return model.error();
    }
    const core::Result<bool> casts_shadows = context.data.flag("casts_shadows", true);
    if (!casts_shadows.has_value()) {
        return casts_shadows.error();
    }
    const core::Result<core::Vec2> entity_values = context.data.vec2("entity_values", core::Vec2{});
    if (!entity_values.has_value()) {
        return entity_values.error();
    }
    const core::Result<core::Vec2> more_entity_values =
        context.data.vec2("more_entity_values", core::Vec2{});
    if (!more_entity_values.has_value()) {
        return more_entity_values.error();
    }
    const core::Result<bool> takes_decals = context.data.flag("takes_decals", true);
    if (!takes_decals.has_value()) {
        return takes_decals.error();
    }
    MaterialParameters parameters;
    const ComponentData own = context.data.child("parameters");
    for (const std::string& name : own.keys()) {
        // A number, or a list of them.
        const core::Result<float> number = own.number(name, 0.0f);
        if (number.has_value()) {
            parameters.set(name, number.value());
            continue;
        }
        const core::Result<std::vector<float>> numbers = own.numbers(name);
        if (!numbers.has_value() || numbers.value().empty() || numbers.value().size() > 4) {
            return scene_error(std::format(
                "The material parameter '{}' must be a number or a list of up to four", name));
        }
        parameters.set(name, numbers.value());
    }
    warn_about_parameters(*model.value(), parameters, path.value());
    const core::Result<bool> in_baked_light = context.data.flag("in_baked_light", true);
    if (!in_baked_light.has_value()) {
        return in_baked_light.error();
    }
    context.world.registry().emplace<MeshRenderer>(
        context.entity, std::move(model).value(), extend(tint.value(), 1.0f), casts_shadows.value(),
        std::move(parameters), entity_values.value(), more_entity_values.value(),
        takes_decals.value(), in_baked_light.value());
    return {};
}

core::Result<void> read_camera(ComponentContext& context) {
    Camera camera;
    const core::Result<float> fov = context.data.number("vertical_fov", camera.vertical_fov_degrees);
    if (!fov.has_value()) {
        return fov.error();
    }
    camera.vertical_fov_degrees = fov.value();
    const core::Result<float> priority = context.data.number("priority", 0.0f);
    if (!priority.has_value()) {
        return priority.error();
    }
    if (priority.value() != std::floor(priority.value()) || std::abs(priority.value()) > 1.0e6f) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A camera's priority must be a whole number"};
    }
    camera.priority = static_cast<std::int32_t>(priority.value());

    if (context.data.has("target")) {
        const core::Result<Vec3> target = context.data.vec3("target", Vec3{});
        if (!target.has_value()) {
            return target.error();
        }
        camera.target = target.value();
    }
    context.world.registry().emplace<Camera>(context.entity, camera);
    return {};
}

core::Result<void> read_directional_light(ComponentContext& context) {
    DirectionalLight light;
    const core::Result<Vec3> direction = context.data.vec3("direction", light.direction);
    if (!direction.has_value()) {
        return direction.error();
    }
    const core::Result<Vec3> color = context.data.vec3("color", light.color);
    if (!color.has_value()) {
        return color.error();
    }
    const core::Result<float> intensity = context.data.number("intensity", light.intensity);
    if (!intensity.has_value()) {
        return intensity.error();
    }
    const core::Result<float> ambient = context.data.number("ambient", light.ambient);
    if (!ambient.has_value()) {
        return ambient.error();
    }
    const core::Result<bool> casts_shadows = context.data.flag("casts_shadows", true);
    if (!casts_shadows.has_value()) {
        return casts_shadows.error();
    }
    context.world.registry().emplace<DirectionalLight>(context.entity, direction.value(),
                                                       color.value(), intensity.value(),
                                                       ambient.value(), casts_shadows.value());
    return {};
}

core::Result<void> read_fog(ComponentContext& context) {
    const ComponentData& data = context.data;
    if (auto known = data.check_keys({"color", "density", "start", "height", "falloff", "most",
                                      "sky", "sun_color", "scattering", "forwardness", "reach",
                                      "patchiness", "patch_size", "drift"});
        !known.has_value()) {
        return known;
    }
    Fog fog;
    for (const auto& [name, value] :
         {std::pair{"color", &fog.color}, std::pair{"sun_color", &fog.sun_color},
          std::pair{"drift", &fog.drift}}) {
        const core::Result<Vec3> read = data.vec3(name, *value);
        if (!read.has_value()) {
            return read.error();
        }
        *value = read.value();
    }
    struct Number {
        const char* name;
        float* value;
        float lowest;
        float highest;
    };
    constexpr float k_any = std::numeric_limits<float>::max();
    for (const Number& number :
         {Number{"density", &fog.density, 0.0f, k_any}, Number{"start", &fog.start, 0.0f, k_any},
          Number{"height", &fog.height, -k_any, k_any},
          Number{"falloff", &fog.falloff, 0.0f, k_any}, Number{"most", &fog.most, 0.0f, 1.0f},
          Number{"sky", &fog.sky, 0.0f, 1.0f}, Number{"scattering", &fog.scattering, 0.0f, k_any},
          Number{"forwardness", &fog.forwardness, -k_any, k_any},
          Number{"reach", &fog.reach, 0.0f, k_any},
          Number{"patchiness", &fog.patchiness, 0.0f, 1.0f},
          Number{"patch_size", &fog.patch_size, 0.01f, k_any}}) {
        const core::Result<float> read = data.number(number.name, *number.value);
        if (!read.has_value()) {
            return read.error();
        }
        if (!(read.value() >= number.lowest && read.value() <= number.highest)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("A fog's {} must be {}", number.name,
                                           number.highest == 1.0f  ? "from 0 to 1"
                                           : number.lowest == 0.0f ? "0 or more"
                                           : number.lowest > 0.0f  ? "above 0"
                                                                   : "a number")};
        }
        *number.value = read.value();
    }
    context.world.registry().emplace_or_replace<Fog>(context.entity, fog);
    return {};
}

core::Result<void> read_fog_patch(ComponentContext& context) {
    if (auto known = context.data.check_keys({"size", "round", "color", "glow", "density", "edge",
                                              "patchiness", "patch_size", "drift"});
        !known.has_value()) {
        return known;
    }
    FogPatch patch;
    SettingReader read(context.data);
    read.vec3("size", patch.size);
    read.flag("round", patch.round);
    read.vec3("color", patch.color);
    read.vec3("glow", patch.glow);
    read.number("density", patch.density);
    read.number("edge", patch.edge);
    read.number("patchiness", patch.patchiness);
    read.number("patch_size", patch.patch_size);
    read.vec3("drift", patch.drift);
    if (!(patch.size.x > 0.0f && patch.size.y > 0.0f && patch.size.z > 0.0f &&
          patch.patch_size > 0.0f)) {
        read.fail("A fog patch's size and patch_size must be above 0");
    }
    if (!(patch.density >= 0.0f) || !(patch.edge >= 0.0f && patch.edge <= 1.0f) ||
        !(patch.patchiness >= 0.0f && patch.patchiness <= 1.0f)) {
        read.fail("A fog patch's density can't be negative, and its edge and patchiness must be "
                  "from 0 to 1");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<FogPatch>(context.entity, patch);
    return {};
}

core::Result<void> read_wind(ComponentContext& context) {
    const ComponentData& data = context.data;
    if (auto known = data.check_keys({"direction", "strength", "gusts"}); !known.has_value()) {
        return known;
    }
    Wind wind;
    const core::Result<Vec3> direction = data.vec3("direction", wind.direction);
    const core::Result<float> strength = data.number("strength", wind.strength);
    const core::Result<float> gusts = data.number("gusts", wind.gusts);
    if (!direction.has_value()) {
        return direction.error();
    }
    if (!strength.has_value()) {
        return strength.error();
    }
    if (!gusts.has_value()) {
        return gusts.error();
    }
    wind =
        Wind{.direction = direction.value(), .strength = strength.value(), .gusts = gusts.value()};
    if (!(std::hypot(wind.direction.x, wind.direction.z) > 0.0f)) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A wind's direction must point along the ground: its first and "
                           "third numbers can't both be 0"};
    }
    if (!(wind.strength >= 0.0f)) {
        return core::Error{core::ErrorCode::InvalidArgument, "A wind's strength must be 0 or more"};
    }
    if (!(wind.gusts >= 0.0f && wind.gusts <= 1.0f)) {
        return core::Error{core::ErrorCode::InvalidArgument, "A wind's gusts must be from 0 to 1"};
    }
    context.world.registry().emplace_or_replace<Wind>(context.entity, wind);
    return {};
}

// A point or spot light's color, intensity and range, which both share.
struct LightFields {
    Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
    float range = 10.0f;
};

core::Result<LightFields> read_light_fields(const ComponentContext& context) {
    LightFields fields;
    const core::Result<Vec3> color = context.data.vec3("color", fields.color);
    const core::Result<float> intensity = context.data.number("intensity", fields.intensity);
    const core::Result<float> range = context.data.number("range", fields.range);
    if (!color.has_value()) {
        return color.error();
    }
    if (!intensity.has_value()) {
        return intensity.error();
    }
    if (!range.has_value()) {
        return range.error();
    }
    if (!(range.value() > 0.0f) || intensity.value() < 0.0f) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A light's range must be above 0, and its intensity not below 0"};
    }
    return LightFields{color.value(), intensity.value(), range.value()};
}

core::Result<void> read_point_light(ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys(
            {"color", "intensity", "range", "casts_shadows", "in_baked_light"});
        !known.has_value()) {
        return known;
    }
    const core::Result<LightFields> fields = read_light_fields(context);
    if (!fields.has_value()) {
        return fields.error();
    }
    const core::Result<bool> casts_shadows = context.data.flag("casts_shadows", false);
    if (!casts_shadows.has_value()) {
        return casts_shadows.error();
    }
    const core::Result<bool> in_baked_light = context.data.flag("in_baked_light", true);
    if (!in_baked_light.has_value()) {
        return in_baked_light.error();
    }
    context.world.registry().emplace_or_replace<PointLight>(
        context.entity, PointLight{.color = fields.value().color,
                                   .intensity = fields.value().intensity,
                                   .range = fields.value().range,
                                   .casts_shadows = casts_shadows.value(),
                                   .in_baked_light = in_baked_light.value()});
    return {};
}

core::Result<void> read_spot_light(ComponentContext& context) {
    if (core::Result<void> known =
            context.data.check_keys({"color", "intensity", "range", "inner_angle", "outer_angle",
                                     "casts_shadows", "pattern", "in_baked_light"});
        !known.has_value()) {
        return known;
    }
    const core::Result<LightFields> fields = read_light_fields(context);
    if (!fields.has_value()) {
        return fields.error();
    }
    SpotLight light{.color = fields.value().color,
                    .intensity = fields.value().intensity,
                    .range = fields.value().range};
    const core::Result<float> inner = context.data.number("inner_angle", light.inner_angle);
    const core::Result<float> outer = context.data.number("outer_angle", light.outer_angle);
    if (!inner.has_value()) {
        return inner.error();
    }
    if (!outer.has_value()) {
        return outer.error();
    }
    if (inner.value() < 0.0f || outer.value() <= inner.value() || outer.value() >= 90.0f) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A spot light's angles must go 0 <= inner_angle < outer_angle < 90"};
    }
    light.inner_angle = inner.value();
    light.outer_angle = outer.value();
    const core::Result<bool> casts_shadows = context.data.flag("casts_shadows", false);
    if (!casts_shadows.has_value()) {
        return casts_shadows.error();
    }
    light.casts_shadows = casts_shadows.value();
    SettingReader read(context.data);
    read_texture(read, context.assets, "pattern", light.pattern);
    read.flag("in_baked_light", light.in_baked_light);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<SpotLight>(context.entity, std::move(light));
    return {};
}

core::Result<void> read_decal(ComponentContext& context) {
    if (core::Result<void> known =
            context.data.check_keys({"texture", "normal_texture", "normal_scale", "size", "color",
                                     "opacity", "roughness", "fade_angle", "order"});
        !known.has_value()) {
        return known;
    }
    Decal decal;
    Vec3 color{1.0f, 1.0f, 1.0f};
    SettingReader read(context.data);
    read_texture(read, context.assets, "texture", decal.texture);
    read_texture(read, context.assets, "normal_texture", decal.normal_texture);
    read.number("normal_scale", decal.normal_scale);
    read.vec3("size", decal.size);
    read.vec3("color", color);
    read.number("opacity", decal.color.w);
    read.number("roughness", decal.roughness);
    read.number("fade_angle", decal.fade_angle);
    read.integer("order", decal.order);
    if (!(decal.size.x > 0.0f && decal.size.y > 0.0f && decal.size.z > 0.0f)) {
        read.fail("A decal's size must be above 0 in all three directions");
    }
    if (!(decal.color.w >= 0.0f && decal.color.w <= 1.0f && decal.roughness >= 0.0f &&
          decal.roughness <= 1.0f)) {
        read.fail("A decal's opacity and roughness must be from 0 to 1");
    }
    if (!(decal.fade_angle > 0.0f && decal.fade_angle < 90.0f)) {
        read.fail("A decal's fade_angle must be between 0 and 90 degrees");
    }
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    decal.color = extend(color, decal.color.w);
    context.world.registry().emplace_or_replace<Decal>(context.entity, std::move(decal));
    return {};
}

core::Result<void> read_color_grading(ComponentContext& context) {
    if (core::Result<void> known =
            context.data.check_keys({"exposure", "temperature", "tint", "contrast", "saturation",
                                     "lift", "gamma", "gain", "table", "table_strength"});
        !known.has_value()) {
        return known;
    }
    ColorGrading grading;
    SettingReader read(context.data);
    read.number("exposure", grading.exposure);
    read.number("temperature", grading.temperature);
    read.number("tint", grading.tint);
    read.number("contrast", grading.contrast);
    read.number("saturation", grading.saturation);
    read.vec3("lift", grading.lift);
    read.vec3("gamma", grading.gamma);
    read.vec3("gain", grading.gain);
    read_texture(read, context.assets, "table", grading.table);
    read.number("table_strength", grading.table_strength);
    if (!(grading.contrast >= 0.0f && grading.saturation >= 0.0f)) {
        read.fail("A color grading's contrast and saturation must be 0 or more");
    }
    if (!(grading.gamma.x > 0.0f && grading.gamma.y > 0.0f && grading.gamma.z > 0.0f)) {
        read.fail("A color grading's gamma must be above 0");
    }
    if (grading.table && grading.table->width != grading.table->height * grading.table->height) {
        read.fail(std::format("A color grading's table must be N squares of N by N side by side, "
                              "such as 1024x32, not {}x{}",
                              grading.table->width, grading.table->height));
    }
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<ColorGrading>(context.entity, std::move(grading));
    return {};
}

// Normal maps need tangents, which neither the file nor a tangent generator gave these parts.
void warn_about_missing_tangents(const ModelData& data, std::string_view path) {
    const bool missing = std::ranges::any_of(data.parts, [&](const ModelPart& part) {
        if (part.material >= data.materials.size() ||
            data.materials[part.material].normal_image < 0 || part.index_count == 0 ||
            part.first_index >= data.indices.size()) {
            return false;
        }
        const std::uint32_t vertex = data.indices[part.first_index];
        return vertex < data.vertices.size() && data.vertices[vertex].tangent.w == 0.0f;
    });
    if (missing) {
        DREAM_LOG_WARNING("'{}' has normal maps but no tangents, so they are ignored; export it "
                          "with tangents, or list a tangent_generator module such as "
                          "\"mikktspace\"",
                          path);
    }
}

// A file's text, or nothing when there is no such file.
std::string read_text(AssetPrepareContext& context, const std::string& path) {
    const auto file = context.files.read(path);
    return file.has_value() ? std::string(reinterpret_cast<const char*>(file.value().data()),
                                          file.value().size())
                            : std::string();
}

// Gives a model's materials the shaders that its material files name (ADR 0143). Read as the model
// loads, so that changing a file reloads it. A mistake leaves the materials as the model has them.
void read_materials(AssetPrepareContext& context, ModelData& data) {
    const std::string own_path = materials_path(context.path);
    const std::string own = read_text(context, own_path);
    const std::string folder = read_text(context, folder_materials_path(context.path));
    if (own.empty() && folder.empty()) {
        return;
    }
    const core::Result<std::vector<std::string>> unknown = read_material_files(data, own, folder);
    if (!unknown.has_value()) {
        DREAM_LOG_WARNING("'{}': {}, so its materials look standard", context.path,
                          unknown.error().message);
        return;
    }
    for (const std::string& name : unknown.value()) {
        DREAM_LOG_WARNING("'{}' is for a material '{}', which the model doesn't have", own_path,
                          name);
    }
}

// Loads the shaders that a model's materials name, and has the renderer make what they need now
// rather than as they are first drawn.
std::vector<ModelMaterialShader> load_material_shaders(AssetLoadContext& context,
                                                       const ModelData& data,
                                                       renderer::SceneRenderer& backend) {
    if (!backend.draws_material_shaders() ||
        std::ranges::all_of(data.materials, [](const ModelMaterialData& material) {
            return material.shader.empty();
        })) {
        return {};
    }
    std::vector<ModelMaterialShader> shaders(data.materials.size());
    for (std::size_t index = 0; index < data.materials.size(); ++index) {
        const ModelMaterialData& material = data.materials[index];
        if (material.shader.empty()) {
            continue;
        }
        core::Result<AssetRef<MaterialShader>> shader =
            context.assets.load<MaterialShader>(material_shader_path(material.shader));
        if (!shader.has_value()) {
            DREAM_LOG_WARNING("{}", shader.error().message);
            continue;
        }
        const renderer::MaterialShaderInfo& info = shader.value()->info;
        if (info.id != 0) {
            for (const std::string& problem :
                 check_material_parameters(info, material.shader_parameters)) {
                DREAM_LOG_WARNING("'{}': material '{}' uses the shader '{}', but {}", context.path,
                                  material.name, material.shader, problem);
            }
        }
        shaders[index] = ModelMaterialShader{.shader = std::move(shader).value(),
                                             .moves = material.shader_moves,
                                             .parameters = material.shader_parameters};
    }
    for (const ModelPart& part : data.parts) {
        if (part.material >= shaders.size() || !shaders[part.material].shader) {
            continue;
        }
        const ModelMaterialShader& used = shaders[part.material];
        const ModelMaterialData& material = data.materials[part.material];
        if (used.shader->info.id == 0) {
            continue;
        }
        if (const core::Result<void> prepared = backend.prepare_material_shader(
                used.shader->info.id,
                renderer::MaterialShaderUse{.alpha_mode = material.alpha_mode,
                                            .double_sided = material.double_sided,
                                            .skinned = part.skin >= 0,
                                            .moves = used.moves > 0.0f});
            !prepared.has_value()) {
            DREAM_LOG_WARNING("'{}': the shader '{}' of its material '{}' can't be drawn: {}",
                              context.path, material.shader, material.name,
                              prepared.error().message);
        }
    }
    return shaders;
}

// A PNG as a texture's one level, whose smaller ones the device makes.
core::Result<TextureData> decode_plain_texture(std::span<const std::byte> file,
                                               rhi::TextureFormat format) {
    core::Result<ImageData> image = decode_image(file);
    if (!image.has_value()) {
        return image.error();
    }
    return TextureData{.desc = rhi::TextureDesc{.width = image.value().width,
                                                .height = image.value().height,
                                                .format = format},
                       .pixels = std::move(image.value().pixels)};
}

// Leaves creating a decoded texture to the main thread.
template <typename Asset = TextureAsset> core::Result<AssetFinisher<Asset>>
create_texture_later(rhi::Device& device, core::Result<TextureData> decoded) {
    if (!decoded.has_value()) {
        return decoded.error();
    }
    return AssetFinisher<Asset>(
        [&device, data = std::make_shared<const TextureData>(std::move(decoded).value())](
            AssetLoadContext&) -> core::Result<std::optional<Asset>> {
            const core::Result<rhi::TextureHandle> texture =
                device.create_texture(data->desc, data->pixels);
            if (!texture.has_value()) {
                return texture.error();
            }
            return std::optional<Asset>(Asset{.texture = GpuTexture(device, texture.value()),
                                              .width = data->desc.width,
                                              .height = data->desc.height});
        });
}

// The place in a box that is nearest to another.
Vec3 nearest_in(const core::Aabb& box, Vec3 place) {
    return {std::clamp(place.x, box.min.x, box.max.x), std::clamp(place.y, box.min.y, box.max.y),
            std::clamp(place.z, box.min.z, box.max.z)};
}

// How many times larger a matrix makes things, along the axis it enlarges most.
float largest_scale(const Mat4& matrix) {
    float most = 0.0f;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const Vec4& column = matrix.columns[axis];
        most = std::max(most, core::length(Vec3{column.x, column.y, column.z}));
    }
    return most;
}

// Has the textures of a model that loaded in part streamed.
void stream_textures(StreamedTextures& streamed, const ModelData& data,
                     std::vector<std::optional<StreamedImage>>& images, ModelAsset& asset) {
    std::vector<std::uint32_t> numbers(images.size(), k_not_streamed);
    for (std::size_t index = 0; index < images.size(); ++index) {
        if (images[index].has_value()) {
            asset.streamed.push_back(streamed.add(std::move(*images[index])));
            numbers[index] = asset.streamed.back().number();
        }
    }
    const auto number_of = [&](int image) {
        return image >= 0 && static_cast<std::size_t>(image) < numbers.size()
                   ? numbers[static_cast<std::size_t>(image)]
                   : k_not_streamed;
    };
    for (const ModelMaterialData& material : data.materials) {
        asset.streamed_materials.push_back(
            {number_of(material.image), number_of(material.normal_image),
             number_of(material.metallic_roughness_image), number_of(material.occlusion_image),
             number_of(material.emissive_image)});
    }
}

} // namespace

// Owns the textures interfaces create, by the ids they were given.
class Renderer::UiTextures final : public ui::Host {
public:
    UiTextures(App& app, rhi::Device& device) : m_app(app), m_device(device) {}

    core::Result<std::vector<std::byte>> read_file(std::string_view path) override {
        return m_app.files().read(path);
    }

    core::Result<ui::TextureId> create_texture(std::uint32_t width, std::uint32_t height,
                                               std::span<const std::byte> rgba,
                                               ui::TextureKind kind) override {
        const core::Result<rhi::TextureHandle> texture = m_device.create_texture(
            rhi::TextureDesc{
                .width = width,
                .height = height,
                .format = kind == ui::TextureKind::Color ? rhi::TextureFormat::Rgba8Srgb
                                                         : rhi::TextureFormat::Rgba8Unorm,
                .generate_mipmaps = false,
            },
            rgba);
        if (!texture.has_value()) {
            return texture.error();
        }
        const ui::TextureId id = ++m_next_id;
        m_textures.emplace(id, GpuTexture(m_device, texture.value()));
        return id;
    }

    core::Result<ui::LoadedTexture> load_texture(std::string_view path,
                                                 bool premultiply_alpha) override {
        const auto file = m_app.files().read(path);
        if (!file.has_value()) {
            return file.error();
        }
        core::Result<ImageData> image = decode_image(file.value());
        if (!image.has_value()) {
            return core::Error{image.error().code,
                               std::format("'{}': {}", path, image.error().message)};
        }
        ImageData& data = image.value();
        if (premultiply_alpha) {
            for (std::size_t i = 0; i + 3 < data.pixels.size(); i += 4) {
                const auto alpha = static_cast<unsigned>(data.pixels[i + 3]);
                for (std::size_t c = 0; c < 3; ++c) {
                    data.pixels[i + c] = static_cast<std::byte>(
                        (static_cast<unsigned>(data.pixels[i + c]) * alpha + 127) / 255);
                }
            }
        }
        const core::Result<ui::TextureId> id =
            create_texture(data.width, data.height, data.pixels, ui::TextureKind::Color);
        if (!id.has_value()) {
            return id.error();
        }
        return ui::LoadedTexture{id.value(), data.width, data.height};
    }

    void release_texture(ui::TextureId texture) override {
        if (m_textures.contains(texture)) {
            m_released.push_back(texture);
        }
    }

    void release_pending() {
        for (const ui::TextureId texture : m_released) {
            m_textures.erase(texture);
        }
        m_released.clear();
    }

    [[nodiscard]] rhi::TextureHandle find(ui::TextureId texture) const {
        const auto found = m_textures.find(texture);
        return found == m_textures.end() ? rhi::TextureHandle{} : found->second.get();
    }

    [[nodiscard]] std::size_t count() const noexcept {
        return m_textures.size();
    }

private:
    App& m_app;
    rhi::Device& m_device;
    std::unordered_map<ui::TextureId, GpuTexture> m_textures;
    std::vector<ui::TextureId> m_released;
    ui::TextureId m_next_id = 0;
};

Renderer::Renderer() : m_sprite_scratch(std::make_unique<SpriteScratch>()) {}
Renderer::~Renderer() = default;

void Renderer::set_ui_layer(UiLayer layer, const ui::DrawList& list, core::Vec2 offset) {
    if (layer < UiLayer::Count) {
        m_ui_offsets[static_cast<std::size_t>(layer)] = offset;
        ui::DrawList& target = m_ui_layers[static_cast<std::size_t>(layer)];
        target.vertices.assign(list.vertices.begin(), list.vertices.end());
        target.indices.assign(list.indices.begin(), list.indices.end());
        target.commands.assign(list.commands.begin(), list.commands.end());
        target.premultiplied_alpha = list.premultiplied_alpha;
    }
}

void Renderer::clear_ui_layer(UiLayer layer) {
    if (layer < UiLayer::Count) {
        m_ui_layers[static_cast<std::size_t>(layer)].clear();
    }
}

ui::Host& Renderer::ui_host() noexcept {
    DREAM_ASSERT(m_ui_textures != nullptr, "The renderer isn't initialized");
    return *m_ui_textures;
}

void Renderer::release_ui_textures() {
    if (m_ui_textures != nullptr) {
        m_ui_textures->release_pending();
    }
}

float fitted_vertical_fov(float vertical_fov_radians, float aspect) noexcept {
    if (aspect >= 1.0f || aspect <= 0.0f) {
        return vertical_fov_radians;
    }
    return 2.0f * std::atan(std::tan(vertical_fov_radians * 0.5f) / aspect);
}

Entity active_camera(const World& world) {
    const auto cameras = world.registry().view<const Camera, const WorldTransform>();
    Entity chosen = k_no_entity;
    std::int32_t highest = 0;
    for (const auto [entity, camera, transform] : cameras.each()) {
        if (chosen == k_no_entity || camera.priority > highest) {
            chosen = entity;
            highest = camera.priority;
        }
    }
    return chosen;
}

std::optional<CameraView> camera_view(const World& world, platform::SurfaceSize size) {
    const Registry& registry = world.registry();
    const auto cameras = registry.view<const Camera, const WorldTransform>();
    const Entity camera_entity = active_camera(world);
    if (camera_entity == k_no_entity || size.width == 0 || size.height == 0) {
        return std::nullopt;
    }
    const Camera& camera = cameras.get<const Camera>(camera_entity);
    const Mat4& camera_world = cameras.get<const WorldTransform>(camera_entity).matrix;
    const Vec3 eye = core::transform_point(camera_world, Vec3{});

    Mat4 view;
    if (camera.target.has_value()) {
        view = core::look_at(eye, *camera.target, Vec3{0.0f, 1.0f, 0.0f});
    } else if (const std::optional<Mat4> inverted = core::inverse(camera_world)) {
        view = *inverted;
    }

    const float aspect = static_cast<float>(size.width) / static_cast<float>(size.height);
    const float fov = fitted_vertical_fov(core::radians(camera.vertical_fov_degrees), aspect);
    const Mat4 projection = core::perspective(fov, aspect, camera.z_near, camera.z_far);
    return CameraView{.view_projection = projection * view,
                      .eye = eye,
                      .z_near = camera.z_near,
                      .z_far = camera.z_far};
}

std::optional<CameraRay> camera_ray(const World& world, platform::SurfaceSize size,
                                    core::Vec2 pixel) {
    const std::optional<CameraView> camera = camera_view(world, size);
    if (!camera.has_value()) {
        return std::nullopt;
    }
    const std::optional<Mat4> clip_to_world = core::inverse(camera->view_projection);
    if (!clip_to_world.has_value()) {
        return std::nullopt;
    }
    // Two points under the pixel, at the near plane and halfway into the depth range, which differ
    // only in distance from the eye.
    const float x = 2.0f * pixel.x / static_cast<float>(size.width) - 1.0f;
    const float y = 1.0f - 2.0f * pixel.y / static_cast<float>(size.height);
    const auto unproject = [&](float depth) {
        const Vec4 point = *clip_to_world * Vec4{x, y, depth, 1.0f};
        return Vec3{point.x, point.y, point.z} * (1.0f / point.w);
    };
    const Vec3 direction = core::normalized(unproject(0.5f) - unproject(0.0f));
    return CameraRay{.origin = camera->eye, .direction = direction};
}

std::optional<ModelHit> pick_model(const World& world, const CameraRay& ray,
                                   const std::function<bool(Entity)>& pickable) {
    std::optional<ModelHit> nearest;
    for (const auto [entity, transform, mesh] :
         world.registry().view<const WorldTransform, const MeshRenderer>().each()) {
        if (!mesh.model || (pickable && !pickable(entity))) {
            continue;
        }
        const std::optional<Mat4> to_model = core::inverse(transform.matrix);
        if (!to_model.has_value()) {
            continue; // Scaled to nothing.
        }
        // In the model's space, where its boxes are upright. The direction keeps the length that
        // gives it there, so distances along it are still the world's.
        const Vec3 origin = core::transform_point(*to_model, ray.origin);
        const Vec3 direction = core::transform_direction(*to_model, ray.direction);
        const std::array<float, 3> from{origin.x, origin.y, origin.z};
        const std::array<float, 3> along{direction.x, direction.y, direction.z};
        for (const ModelPart& part : mesh.model->parts) {
            if (part.bounds.empty()) {
                continue;
            }
            const std::array<float, 3> low{part.bounds.min.x, part.bounds.min.y, part.bounds.min.z};
            const std::array<float, 3> high{part.bounds.max.x, part.bounds.max.y,
                                            part.bounds.max.z};
            // Where the ray is between each pair of the box's sides.
            float enter = std::numeric_limits<float>::lowest();
            float leave = std::numeric_limits<float>::max();
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (along[axis] == 0.0f) {
                    if (from[axis] < low[axis] || from[axis] > high[axis]) {
                        leave = std::numeric_limits<float>::lowest();
                    }
                    continue;
                }
                const float a = (low[axis] - from[axis]) / along[axis];
                const float b = (high[axis] - from[axis]) / along[axis];
                enter = std::max(enter, std::min(a, b));
                leave = std::min(leave, std::max(a, b));
            }
            if (enter > leave || enter < 0.0f ||
                (nearest.has_value() && enter >= nearest->distance)) {
                continue;
            }
            nearest = ModelHit{
                .entity = entity, .point = ray.origin + ray.direction * enter, .distance = enter};
        }
    }
    return nearest;
}

core::Result<void> Renderer::initialize(App& app) {
    core::Result<std::unique_ptr<renderer::SceneRenderer>> backend =
        app.create_module<renderer::SceneRenderer>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app, std::move(backend).value());
}

core::Result<void> Renderer::initialize(App& app,
                                        std::unique_ptr<renderer::SceneRenderer> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "The renderer needs a backend"};
    }
    rhi::Device* const device = app.device();
    if (device == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "The renderer needs a graphics module in the project configuration"};
    }
    if (const core::Result<void> started = backend->start(*device); !started.has_value()) {
        return started.error();
    }
    DREAM_LOG_INFO("{}", backend->describe());

    // Makes the scene's picture larger where a quality draws it smaller, when the project lists an
    // upscaler and the renderer uses one (ADR 0167). Without it, the picture is stretched.
    std::unique_ptr<upscaler::Upscaler> upscaler;
    if (app.has_module<upscaler::Upscaler>()) {
        core::Result<std::unique_ptr<upscaler::Upscaler>> created =
            app.create_module<upscaler::Upscaler>();
        if (!created.has_value()) {
            return created.error();
        }
        upscaler = std::move(created).value();
        if (const core::Result<void> started = upscaler->start(*device); !started.has_value()) {
            DREAM_LOG_WARNING("No upscaler: {}", started.error().message);
            upscaler.reset();
        } else if (!backend->set_upscaler(*upscaler)) {
            DREAM_LOG_INFO("This renderer uses no upscaler");
            upscaler.reset();
        } else {
            DREAM_LOG_INFO("Upscaler: {}", upscaler->describe());
        }
    }

    // What rays go through, when the project lists a ray scene, the graphics card can trace rays
    // and the renderer does (ADR 0200). Without it, shadows are drawn as ever.
    std::unique_ptr<ray_scene::RayScene> rays;
    if (app.has_module<ray_scene::RayScene>()) {
        core::Result<std::unique_ptr<ray_scene::RayScene>> created =
            app.create_module<ray_scene::RayScene>();
        if (!created.has_value()) {
            return created.error();
        }
        rays = std::move(created).value();
        if (const core::Result<void> started = rays->start(*device); !started.has_value()) {
            DREAM_LOG_INFO("No ray tracing: {}", started.error().message);
            rays.reset();
        } else if (!backend->set_ray_scene(*rays)) {
            DREAM_LOG_INFO("This renderer traces no rays");
            rays.reset();
        } else {
            DREAM_LOG_INFO("Ray tracing: {}", rays->describe());
        }
    }

    // Makes pictures between frames, when the project lists a generator, the renderer uses one and
    // the device shows them (ADR 0204). Without it, only drawn frames are shown.
    std::unique_ptr<frame_generation::FrameGenerator> generator;
    if (app.has_module<frame_generation::FrameGenerator>()) {
        core::Result<std::unique_ptr<frame_generation::FrameGenerator>> created =
            app.create_module<frame_generation::FrameGenerator>();
        if (!created.has_value()) {
            return created.error();
        }
        generator = std::move(created).value();
        if (const core::Result<void> started = generator->start(*device); !started.has_value()) {
            DREAM_LOG_INFO("No frame generation: {}", started.error().message);
            generator.reset();
        } else if (!backend->set_frame_generator(*generator)) {
            DREAM_LOG_INFO("No frame generation: this renderer or graphics device doesn't show "
                           "pictures between frames");
            generator.reset();
        } else {
            DREAM_LOG_INFO("Frame generation: {}", generator->describe());
        }
    }

    // Clusters of detailed models, when the project lists a clusterer and the renderer draws them
    // (ADR 0194).
    const std::int64_t cluster_triangles =
        app.config().get_int("clusters.min_triangles").value_or(4000);
    if (cluster_triangles < 1 || cluster_triangles > 1'000'000'000) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'clusters.min_triangles' must be from 1 to "
                                       "1000000000, not {}",
                                       cluster_triangles)};
    }
    std::unique_ptr<mesh_clusterer::MeshClusterer> clusterer;
    if (app.has_module<mesh_clusterer::MeshClusterer>() && backend->use_clusters()) {
        core::Result<std::unique_ptr<mesh_clusterer::MeshClusterer>> created =
            app.create_module<mesh_clusterer::MeshClusterer>();
        if (!created.has_value()) {
            return created.error();
        }
        clusterer = std::move(created).value();
        DREAM_LOG_INFO("Models of {} triangles or more are drawn in clusters", cluster_triangles);
    }

    // A reload keeps the same object and only swaps the backend's shaders, which it does between
    // frames.
    m_shaders = {};
    m_backend = std::move(backend);
    m_upscaler = std::move(upscaler);
    m_ray_scene = std::move(rays);
    m_frame_generator = std::move(generator);
    m_clusterer = std::move(clusterer);
    renderer::SceneRenderer* const drawing = m_backend.get();
    app.assets().register_loader<RendererShaders>(
        [drawing, upscaling = m_upscaler.get(), generating = m_frame_generator.get()](
            AssetLoadContext& context) -> core::Result<RendererShaders> {
            const auto read = [&context](std::string_view path) {
                return context.files.read(path);
            };
            if (const core::Result<void> loaded = drawing->load_shaders(read);
                !loaded.has_value()) {
                return loaded.error();
            }
            if (upscaling != nullptr) {
                if (const core::Result<void> loaded = upscaling->load_shaders(read);
                    !loaded.has_value()) {
                    return loaded.error();
                }
            }
            if (generating != nullptr) {
                if (const core::Result<void> loaded = generating->load_shaders(read);
                    !loaded.has_value()) {
                    return loaded.error();
                }
            }
            return RendererShaders{};
        });
    core::Result<AssetRef<RendererShaders>> shaders =
        app.assets().load<RendererShaders>("assets:/shaders/renderer");
    if (!shaders.has_value()) {
        m_backend.reset();
        return shaders.error();
    }
    m_shaders = std::move(shaders).value();
    m_app = &app;

    // The game's material shaders (ADR 0143), each loaded once, by the models that use them. One
    // that can't be loaded gives the standard surface, until a reload finds it right; one that
    // could, and then can't be reloaded, stays as it was, as any asset does.
    app.assets().register_loader<MaterialShader>(
        [drawing, loaded = std::make_shared<std::set<std::string, std::less<>>>()](
            AssetLoadContext& context) -> core::Result<MaterialShader> {
            const std::string_view name = context.path.substr(context.path.rfind('/') + 1);
            core::Result<renderer::MaterialShaderInfo> info = drawing->load_material_shader(
                name, [&context](std::string_view path) { return context.files.read(path); });
            if (info.has_value()) {
                loaded->emplace(name);
                return MaterialShader{.info = std::move(info).value()};
            }
            if (loaded->contains(name)) {
                return info.error();
            }
            DREAM_LOG_WARNING("The material shader '{}' can't be loaded, so its materials look "
                              "standard: {}",
                              name, info.error().message);
            return MaterialShader{};
        });
    m_ui_textures = std::make_unique<UiTextures>(app, *device);

    // Reads the textures the build cooked, when the project lists a decoder (ADR 0043). Without
    // one, textures load from their PNG files.
    m_texture_decoder.reset();
    if (app.has_module<texture_decoder::TextureDecoder>()) {
        core::Result<std::unique_ptr<texture_decoder::TextureDecoder>> decoder =
            app.create_module<texture_decoder::TextureDecoder>();
        if (!decoder.has_value()) {
            return decoder.error();
        }
        m_texture_decoder = std::move(decoder).value();
        DREAM_LOG_INFO("Cooked textures load as {}",
                       texture_format_name(m_texture_decoder->color_format(*device)));
    }

    // Textures as sharp as the view needs, when the project lists a module for it (ADR 0195).
    m_between_frames = {};
    m_streamed.reset();
    core::Result<TextureStreamingOptions> streaming = read_texture_streaming_options(app.config());
    if (!streaming.has_value()) {
        return streaming.error();
    }
    if (app.has_module<texture_streaming::TextureStreamer>() && m_texture_decoder != nullptr) {
        core::Result<std::unique_ptr<texture_streaming::TextureStreamer>> streamer =
            app.create_module<texture_streaming::TextureStreamer>();
        if (!streamer.has_value()) {
            return streamer.error();
        }
        if (streamer.value()->streams()) {
            m_streamed = std::make_unique<StreamedTextures>(
                *device, *m_texture_decoder, app.files(), std::move(streamer).value(),
                std::move(streaming).value());
            m_streamed_at = app.running_seconds();
            m_between_frames = app.events().subscribe<BetweenFrames>([this](const BetweenFrames&) {
                const double now = m_app->running_seconds();
                m_streamed->update(now - m_streamed_at);
                m_streamed_at = now;
            });
            DREAM_LOG_INFO("Models' cooked textures are streamed");
        }
    }

    // Simpler versions of models, when the project lists a simplifier (ADR 0032).
    core::Result<LodOptions> lod_options = read_lod_options(app.config());
    if (!lod_options.has_value()) {
        return lod_options.error();
    }
    m_simplifier.reset();
    if (app.has_module<mesh_simplifier::MeshSimplifier>() && lod_options.value().levels > 0) {
        core::Result<std::unique_ptr<mesh_simplifier::MeshSimplifier>> simplifier =
            app.create_module<mesh_simplifier::MeshSimplifier>();
        if (!simplifier.has_value()) {
            return simplifier.error();
        }
        m_simplifier = std::move(simplifier).value();
        DREAM_LOG_INFO("Models get up to {} simpler versions each", lod_options.value().levels);
    }

    // Tangents for normal maps whose models have none, when the project lists a generator (ADR
    // 0033).
    m_tangents.reset();
    if (app.has_module<tangent_generator::TangentGenerator>()) {
        core::Result<std::unique_ptr<tangent_generator::TangentGenerator>> tangents =
            app.create_module<tangent_generator::TangentGenerator>();
        if (!tangents.has_value()) {
            return tangents.error();
        }
        m_tangents = std::move(tangents).value();
    }

    // Textures drawn in the world, such as particles': the cooked one when the build made it.
    app.assets().register_background_loader<TextureAsset>(
        [device, decoder = m_texture_decoder.get()](
            AssetPrepareContext& context) -> core::Result<AssetFinisher<TextureAsset>> {
            const std::string path(context.path);
            if (decoder != nullptr && !path.ends_with(".ktx2")) {
                if (const auto cooked = context.files.read(cooked_texture_path(path));
                    cooked.has_value()) {
                    return create_texture_later(
                        *device,
                        decode_cooked_texture(decoder, cooked.value(), *device, context.path));
                }
            }
            const auto file = context.files.read(path);
            if (!file.has_value()) {
                return file.error();
            }
            if (is_ktx2(file.value())) {
                return create_texture_later(
                    *device, decode_cooked_texture(decoder, file.value(), *device, context.path));
            }
            return create_texture_later(
                *device, decode_plain_texture(file.value(), rhi::TextureFormat::Rgba8Srgb));
        });

    // Images of numbers, as they are in their files.
    app.assets().register_background_loader<DataTextureAsset>(
        [device](AssetPrepareContext& context) -> core::Result<AssetFinisher<DataTextureAsset>> {
            const auto file = context.files.read(context.path);
            if (!file.has_value()) {
                if (context.files.read(cooked_texture_path(std::string(context.path)))
                        .has_value()) {
                    return core::Error{file.error().code,
                                       std::format("'{}' holds numbers, not colors, so it can't "
                                                   "be in a \"textures\" folder, whose images the "
                                                   "build compresses as colors",
                                                   context.path)};
                }
                return file.error();
            }
            return create_texture_later<DataTextureAsset>(
                *device, decode_plain_texture(file.value(), rhi::TextureFormat::Rgba8Unorm));
        });

    app.assets().register_background_loader<ModelAsset>(
        [device, simplifier = m_simplifier.get(), clusterer = m_clusterer.get(),
         cluster_triangles = static_cast<std::uint32_t>(cluster_triangles),
         tangents = m_tangents.get(), decoder = m_texture_decoder.get(),
         streamed = m_streamed.get(), options = lod_options.value(), drawing,
         said_no_shaders = std::make_shared<bool>(false)](
            AssetPrepareContext& context) -> core::Result<AssetFinisher<ModelAsset>> {
            const auto file = context.files.read(context.path);
            if (!file.has_value()) {
                return file.error();
            }
            // A model's texture files are beside it, and a cooked one is used in place of its
            // source when the build made one.
            const std::string_view model_path = context.path;
            const std::string_view folder = model_path.substr(0, model_path.rfind('/') + 1);
            // Where each image's file was read from.
            std::map<std::string, std::string, std::less<>> image_files;
            const ModelFileReader read_file =
                [&context, &image_files,
                 folder](std::string_view relative) -> core::Result<std::vector<std::byte>> {
                const std::string path = std::string(folder) + std::string(relative);
                if (!relative.ends_with(".ktx2")) {
                    if (auto cooked = context.files.read(cooked_texture_path(path));
                        cooked.has_value()) {
                        image_files.insert_or_assign(std::string(relative),
                                                     cooked_texture_path(path));
                        return cooked;
                    }
                }
                image_files.insert_or_assign(std::string(relative), path);
                return context.files.read(path);
            };
            core::Result<ModelData> data = parse_glb(file.value(), read_file);
            if (!data.has_value()) {
                return data.error();
            }
            if (tangents != nullptr) {
                if (const core::Result<void> made = generate_tangents(data.value(), *tangents);
                    !made.has_value()) {
                    return core::Error{made.error().code,
                                       std::format("Making tangents for '{}': {}", context.path,
                                                   made.error().message)};
                }
            }
            warn_about_missing_tangents(data.value(), context.path);
            // Its clips' events (ADR 0069), from a file beside it, read here so that changing the
            // file reloads the model. A model without one has none, and a bad one is left out.
            const std::string events_path = clip_events_path(context.path);
            if (const auto events = context.files.read(events_path); events.has_value()) {
                const std::string_view text(reinterpret_cast<const char*>(events.value().data()),
                                            events.value().size());
                if (const core::Result<void> read = read_clip_events(data.value(), text);
                    !read.has_value()) {
                    DREAM_LOG_WARNING("'{}': {}, so its events are left out", events_path,
                                      read.error().message);
                }
            }
            // Clips the build cooked (ADR 0072), when they were made from this model as it is;
            // otherwise Animation builds them from their keys. An empty file means the build was
            // told not to cook, or its module has nothing to cook.
            if (!data.value().clips.empty()) {
                if (const auto clips = context.files.read(cooked_clips_path(context.path));
                    clips.has_value() && !clips.value().empty()) {
                    if (const core::Result<void> applied =
                            apply_cooked_clips(data.value(), clips.value(), file.value());
                        !applied.has_value()) {
                        DREAM_LOG_WARNING("'{}': {}, so they are built as it loads", context.path,
                                          applied.error().message);
                    }
                }
            }
            // Versions the build cooked (ADR 0042), when they were made from this model as it is,
            // and otherwise made now.
            bool cooked = false;
            if (options.levels > 0) {
                const std::string cooked_path = cooked_lods_path(context.path);
                // An empty file means the build was told not to cook.
                if (const auto lods = context.files.read(cooked_path);
                    lods.has_value() && !lods.value().empty()) {
                    const core::Result<void> applied =
                        apply_cooked_lods(data.value(), lods.value(), file.value(), options);
                    if (applied.has_value()) {
                        cooked = true;
                    } else {
                        DREAM_LOG_WARNING("'{}': {}, so they are made as it loads", context.path,
                                          applied.error().message);
                    }
                }
            }
            if (!cooked && simplifier != nullptr) {
                if (const core::Result<void> made = generate_lods(data.value(), *simplifier, options);
                    !made.has_value()) {
                    return core::Error{made.error().code,
                                       std::format("Making simpler versions of '{}': {}",
                                                   context.path, made.error().message)};
                }
            }
            if (clusterer != nullptr) {
                if (const core::Result<void> made =
                        make_clusters(data.value(), *clusterer, cluster_triangles);
                    !made.has_value()) {
                    return core::Error{made.error().code,
                                       std::format("Splitting '{}' into clusters: {}", context.path,
                                                   made.error().message)};
                }
            }
            read_materials(context, data.value());
            const bool streams = streamed != nullptr && streamed->streams(context.path);
            if (streams) {
                for (ImageData& image : data.value().images) {
                    const auto found = image_files.find(image.file);
                    image.file =
                        found != image_files.end() ? found->second : std::string(context.path);
                }
            }
            core::Result<PreparedModel> prepared = prepare_model(
                *device, data.value(), decoder, streams ? streamed->options().smallest : 0);
            if (!prepared.has_value()) {
                return prepared.error();
            }
            struct Work {
                std::string path;
                ModelData data;
                PreparedModel prepared;
                ModelUpload upload;
            };
            const auto work = std::make_shared<Work>(Work{
                .path = std::string(context.path),
                .data = std::move(data).value(),
                .prepared = std::move(prepared).value(),
                .upload = ModelUpload(*device),
            });
            return AssetFinisher<ModelAsset>(
                [work, drawing, said_no_shaders,
                 streamed](AssetLoadContext& loading) -> core::Result<std::optional<ModelAsset>> {
                    core::Result<std::optional<ModelAsset>> asset =
                        work->upload.step(work->data, work->prepared);
                    if (!asset.has_value() || !asset.value().has_value()) {
                        return asset;
                    }
                    asset.value()->path = work->path;
                    if (!work->prepared.streamed.empty()) {
                        stream_textures(*streamed, work->data, work->prepared.streamed,
                                        *asset.value());
                    }
                    asset.value()->material_shaders =
                        load_material_shaders(loading, work->data, *drawing);
                    if (!drawing->draws_material_shaders() && !*said_no_shaders &&
                        std::ranges::any_of(work->data.materials,
                                            [](const ModelMaterialData& material) {
                                                return !material.shader.empty();
                                            })) {
                        *said_no_shaders = true;
                        DREAM_LOG_INFO(
                            "The renderer module draws no material shaders, so the materials "
                            "that name one look standard");
                    }
                    return asset;
                });
        });

    register_components(app.scenes());
    register_sprite_components(app.scenes());
    register_sprite_atlases(app.assets());
    m_tile_map_format.reset();
    if (app.has_module<tile_map_format::TileMapFormat>()) {
        core::Result<std::unique_ptr<tile_map_format::TileMapFormat>> format =
            app.create_module<tile_map_format::TileMapFormat>();
        if (!format.has_value()) {
            return format.error();
        }
        m_tile_map_format = std::move(format).value();
    }
    register_tile_map_files(app.scenes(), app.assets(), m_tile_map_format.get());
    register_environment(app.scenes(), app.assets(), *device);
    register_baked_light(app.scenes(), app.assets());
    return {};
}

renderer::BakedRoomId Renderer::room_light(const BakedLightAsset& light) {
    const auto [found, added] = m_room_light.try_emplace(light.room.texels.get());
    if (added) {
        found->second.texels = light.room.texels;
        const core::Result<renderer::BakedRoomId> id = m_backend->load_baked_light(light.room);
        if (id.has_value()) {
            found->second.id = id.value();
        } else {
            DREAM_LOG_WARNING("A room is drawn without its baked light: {}", id.error().message);
        }
    }
    return found->second.id;
}

void Renderer::release_room_light() {
    std::erase_if(m_room_light, [this](const auto& entry) {
        const RoomLight& light = entry.second;
        if (!light.texels.expired()) {
            return false;
        }
        if (light.id != 0) {
            m_backend->unload_baked_light(light.id);
        }
        return true;
    });
}

void Renderer::use_shader(const ModelAsset& model, const ModelPart& part, const MeshRenderer& mesh,
                          renderer::MeshDraw& draw, bool crowd) {
    if (part.material >= model.material_shaders.size()) {
        return;
    }
    const ModelMaterialShader& shaded = model.material_shaders[part.material];
    if (!shaded.shader || shaded.shader->info.id == 0) {
        return;
    }
    draw.shader = shaded.shader->info.id;
    draw.entity_values = mesh.entity_values;
    draw.more_entity_values = mesh.more_entity_values;
    if (shaded.moves > 0.0f) {
        draw.shader_moves = true;
        if (!draw.bounds.empty()) {
            const Vec3 room{shaded.moves, shaded.moves, shaded.moves};
            draw.bounds = core::Aabb{draw.bounds.min - room, draw.bounds.max + room};
        }
    }
    m_material_uses.push_back(
        MaterialUse{.mesh = (crowd ? m_crowds.size() : m_meshes.size()) - 1,
                    .crowd = crowd,
                    .material = &shaded,
                    .own = mesh.parameters.empty() ? nullptr : &mesh.parameters});
}

struct Renderer::PixelsPerMeter {
    PixelsPerMeter(const renderer::View& view, platform::SurfaceSize size) {
        const auto row_length = [&](float core::Vec4::* row) {
            const std::array<core::Vec4, 4>& columns = view.view_projection.columns;
            return core::length(Vec3{columns[0].*row, columns[1].*row, columns[2].*row});
        };
        at_one_meter = static_cast<float>(size.height) * 0.5f * row_length(&core::Vec4::y);
        // Without perspective, all is the same size.
        same_everywhere = row_length(&core::Vec4::w) <= 0.0f;
    }

    [[nodiscard]] float at(float distance) const {
        constexpr float k_nearest = 0.1f;
        return same_everywhere ? at_one_meter : at_one_meter / std::max(distance, k_nearest);
    }

    float at_one_meter = 0.0f;
    bool same_everywhere = false;
};

void Renderer::stream_material(const ModelAsset& model, const ModelPart& part,
                               float pixels_per_meter, bool in_view,
                               renderer::MeshMaterial& material) {
    if (m_streamed == nullptr || part.material >= model.streamed_materials.size() ||
        model.streamed.empty() || !m_streamed->gave(model.streamed.front())) {
        return;
    }
    const StreamedMaterial& textures = model.streamed_materials[part.material];
    // Where a part shows one place of a texture, such as a palette's, that place is sharp.
    const float texels = pixels_per_meter <= 0.0f   ? 0.0f
                         : part.uv_per_meter > 0.0f ? pixels_per_meter / part.uv_per_meter
                                                    : std::numeric_limits<float>::infinity();
    m_streamed->need(textures, texels, in_view);
    m_streamed->use(textures, material);
}

void Renderer::gather_plants(const World& world, const renderer::View& view,
                             const PixelsPerMeter& pixels) {
    // One by one, plants cost the processor time, so only the nearest are drawn.
    constexpr std::size_t k_most_as_meshes = 4000;
    const bool crowds = m_backend->draws_crowds();
    const core::Frustum seen = core::frustum_from(view.view_projection);
    static const MeshRenderer k_plain;
    m_plant_cells.clear();
    for (const auto [entity, plants] : world.registry().view<const Plants>().each()) {
        if (plants.model == nullptr || plants.grown == nullptr || plants.grown->copies.empty()) {
            continue;
        }
        if (!crowds || !plants.grown->buffer.has_value()) {
            for (const renderer::CrowdCell& cell : plants.grown->cells) {
                const float distance = core::length(nearest_in(cell.bounds, view.eye) - view.eye);
                if (distance < plants.reach && core::intersects(seen, cell.bounds)) {
                    m_plant_cells.push_back({distance, &plants, &cell});
                }
            }
            continue;
        }
        const ModelAsset& model = *plants.model;
        // As sharp as the nearest in view needs, or else the nearest.
        const bool streamed = !model.streamed_materials.empty();
        float nearest = plants.reach;
        bool in_view = false;
        for (const renderer::CrowdCell& cell : plants.grown->cells) {
            if (!streamed) {
                break;
            }
            const float distance = core::length(nearest_in(cell.bounds, view.eye) - view.eye);
            const bool shown = distance < plants.reach && core::intersects(seen, cell.bounds);
            if (shown == in_view ? distance < nearest : shown) {
                nearest = distance;
                in_view = shown;
            }
        }
        for (const ModelPart& part : model.parts) {
            if (part.skin >= 0) {
                continue;
            }
            renderer::MeshMaterial material = model.materials[part.material];
            if (streamed) {
                stream_material(model, part, nearest < plants.reach ? pixels.at(nearest) : 0.0f,
                                in_view, material);
            }
            material.base_color = multiply(
                material.base_color, core::Vec4{plants.tint.x, plants.tint.y, plants.tint.z, 1.0f});
            m_crowds.push_back(renderer::Crowd{.mesh = {.vertices = model.vertices.get(),
                                                        .indices = model.indices.get(),
                                                        .first_index = part.first_index,
                                                        .index_count = part.index_count,
                                                        .material = material,
                                                        .casts_shadows = plants.shadow_reach > 0.0f,
                                                        .bounds = part.bounds,
                                                        .lods = part.lods,
                                                        .takes_decals = false},
                                               .copies = plants.grown->buffer->get(),
                                               .cells = plants.grown->cells,
                                               .reach = plants.reach,
                                               .shadow_reach = plants.shadow_reach});
            use_shader(model, part, k_plain, m_crowds.back().mesh, true);
        }
    }

    std::ranges::stable_sort(m_plant_cells, {}, &PlantCell::distance);
    for (const PlantCell& near_by : m_plant_cells) {
        const Plants& plants = *near_by.plants;
        const ModelAsset& model = *plants.model;
        const std::span<const renderer::CrowdCopy> copies =
            std::span(plants.grown->copies).subspan(near_by.cell->first, near_by.cell->count);
        for (const renderer::CrowdCopy& copy : copies) {
            const float distance = core::length(copy.position - view.eye);
            if (distance >= plants.reach) {
                continue;
            }
            if (m_plants_as_meshes >= k_most_as_meshes) {
                return;
            }
            ++m_plants_as_meshes;
            // As hd_crowd_compute.slang has them shrink away.
            const float scale =
                copy.scale * std::min((plants.reach - distance) / (plants.reach * 0.2f), 1.0f);
            const core::Quat turn{
                copy.turn.x, copy.turn.y, copy.turn.z,
                std::sqrt(std::max(1.0f - core::dot(copy.turn, copy.turn), 0.0f))};
            const Mat4 place = core::transform(copy.position, turn, Vec3{scale, scale, scale});
            for (const ModelPart& part : model.parts) {
                if (part.skin >= 0) {
                    continue;
                }
                renderer::MeshMaterial material = model.materials[part.material];
                stream_material(model, part, pixels.at(distance) * scale, true, material);
                const Vec3 tint = plants.tint * copy.shade;
                material.base_color =
                    multiply(material.base_color, core::Vec4{tint.x, tint.y, tint.z, 1.0f});
                m_meshes.push_back(renderer::MeshDraw{
                    .vertices = model.vertices.get(),
                    .indices = model.indices.get(),
                    .first_index = part.first_index,
                    .index_count = part.index_count,
                    .model = place,
                    .material = material,
                    .casts_shadows = distance < plants.shadow_reach,
                    .bounds = part.bounds,
                    .lods = part.lods,
                    .takes_decals = false,
                });
                use_shader(model, part, k_plain, m_meshes.back(), false);
            }
        }
    }
}

void Renderer::gather_water(const World& world) {
    for (const auto [entity, transform, water] :
         world.registry().view<const WorldTransform, const Water>().each()) {
        const Mat4 to_world = room_to_world(transform.matrix);
        const core::Vec2 half = water.size * 0.5f;
        if (!m_backend->draws_water()) {
            if (water.flat == nullptr) {
                continue;
            }
            m_meshes.push_back(renderer::MeshDraw{
                .vertices = water.flat->vertices.get(),
                .indices = water.flat->indices.get(),
                .first_index = water.round ? water.flat->square_indices : 0,
                .index_count =
                    water.round ? water.flat->circle_indices : water.flat->square_indices,
                .model = to_world * core::scaling(Vec3{half.x, 1.0f, half.y}),
                .material = {.base_color = {water.color.x, water.color.y, water.color.z, 0.8f},
                             .roughness = std::max(water.roughness, 0.1f),
                             .alpha_mode = renderer::AlphaMode::Blend},
                .casts_shadows = false,
                .bounds = {Vec3{-1.0f, 0.0f, -1.0f}, Vec3{1.0f, 0.0f, 1.0f}},
                .takes_decals = false,
            });
            continue;
        }
        renderer::WaterSurface surface{.to_world = to_world,
                                       .half_size = half,
                                       .round = water.round,
                                       .color = water.color,
                                       .clarity = water.clarity,
                                       .roughness = water.roughness,
                                       .refraction = water.refraction,
                                       .foam = water.foam};
        const std::size_t count = std::min(water.raised.size(), surface.waves.size());
        for (std::size_t index = 0; index < count; ++index) {
            const water::Wave& wave = water.raised[index];
            const float steps = water::k_full_turn / wave.length;
            surface.waves[index] = {wave.way.x * steps, wave.way.y * steps,
                                    water::phase_at(wave, water.seconds), wave.height};
        }
        if (count > 0) {
            // As steep as the waves are, up to a light chop, and with the wind.
            float steepness = 0.0f;
            for (std::size_t index = 0; index < count; ++index) {
                steepness += water.raised[index].height / water.raised[index].length;
            }
            surface.ripples = std::min(steepness * 3.0f, 0.18f);
            const core::Vec2 way = water.raised.front().way;
            constexpr double k_repeats = 512.0;
            const auto drifted = [&](double speed, core::Vec2 toward) {
                return core::Vec2{
                    static_cast<float>(std::fmod(water.seconds * speed * toward.x, k_repeats)),
                    static_cast<float>(std::fmod(water.seconds * speed * toward.y, k_repeats))};
            };
            surface.drift = {drifted(0.35, way), drifted(0.22, core::Vec2{-way.y, way.x})};
        }
        m_water.push_back(surface);
    }
}

void Renderer::place_material_parameters() {
    // Every use of one material shares its bytes, which lets the renderer draw them together, and
    // each entity with parameters of its own gets a copy with those over it.
    std::unordered_map<const ModelMaterialShader*, std::size_t> shared;
    std::vector<std::size_t> places;
    places.reserve(m_material_uses.size());
    m_material_bytes.clear();
    for (const MaterialUse& use : m_material_uses) {
        const renderer::MaterialShaderInfo& info = use.material->shader->info;
        if (use.own == nullptr) {
            const auto [found, added] = shared.try_emplace(use.material, m_material_bytes.size());
            places.push_back(found->second);
            if (!added) {
                continue;
            }
        } else {
            places.push_back(m_material_bytes.size());
        }
        const std::size_t start = m_material_bytes.size();
        // Shaders without parameters still get a place of their own.
        m_material_bytes.resize(start + std::max<std::size_t>(info.size, sizeof(float)));
        const std::span<std::byte> bytes = std::span(m_material_bytes).subspan(start, info.size);
        write_material_defaults(info, bytes);
        write_material_parameters(info, use.material->parameters, bytes);
        if (use.own != nullptr) {
            write_material_parameters(info, *use.own, bytes);
        }
    }
    // Only now that the bytes have stopped moving.
    for (std::size_t index = 0; index < m_material_uses.size(); ++index) {
        const MaterialUse& use = m_material_uses[index];
        renderer::MeshDraw& draw = use.crowd ? m_crowds[use.mesh].mesh : m_meshes[use.mesh];
        draw.shader_parameters =
            std::span(m_material_bytes).subspan(places[index], use.material->shader->info.size);
    }
}

void Renderer::render(const World& world, rhi::CommandList& commands, platform::SurfaceSize size,
                      rhi::ClearColor clear_color) {
    DREAM_PROFILE_ZONE("Draw scene");
    m_last_stats = {};
    m_hidden = 0;
    if (m_backend == nullptr) {
        m_debug_lines.clear();
        return;
    }

    renderer::Frame frame{.size = size, .clear_color = clear_color};
    frame.color_filter = color_filter_matrix(m_color_filter);
    frame.material_time = static_cast<float>(
        m_material_time.value_or(m_app != nullptr ? m_app->running_seconds() : 0.0));
    m_meshes.clear();
    m_material_uses.clear();
    m_crowds.clear();
    m_water.clear();
    m_plants_as_meshes = 0;
    if (const std::optional<CameraView> camera = camera_view(world, size); camera.has_value()) {
        frame.view = renderer::View{.view_projection = camera->view_projection,
                                    .eye = camera->eye,
                                    .z_near = camera->z_near,
                                    .z_far = camera->z_far};
        if (m_sight != nullptr) {
            m_sight->look({.view_projection = camera->view_projection, .eye = camera->eye});
        }
        const auto hidden = [&](const core::Aabb& box) {
            const bool out = m_sight != nullptr && !m_sight->sees(box);
            m_hidden += out ? 1 : 0;
            return out;
        };
        // The box a light reaches.
        const auto reach = [](Vec3 position, float range) {
            const Vec3 half{range, range, range};
            return core::Aabb{position - half, position + half};
        };

        // The first environment lights the scene from its surroundings (ADR 0040).
        const auto environments = world.registry().view<const EnvironmentLight>();
        if (const Entity sky = environments.front(); sky != k_no_entity) {
            const EnvironmentLight& light = environments.get<const EnvironmentLight>(sky);
            if (light.map) {
                frame.environment =
                    renderer::Environment{.radiance = light.map->radiance.get(),
                                          .levels = light.map->levels,
                                          .intensity = light.intensity,
                                          .rotation = core::radians(light.rotation_degrees),
                                          .background = light.background,
                                          .to_sun = light.sun.toward,
                                          .sun_light = light.sun.light,
                                          .sun_radius = light.sun.radius};
            }
        }

        const auto lights = world.registry().view<const DirectionalLight>();
        if (const Entity light_entity = lights.front(); light_entity != k_no_entity) {
            const DirectionalLight& light = lights.get<const DirectionalLight>(light_entity);
            frame.sun = renderer::Sunlight{.direction = light.direction,
                                           .color = light.color,
                                           .intensity = light.intensity,
                                           .ambient = light.ambient,
                                           .casts_shadows = light.casts_shadows};
        }

        const auto fogs = world.registry().view<const Fog>();
        if (const Entity fog_entity = fogs.front(); fog_entity != k_no_entity) {
            const Fog& fog = fogs.get<const Fog>(fog_entity);
            frame.fog = renderer::Fog{.color = fog.color,
                                      .density = fog.density,
                                      .start = fog.start,
                                      .height = fog.height,
                                      .falloff = fog.falloff,
                                      .most = fog.most,
                                      .sky = fog.sky,
                                      .sun_color = fog.sun_color,
                                      .scattering = fog.scattering,
                                      .forwardness = fog.forwardness,
                                      .reach = fog.reach,
                                      .patchiness = fog.patchiness,
                                      .patch_size = fog.patch_size,
                                      .drift = fog.drift};
        }
        m_fog_patches.clear();
        for (const auto [entity, transform, patch] :
             world.registry().view<const WorldTransform, const FogPatch>().each()) {
            const Mat4 box = transform.matrix * core::scaling(patch.size);
            if (!(patch.density > 0.0f) || hidden(core::transformed(box, k_unit_box))) {
                continue;
            }
            m_fog_patches.push_back({.box = box,
                                     .round = patch.round,
                                     .color = patch.color,
                                     .glow = patch.glow,
                                     .density = patch.density,
                                     .edge = patch.edge,
                                     .patchiness = patch.patchiness,
                                     .patch_size = patch.patch_size,
                                     .drift = patch.drift});
        }
        frame.fog_patches = m_fog_patches;

        release_room_light();
        m_baked_light.clear();
        for (const auto [entity, transform, light] :
             world.registry().view<const WorldTransform, const BakedLight>().each()) {
            if (light.map == nullptr || !m_backend->draws_baked_light()) {
                continue;
            }
            const BakedLightAsset& map = *light.map;
            const Mat4 to_world = room_to_world(transform.matrix);
            const Vec3 around = map.half_size + Vec3{light.fade, light.fade, light.fade};
            if (hidden(core::transformed(to_world, core::Aabb{around * -1.0f, around}))) {
                continue;
            }
            const renderer::BakedRoomId id = room_light(map);
            const std::optional<Mat4> to_room = core::inverse(to_world);
            if (id != 0 && to_room.has_value()) {
                m_baked_light.push_back({.room = id,
                                         .to_room = *to_room,
                                         .half_size = map.half_size,
                                         .inset = map.inset,
                                         .fade = light.fade,
                                         .brightness = light.brightness,
                                         .eye = map.eye});
            }
        }
        frame.baked_light = m_baked_light;

        const auto gradings = world.registry().view<const ColorGrading>();
        if (const Entity look = gradings.front(); look != k_no_entity) {
            const ColorGrading& grading = gradings.get<const ColorGrading>(look);
            frame.grading = renderer::ColorGrading{
                .exposure = grading.exposure,
                .temperature = grading.temperature,
                .tint = grading.tint,
                .contrast = grading.contrast,
                .saturation = grading.saturation,
                .lift = grading.lift,
                .gamma = grading.gamma,
                .gain = grading.gain,
                .table = grading.table ? grading.table->texture.get() : rhi::TextureHandle{},
                .table_size = grading.table ? grading.table->height : 0,
                .table_strength = grading.table_strength};
        }

        const auto winds = world.registry().view<const Wind>();
        if (const Entity wind_entity = winds.front(); wind_entity != k_no_entity) {
            const Wind& wind = winds.get<const Wind>(wind_entity);
            frame.wind = renderer::Wind{
                .direction = wind.direction, .strength = wind.strength, .gusts = wind.gusts};
        }

        const PixelsPerMeter pixels(*frame.view, size);
        const core::Frustum seen = core::frustum_from(frame.view->view_projection);
        for (const auto [entity, transform, mesh] :
             world.registry().view<const WorldTransform, const MeshRenderer>().each()) {
            if (mesh.model == nullptr) {
                continue;
            }
            const ModelAsset& model = *mesh.model;
            const Animator* const animator = world.registry().try_get<Animator>(entity);
            // The entity's number, and the part's among the model's (ADR 0163).
            std::uint64_t id = (static_cast<std::uint64_t>(entt::to_integral(entity)) + 1) << 24;
            // Whether an earlier part's drawing gave the entity its new shape.
            bool reshaped = false;
            for (const ModelPart& part : model.parts) {
                ++id;
                renderer::MeshMaterial material = model.materials[part.material];
                material.base_color = multiply(material.base_color, mesh.tint);
                // A skinned part takes its animator's pose, or the rest pose, and a box around it
                // as posed, from its joints' boxes (ADR 0036).
                std::span<const Mat4> joints;
                core::Aabb bounds = part.bounds;
                if (part.skin >= 0 && static_cast<std::size_t>(part.skin) < model.skins.size()) {
                    const auto skin = static_cast<std::size_t>(part.skin);
                    joints = animator != nullptr && skin < animator->skinning.size() &&
                                     !animator->skinning[skin].empty()
                                 ? std::span<const Mat4>(animator->skinning[skin])
                                 : std::span<const Mat4>(model.rest_skinning[skin]);
                    if (!part.joint_bounds.empty()) {
                        bounds = {};
                        for (const JointBounds& joint : part.joint_bounds) {
                            if (joint.joint < joints.size()) {
                                const core::Aabb moved =
                                    core::transformed(joints[joint.joint], joint.bounds);
                                bounds.add(moved.min);
                                bounds.add(moved.max);
                            }
                        }
                    }
                }
                m_meshes.push_back(renderer::MeshDraw{
                    .vertices = model.vertices.get(),
                    .indices = model.indices.get(),
                    .first_index = part.first_index,
                    .index_count = part.index_count,
                    .model = transform.matrix,
                    .material = material,
                    .casts_shadows = mesh.casts_shadows,
                    .bounds = bounds,
                    .lods = part.lods,
                    .joint_matrices = joints,
                    .id = id,
                    .takes_decals = mesh.takes_decals,
                    .clusters = model.clusters_of(part),
                    .vertex_count = model.vertex_count,
                });
                renderer::MeshDraw& draw = m_meshes.back();
                const bool has_shader = part.material < model.material_shaders.size();
                if (m_sight != nullptr) {
                    // Still given to the renderer, even without a shadow: its kept shadows
                    // (ADR 0061) tell casters by their place in the list. With room for the moves
                    // of its shader, which is set below.
                    const float moves =
                        has_shader ? model.material_shaders[part.material].moves : 0.0f;
                    const Vec3 room{moves, moves, moves};
                    draw.in_sight =
                        bounds.empty() ||
                        !hidden(core::transformed(
                            transform.matrix, core::Aabb{bounds.min - room, bounds.max + room}));
                }
                if (part.reshapes && m_faces != nullptr) {
                    const core::Aabb box = core::transformed(transform.matrix, bounds);
                    const bool in_view =
                        draw.in_sight && (box.empty() || core::intersects(seen, box));
                    if (const auto shaped =
                            m_faces->shaped(world, entity, mesh, in_view, commands)) {
                        const ModelShapes::Part& own =
                            model.shapes
                                .parts[static_cast<std::size_t>(&part - model.parts.data())];
                        draw.vertices = shaped->vertices;
                        draw.vertex_count =
                            static_cast<std::uint32_t>(model.shapes.vertices.size());
                        draw.indices = model.shape_indices->get();
                        draw.first_index = own.first_index;
                        draw.lods = own.lods;
                        reshaped = reshaped || shaped->changed;
                        draw.reshaped = reshaped;
                    }
                }
                use_shader(model, part, mesh, draw, false);
                if (!model.streamed_materials.empty()) {
                    const core::Aabb box = core::transformed(transform.matrix, bounds);
                    const float distance =
                        box.empty()
                            ? 0.0f
                            : core::length(nearest_in(box, frame.view->eye) - frame.view->eye);
                    stream_material(model, part,
                                    pixels.at(distance) * largest_scale(transform.matrix),
                                    draw.in_sight && (box.empty() || core::intersects(seen, box)),
                                    draw.material);
                }
            }
        }
        gather_plants(world, *frame.view, pixels);
        gather_water(world);
        place_material_parameters();
        frame.meshes = m_meshes;
        frame.crowds = m_crowds;
        frame.water = m_water;

        // Point and spot lights, where their entities are (ADR 0037).
        m_lights.clear();
        for (const auto [entity, transform, light] :
             world.registry().view<const WorldTransform, const PointLight>().each()) {
            if (hidden(reach(core::transform_point(transform.matrix, Vec3{}), light.range))) {
                continue;
            }
            m_lights.push_back(renderer::Light{
                .type = renderer::LightType::Point,
                .position = core::transform_point(transform.matrix, Vec3{}),
                .color = light.color,
                .intensity = light.intensity,
                .range = light.range,
                .casts_shadows = light.casts_shadows});
        }
        for (const auto [entity, transform, light] :
             world.registry().view<const WorldTransform, const SpotLight>().each()) {
            if (hidden(reach(core::transform_point(transform.matrix, Vec3{}), light.range))) {
                continue;
            }
            const Vec3 forward =
                core::transform_direction(transform.matrix, Vec3{0.0f, 0.0f, -1.0f});
            m_lights.push_back(renderer::Light{
                .type = renderer::LightType::Spot,
                .position = core::transform_point(transform.matrix, Vec3{}),
                .direction = core::length(forward) > 0.0f ? core::normalized(forward)
                                                          : Vec3{0.0f, 0.0f, -1.0f},
                .color = light.color,
                .intensity = light.intensity,
                .range = light.range,
                .inner_angle = core::radians(light.inner_angle),
                .outer_angle = core::radians(light.outer_angle),
                .casts_shadows = light.casts_shadows,
                .pattern = light.pattern ? light.pattern->texture.get() : rhi::TextureHandle{},
                .right = core::transform_direction(transform.matrix, Vec3{1.0f, 0.0f, 0.0f})});
        }
        frame.lights = m_lights;

        // Decals (ADR 0165), the ones to go over the others last, and those of one order always in
        // the same order.
        m_ordered_decals.clear();
        for (const auto [entity, transform, decal] :
             world.registry().view<const WorldTransform, const Decal>().each()) {
            const Mat4 box = transform.matrix * core::scaling(decal.size);
            if (hidden(core::transformed(box, k_unit_box))) {
                continue;
            }
            m_ordered_decals.emplace_back(
                decal.order,
                renderer::Decal{
                    .box = box,
                    .color = decal.color,
                    .texture = decal.texture ? decal.texture->texture.get() : rhi::TextureHandle{},
                    .normal_texture = decal.normal_texture ? decal.normal_texture->texture.get()
                                                           : rhi::TextureHandle{},
                    .normal_scale = decal.normal_scale,
                    .roughness = decal.roughness,
                    .fade_angle = core::radians(decal.fade_angle)});
        }
        std::ranges::stable_sort(m_ordered_decals, {},
                                 &std::pair<std::int32_t, renderer::Decal>::first);
        m_decals.clear();
        for (const auto& ordered : m_ordered_decals) {
            m_decals.push_back(ordered.second);
        }
        frame.decals = m_decals;

        // Particles, as Particles::update left them (ADR 0038). A module that moves them on the
        // GPU records that work now, before the scene's passes, and gives where they are
        // (ADR 0066).
        m_particles.clear();
        m_trails.clear();
        for (const auto [entity, transform, emitter] :
             world.registry().view<const WorldTransform, const ParticleEmitter>().each()) {
            const rhi::TextureHandle texture =
                emitter.texture ? emitter.texture->texture.get() : rhi::TextureHandle{};
            if (emitter.gpu_system != nullptr) {
                const particles::GpuParticles drawn =
                    emitter.gpu_system->record(emitter.gpu_emitter, commands);
                if (drawn.instances.is_valid() && drawn.count > 0) {
                    m_particles.push_back(renderer::ParticleBatch{
                        .texture = texture,
                        .blend = emitter.blend,
                        .gpu_instances = drawn.instances,
                        .gpu_count = drawn.count,
                        .gpu_first = drawn.first,
                        .gpu_slots = drawn.slots,
                        .gpu_origin = core::transform_point(transform.matrix, Vec3{})});
                }
                if (drawn.trails.is_valid() && drawn.count > 0 && drawn.trail_points >= 2) {
                    m_trails.push_back(renderer::TrailBatch{.blend = emitter.blend,
                                                            .gpu_trails = drawn.trails,
                                                            .gpu_count = drawn.count,
                                                            .gpu_points = drawn.trail_points,
                                                            .gpu_first = drawn.first,
                                                            .gpu_slots = drawn.slots});
                }
            } else if (!emitter.particles.empty()) {
                m_particles.push_back(renderer::ParticleBatch{
                    .particles = emitter.particles, .texture = texture, .blend = emitter.blend});
            }
        }
        frame.particles = m_particles;

        // Trails, of particles and of moving entities (ADR 0057), as Particles::update left them,
        // after those of particles moved on the GPU.
        for (const auto [entity, emitter] : world.registry().view<const ParticleEmitter>().each()) {
            if (!emitter.trail_lengths.empty()) {
                m_trails.push_back(renderer::TrailBatch{
                    .points = emitter.trail_points,
                    .lengths = emitter.trail_lengths,
                    .texture = rhi::TextureHandle{},
                    .blend = emitter.blend});
            }
        }
        for (const auto [entity, trail] : world.registry().view<const Trail>().each()) {
            if (trail.length >= 2) {
                m_trails.push_back(renderer::TrailBatch{
                    .points = trail.points,
                    .lengths = std::span(&trail.length, 1),
                    .texture = trail.texture ? trail.texture->texture.get() : rhi::TextureHandle{},
                    .blend = trail.blend});
            }
        }
        frame.trails = m_trails;
        frame.lines = m_debug_lines.vertices();
    }

    // 2D sprites and tile maps, through the first 2D camera (ADR 0039).
    frame.sprite_view = camera_2d_view(world, size);
    m_sprite_quads.clear();
    m_sprite_batches.clear();
    if (frame.sprite_view.has_value()) {
        gather_sprites(world, *frame.sprite_view, m_sprite_quads, m_sprite_batches,
                       *m_sprite_scratch);
        frame.sprites = m_sprite_batches;
    }
    // Lines need a camera: the 3D one, or else the 2D one.
    if (!frame.view.has_value() && frame.sprite_view.has_value()) {
        frame.lines = m_debug_lines.vertices();
    }

    std::array<renderer::UiLayer, static_cast<std::size_t>(UiLayer::Count)> layers{};
    for (std::size_t layer = 0; layer < layers.size(); ++layer) {
        layers[layer] = renderer::UiLayer{.list = &m_ui_layers[layer], .offset = m_ui_offsets[layer]};
    }
    frame.ui_layers = layers;
    frame.ui_texture = [this](ui::TextureId texture) {
        return m_ui_textures != nullptr ? m_ui_textures->find(texture) : rhi::TextureHandle{};
    };

    m_last_stats = m_backend->render(commands, frame);
    m_debug_lines.clear();
    DREAM_PROFILE_VALUE("Draw calls", m_last_stats.draws);
    DREAM_PROFILE_VALUE("Shadow casters", m_last_stats.shadow_casters);
    DREAM_PROFILE_VALUE("Culled parts", m_last_stats.culled);
    DREAM_PROFILE_VALUE("Out of sight", m_hidden);
    DREAM_PROFILE_VALUE("Debug lines", m_last_stats.lines);
    DREAM_PROFILE_VALUE("Particles", m_last_stats.particles);
    DREAM_PROFILE_VALUE("Sprites", m_last_stats.sprites);
    DREAM_PROFILE_VALUE("UI draw commands", m_last_stats.ui_commands);
}

} // namespace dream::runtime
