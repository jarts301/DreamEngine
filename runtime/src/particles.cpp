#include "dream/runtime/particles.h"

#include "dream/core/config.h"
#include "dream/core/fields.h"
#include "dream/core/log.h"
#include "dream/core/math/vector.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/scene_loader.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

// A setting that is one number for every particle, or [min, max] to pick from.
core::Result<particles::Range> read_range(const ComponentData& data, std::string_view key,
                                          particles::Range fallback, float scale = 1.0f) {
    if (!data.has(key)) {
        return fallback;
    }
    if (const core::Result<float> single = data.number(key, 0.0f); single.has_value()) {
        return particles::Range{single.value() * scale, single.value() * scale};
    }
    const core::Result<core::Vec2> pair = data.vec2(key, {});
    if (!pair.has_value()) {
        return scene_error(std::format("'{}' must be a number or [min, max]", key));
    }
    return particles::Range{pair.value().x * scale, pair.value().y * scale};
}

// A curve over a particle's life (ADR 0054), written flat as a scene file's lists are: time and
// value, time and value, ... or for a color, time and red, green and blue. Times go from 0 to 1, in
// order.
core::Result<std::vector<float>> read_keys(const ComponentData& data, std::string_view key,
                                           std::size_t per_key, std::string_view shape) {
    const core::Result<std::vector<float>> numbers = data.numbers(key);
    if (!numbers.has_value()) {
        return scene_error(std::format("'{}' must be a list of {}", key, shape));
    }
    const std::vector<float>& values = numbers.value();
    const std::size_t count = values.size() / per_key;
    if (values.empty() || values.size() % per_key != 0 || count > particles::k_max_curve_keys) {
        return scene_error(std::format("'{}' must be a list of {}: from 1 to {} keys", key, shape,
                                       particles::k_max_curve_keys));
    }
    float last = 0.0f;
    for (std::size_t index = 0; index < count; ++index) {
        const float time = values[index * per_key];
        if (!(time >= last && time <= 1.0f)) {
            return scene_error(std::format("'{}': its times go from 0 to 1, in order", key));
        }
        last = time;
        for (std::size_t part = 1; part < per_key; ++part) {
            if (!(values[index * per_key + part] >= 0.0f)) {
                return scene_error(std::format("'{}': its values must be 0 or more", key));
            }
        }
    }
    return values;
}

core::Result<particles::Curve> read_curve(const ComponentData& data, std::string_view key) {
    particles::Curve curve;
    if (!data.has(key)) {
        return curve;
    }
    const core::Result<std::vector<float>> values =
        read_keys(data, key, 2, "time and value pairs, such as [0.0, 1.0, 1.0, 0.0]");
    if (!values.has_value()) {
        return values.error();
    }
    for (std::size_t index = 0; index * 2 < values.value().size(); ++index) {
        curve.keys[index] = particles::CurveKey{.time = values.value()[index * 2],
                                                .value = values.value()[index * 2 + 1]};
    }
    curve.count = static_cast<std::uint32_t>(values.value().size() / 2);
    return curve;
}

core::Result<particles::ColorCurve> read_color_curve(const ComponentData& data,
                                                     std::string_view key) {
    particles::ColorCurve curve;
    if (!data.has(key)) {
        return curve;
    }
    const core::Result<std::vector<float>> values = read_keys(
        data, key, 4, "a time and a color, four numbers a key, such as [0.0, 1.0, 0.5, 0.2]");
    if (!values.has_value()) {
        return values.error();
    }
    const std::vector<float>& v = values.value();
    for (std::size_t index = 0; index * 4 < v.size(); ++index) {
        curve.keys[index] = particles::ColorKey{
            .time = v[index * 4],
            .value = core::Vec3{v[index * 4 + 1], v[index * 4 + 2], v[index * 4 + 3]}};
    }
    curve.count = static_cast<std::uint32_t>(v.size() / 4);
    return curve;
}

core::Result<particles::EmitterShape> read_shape(std::string_view name) {
    if (name == "point") {
        return particles::EmitterShape::Point;
    }
    if (name == "sphere") {
        return particles::EmitterShape::Sphere;
    }
    if (name == "box") {
        return particles::EmitterShape::Box;
    }
    if (name == "cone") {
        return particles::EmitterShape::Cone;
    }
    return scene_error(std::format(
        "A particle emitter's shape is \"point\", \"sphere\", \"box\" or \"cone\", not \"{}\"", name));
}

// The settings an emitter takes; in an effect file, also its `position` from the effect's middle.
core::Result<void> check_emitter_keys(const ComponentData& data, bool in_effect) {
    if (in_effect) {
        return data.check_keys({"texture",     "blend",       "emitting",    "time_scale", "rate",      "burst",
             "duration",    "loop",        "max_particles", "shape",    "extents",   "radius",
             "cone_angle",  "lifetime",    "speed",       "size",       "end_size",  "rotation",
             "spin",        "start_color", "start_alpha", "end_color",  "end_alpha", "gravity",
             "drag",        "local_space", "seed",       "position",       "color_over_life", "alpha_over_life",
             "size_over_life", "speed_over_life", "frame_columns", "frame_rows", "frame_count",
             "frame_rate", "random_start_frame", "trail_seconds", "trail_points", "trail_width"});
    }
    return data.check_keys({"texture",     "blend",       "emitting",    "time_scale", "rate",      "burst",
             "duration",    "loop",        "max_particles", "shape",    "extents",   "radius",
             "cone_angle",  "lifetime",    "speed",       "size",       "end_size",  "rotation",
             "spin",        "start_color", "start_alpha", "end_color",  "end_alpha", "gravity",
             "drag",        "local_space", "seed",       "color_over_life", "alpha_over_life",
             "size_over_life", "speed_over_life", "frame_columns", "frame_rows", "frame_count",
             "frame_rate", "random_start_frame", "trail_seconds", "trail_points", "trail_width"});
}

// An emitter from a table of settings: a scene's "particle_emitter", or an effect file's emitter.
core::Result<ParticleEmitter> read_emitter(const ComponentData& data, AssetManager& assets) {
    ParticleEmitter emitter;
    particles::EmitterDesc& desc = emitter.desc;

    SettingReader read(data);

    std::string texture;
    std::string blend = "alpha";
    std::string shape = "point";
    read.text("texture", texture);
    read.text("blend", blend);
    read.text("shape", shape);
    read.flag("emitting", emitter.emitting);
    read.number("time_scale", emitter.time_scale);
    read.number("rate", desc.rate);
    float frame_columns = static_cast<float>(desc.frame_columns);
    float frame_rows = static_cast<float>(desc.frame_rows);
    float frame_count = static_cast<float>(desc.frame_count);
    read.number("frame_columns", frame_columns);
    read.number("frame_rows", frame_rows);
    read.number("frame_count", frame_count);
    read.number("frame_rate", desc.frame_rate);
    read.flag("random_start_frame", desc.random_start_frame);
    float trail_points = static_cast<float>(desc.trail_points);
    read.number("trail_seconds", desc.trail_seconds);
    read.number("trail_points", trail_points);
    read.number("trail_width", desc.trail_width);
    float burst = static_cast<float>(desc.burst);
    float max_particles = static_cast<float>(desc.max_particles);
    float seed = static_cast<float>(desc.seed);
    read.number("burst", burst);
    read.number("max_particles", max_particles);
    read.number("seed", seed);
    read.number("duration", desc.duration);
    read.flag("loop", desc.loop);
    read.vec3("extents", desc.extents);
    float radius = desc.extents.x;
    read.number("radius", radius);
    float cone_degrees = desc.cone_angle * 180.0f / core::k_pi;
    read.number("cone_angle", cone_degrees);
    read.take([&] { return read_range(data, "lifetime", desc.lifetime); }, desc.lifetime);
    read.take([&] { return read_range(data, "speed", desc.speed); }, desc.speed);
    read.take([&] { return read_range(data, "size", desc.size); }, desc.size);
    read.number("end_size", desc.end_size);
    // Degrees in the file, radians in the settings.
    read.take([&] { return read_range(data, "rotation", {}, core::k_pi / 180.0f); }, desc.rotation);
    read.take([&] { return read_range(data, "spin", {}, core::k_pi / 180.0f); }, desc.spin);
    core::Vec3 start_color{desc.start_color.x, desc.start_color.y, desc.start_color.z};
    core::Vec3 end_color{desc.end_color.x, desc.end_color.y, desc.end_color.z};
    read.vec3("start_color", start_color);
    read.vec3("end_color", end_color);
    read.number("start_alpha", desc.start_color.w);
    read.number("end_alpha", desc.end_color.w);
    read.vec3("gravity", desc.gravity);
    read.number("drag", desc.drag);
    read.flag("local_space", desc.local_space);
    read.take([&] { return read_color_curve(data, "color_over_life"); }, desc.color_over_life);
    read.take([&] { return read_curve(data, "alpha_over_life"); }, desc.alpha_over_life);
    read.take([&] { return read_curve(data, "size_over_life"); }, desc.size_over_life);
    read.take([&] { return read_curve(data, "speed_over_life"); }, desc.speed_over_life);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done.error();
    }

    for (const float count : {burst, max_particles, seed}) {
        if (!(count >= 0.0f && count <= 4294967295.0f) || count != std::floor(count)) {
            return scene_error("A particle emitter's burst, max_particles and seed are whole "
                               "numbers, 0 or more");
        }
    }
    // A flipbook's grid, and the frames it uses: whole numbers, the grid of at least one.
    for (const float count : {frame_columns, frame_rows, frame_count}) {
        if (!(count >= 0.0f && count <= 4096.0f) || count != std::floor(count)) {
            return scene_error("A particle emitter's frame_columns, frame_rows and frame_count are "
                               "whole numbers");
        }
    }
    if (frame_columns < 1.0f || frame_rows < 1.0f) {
        return scene_error("A particle emitter's frame_columns and frame_rows must be 1 or more");
    }
    desc.frame_columns = static_cast<std::uint32_t>(frame_columns);
    desc.frame_rows = static_cast<std::uint32_t>(frame_rows);
    desc.frame_count = static_cast<std::uint32_t>(frame_count);
    if (!(trail_points >= 2.0f && trail_points <= 32.0f) ||
        trail_points != std::floor(trail_points)) {
        return scene_error("A particle emitter's trail_points is a whole number from 2 to 32");
    }
    if (!(desc.trail_seconds >= 0.0f) || !(desc.trail_width >= 0.0f)) {
        return scene_error("A particle emitter's trail_seconds and trail_width must be 0 or more");
    }
    desc.trail_points = static_cast<std::uint32_t>(trail_points);
    desc.burst = static_cast<std::uint32_t>(burst);
    desc.max_particles = static_cast<std::uint32_t>(max_particles);
    desc.seed = static_cast<std::uint32_t>(seed);
    if (data.has("radius")) {
        desc.extents.x = radius;
    }
    desc.cone_angle = cone_degrees * core::k_pi / 180.0f;
    desc.start_color = core::Vec4{start_color.x, start_color.y, start_color.z, desc.start_color.w};
    desc.end_color = core::Vec4{end_color.x, end_color.y, end_color.z, desc.end_color.w};
    if (!(emitter.time_scale >= 0.0f)) {
        return scene_error("A particle emitter's time_scale must be 0 or more");
    }

    const core::Result<particles::EmitterShape> shape_value = read_shape(shape);
    if (!shape_value.has_value()) {
        return shape_value.error();
    }
    desc.shape = shape_value.value();
    if (blend == "alpha") {
        emitter.blend = renderer::ParticleBlend::Alpha;
    } else if (blend == "additive") {
        emitter.blend = renderer::ParticleBlend::Additive;
    } else {
        return scene_error(std::format(
            "A particle emitter's blend is \"alpha\" or \"additive\", not \"{}\"", blend));
    }

    if (!texture.empty()) {
        core::Result<AssetRef<TextureAsset>> loaded = assets.load<TextureAsset>(texture);
        if (!loaded.has_value()) {
            return core::Error{loaded.error().code,
                               std::format("Particle texture '{}': {} (is the Renderer initialized "
                                           "before scenes load?)",
                                           texture, loaded.error().message)};
        }
        emitter.texture = std::move(loaded).value();
    }
    return emitter;
}

core::Result<void> read_particle_emitter(ComponentContext& context) {
    if (core::Result<void> known = check_emitter_keys(context.data, false); !known.has_value()) {
        return known;
    }
    core::Result<ParticleEmitter> emitter = read_emitter(context.data, context.assets);
    if (!emitter.has_value()) {
        return emitter.error();
    }
    context.world.registry().emplace_or_replace<ParticleEmitter>(context.entity,
                                                                std::move(emitter).value());
    return {};
}

// An effect file (ADR 0056): its emitters, in order of their names, and its light.
core::Result<ParticleEffectAsset> load_effect(AssetLoadContext& context) {
    const auto fail = [&](std::string_view message) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Particle effect '{}': {}", context.path, message)};
    };
    const core::Result<std::vector<std::byte>> bytes = context.files.read(context.path);
    if (!bytes.has_value()) {
        return bytes.error();
    }
    const core::Result<core::Config> config = core::Config::parse(std::string_view(
        reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    if (!config.has_value()) {
        return fail(config.error().message);
    }
    const ComponentData top(config.value(), "");
    if (core::Result<void> known = top.check_keys({"emitters", "light"}); !known.has_value()) {
        return fail(known.error().message);
    }
    ParticleEffectAsset effect;
    for (const std::string_view name : config.value().tables_in("emitters")) {
        const ComponentData data(config.value(), std::format("emitters.{}", name));
        if (core::Result<void> known = check_emitter_keys(data, true); !known.has_value()) {
            return fail(std::format("emitter '{}': {}", name, known.error().message));
        }
        core::Result<ParticleEmitter> emitter = read_emitter(data, context.assets);
        core::Result<core::Vec3> position = data.vec3("position", core::Vec3{});
        if (!emitter.has_value() || !position.has_value()) {
            return fail(std::format("emitter '{}': {}", name,
                                    (!emitter.has_value() ? emitter.error() : position.error())
                                        .message));
        }
        effect.emitters.push_back(ParticleEffectAsset::Part{.name = std::string(name),
                                                            .emitter = std::move(emitter).value(),
                                                            .position = position.value()});
    }
    if (config.value().contains("light") || !config.value().keys_in("light").empty()) {
        const ComponentData data(config.value(), "light");
        if (core::Result<void> known =
                data.check_keys({"color", "intensity", "range", "position"});
            !known.has_value()) {
            return fail(std::format("light: {}", known.error().message));
        }
        PointLight light;
        SettingReader read(data);
        read.vec3("color", light.color);
        read.number("intensity", light.intensity);
        read.number("range", light.range);
        read.vec3("position", effect.light_position);
        if (core::Result<void> done = read.result(); !done.has_value()) {
            return fail(std::format("light: {}", done.error().message));
        }
        if (!(light.intensity >= 0.0f) || !(light.range > 0.0f)) {
            return fail("light: its intensity must be 0 or more, and its range above 0");
        }
        effect.light = light;
    }
    if (effect.emitters.empty()) {
        return fail("it has no [emitters.<name>] tables");
    }
    return effect;
}

core::Result<void> read_trail(ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys(
            {"seconds", "width", "end_width", "color", "alpha", "end_color", "end_alpha",
             "min_distance", "texture", "blend", "emitting"});
        !known.has_value()) {
        return known;
    }
    Trail trail;
    SettingReader read(context.data);
    core::Vec3 color{trail.color.x, trail.color.y, trail.color.z};
    core::Vec3 end_color{trail.end_color.x, trail.end_color.y, trail.end_color.z};
    std::string texture;
    std::string blend = "additive";
    read.number("seconds", trail.seconds);
    read.number("width", trail.width);
    read.number("end_width", trail.end_width);
    read.vec3("color", color);
    read.number("alpha", trail.color.w);
    read.vec3("end_color", end_color);
    read.number("end_alpha", trail.end_color.w);
    read.number("min_distance", trail.min_distance);
    read.text("texture", texture);
    read.text("blend", blend);
    read.flag("emitting", trail.emitting);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    trail.color = core::Vec4{color.x, color.y, color.z, trail.color.w};
    trail.end_color = core::Vec4{end_color.x, end_color.y, end_color.z, trail.end_color.w};
    if (!(trail.seconds > 0.0f) || !(trail.width >= 0.0f) || !(trail.end_width >= 0.0f) ||
        !(trail.min_distance >= 0.0f)) {
        return scene_error("A trail's seconds must be above 0, and its widths and min_distance 0 "
                           "or more");
    }
    if (blend == "additive") {
        trail.blend = renderer::ParticleBlend::Additive;
    } else if (blend == "alpha") {
        trail.blend = renderer::ParticleBlend::Alpha;
    } else {
        return scene_error(
            std::format("A trail's blend is \"additive\" or \"alpha\", not \"{}\"", blend));
    }
    if (!texture.empty()) {
        core::Result<AssetRef<TextureAsset>> loaded = context.assets.load<TextureAsset>(texture);
        if (!loaded.has_value()) {
            return core::Error{loaded.error().code,
                               std::format("Trail texture '{}': {}", texture,
                                           loaded.error().message)};
        }
        trail.texture = std::move(loaded).value();
    }
    context.world.registry().emplace_or_replace<Trail>(context.entity, std::move(trail));
    return {};
}

core::Result<void> read_particle_effect(ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({"file", "emitting", "time_scale"});
        !known.has_value()) {
        return known;
    }
    ParticleEffect effect;
    std::string file;
    SettingReader read(context.data);
    read.text("file", file);
    read.flag("emitting", effect.emitting);
    read.number("time_scale", effect.time_scale);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    if (file.empty()) {
        return scene_error("A particle effect needs a `file`, such as "
                           "\"assets:/effects/campfire.effect\"");
    }
    if (!(effect.time_scale >= 0.0f)) {
        return scene_error("A particle effect's time_scale must be 0 or more");
    }
    core::Result<AssetRef<ParticleEffectAsset>> loaded =
        context.assets.load<ParticleEffectAsset>(file);
    if (!loaded.has_value()) {
        return loaded.error();
    }
    effect.effect = std::move(loaded).value();
    context.world.registry().emplace_or_replace<ParticleEffect>(context.entity, std::move(effect));
    return build_particle_effect(context.world, context.entity);
}

} // namespace

core::Result<void> build_particle_effect(World& world, Entity entity) {
    Registry& registry = world.registry();
    ParticleEffect* const effect = registry.try_get<ParticleEffect>(entity);
    if (effect == nullptr || !effect->effect) {
        return core::Error{core::ErrorCode::InvalidArgument, "The entity has no particle effect"};
    }
    for (const Entity part : effect->parts) {
        world.destroy_entity(part);
    }
    effect->parts.clear();
    const auto add_child = [&](const std::string& name, core::Vec3 position) -> core::Result<Entity> {
        const Entity child = world.create_entity(name);
        registry.get<Transform>(child).position = position;
        if (core::Result<void> parented = world.set_parent(child, entity); !parented.has_value()) {
            world.destroy_entity(child);
            return parented.error();
        }
        effect->parts.push_back(child);
        return child;
    };
    const ParticleEffectAsset& asset = *effect->effect;
    for (const ParticleEffectAsset::Part& part : asset.emitters) {
        core::Result<Entity> child = add_child(part.name, part.position);
        if (!child.has_value()) {
            return child.error();
        }
        ParticleEmitter emitter = part.emitter;
        emitter.emitting = emitter.emitting && effect->emitting;
        emitter.time_scale *= effect->time_scale;
        registry.emplace<ParticleEmitter>(child.value(), std::move(emitter));
    }
    if (asset.light.has_value()) {
        core::Result<Entity> child = add_child("light", asset.light_position);
        if (!child.has_value()) {
            return child.error();
        }
        registry.emplace<PointLight>(child.value(), *asset.light);
    }
    effect->built_version = effect->effect.version();
    effect->built = true;
    return {};
}

Particles::Particles() = default;

Particles::~Particles() {
    for (auto& [key, live] : m_live) {
        release(live);
    }
}

core::Result<void> Particles::initialize(App& app) {
    core::Result<std::unique_ptr<particles::ParticleSystem>> system =
        app.create_module<particles::ParticleSystem>();
    if (!system.has_value()) {
        return system.error();
    }
    core::Result<void> ready = initialize(app, std::move(system).value());
    if (ready.has_value()) {
        return ready;
    }
    // A module that can't work with the game's device, such as 'gpu' on one whose vertex shaders
    // can't read storage buffers, gives way to the next one listed, as in ["gpu", "cpu", "null"]
    // (ADR 0066). The first module made is the one just tried.
    std::vector<std::unique_ptr<particles::ParticleSystem>> listed =
        app.create_modules<particles::ParticleSystem>();
    for (std::size_t next = 1; next < listed.size(); ++next) {
        DREAM_LOG_WARNING("The particle module listed before can't be used ({}), so the next one "
                          "listed is",
                          ready.error().message);
        ready = initialize(app, std::move(listed[next]));
        if (ready.has_value()) {
            return ready;
        }
    }
    return ready;
}

core::Result<void> Particles::initialize(App& app,
                                         std::unique_ptr<particles::ParticleSystem> system) {
    if (system == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Particles needs a module"};
    }
    for (auto& [key, live] : m_live) {
        release(live);
    }
    m_live.clear();
    m_system = std::move(system);
    // A module that moves particles on the GPU makes its work on the game's device (ADR 0066).
    if (rhi::Device* const device = app.device()) {
        const core::Result<void> attached =
            m_system->attach(*device, [&app](std::string_view path) {
                return app.files().read(path);
            });
        if (!attached.has_value()) {
            m_system.reset();
            return attached.error();
        }
    } else if (m_system->on_gpu()) {
        m_system.reset();
        return core::Error{core::ErrorCode::InvalidArgument,
                           "The particle module moves particles on the GPU, and the game has no "
                           "graphics device"};
    }
    app.scenes().register_component("particle_emitter", &read_particle_emitter);
    app.scenes().register_component("trail", &read_trail);
    app.assets().register_loader<ParticleEffectAsset>(&load_effect);
    app.scenes().register_component(
        "particle_effect", &read_particle_effect,
        {core::FieldInfo{.name = "file",
                         .kind = core::FieldKind::Asset,
                         .fallback = std::string(),
                         .help = "An effect file, such as assets:/effects/campfire.effect"},
         core::FieldInfo{.name = "emitting", .kind = core::FieldKind::Flag, .fallback = true},
         core::FieldInfo{.name = "time_scale",
                         .kind = core::FieldKind::Number,
                         .fallback = 1.0,
                         .minimum = 0.0f,
                         .maximum = 4.0f}});
    return {};
}

void Particles::update(World& world, double seconds) {
    if (m_system == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Particles");
    ++m_update;
    const std::uint64_t world_id = world.id();
    // Effects whose file hot reloading has reloaded since their children were made: made again,
    // after looking at them all, as making them adds and removes entities.
    m_reloaded_effects.clear();
    for (const auto [entity, effect] : world.registry().view<const ParticleEffect>().each()) {
        if (effect.built && effect.effect && effect.effect.version() != effect.built_version) {
            m_reloaded_effects.push_back(entity);
        }
    }
    for (const Entity entity : m_reloaded_effects) {
        if (core::Result<void> rebuilt = build_particle_effect(world, entity);
            !rebuilt.has_value()) {
            DREAM_LOG_ERROR("A particle effect can't be made again: {}", rebuilt.error().message);
        }
    }
    if (!m_reloaded_effects.empty()) {
        world.update_transforms();
    }
    std::uint32_t alive = 0;
    for (const auto [entity, transform, emitter] :
         world.registry().view<const WorldTransform, ParticleEmitter>().each()) {
        Live& live = m_live[{world_id, static_cast<std::uint32_t>(entt::to_integral(entity))}];
        const bool fresh = live.seen == 0;
        live.seen = m_update;
        // New, or with changed settings: a new emitter of the module.
        if (fresh || live.desc != emitter.desc) {
            release(live);
            live.desc = emitter.desc;
            core::Result<particles::EmitterHandle> made = m_system->create_emitter(emitter.desc);
            if (made.has_value()) {
                live.emitter = made.value();
            } else {
                DREAM_LOG_ERROR("A particle emitter can't be made: {}", made.error().message);
            }
        }
        emitter.particles.clear();
        emitter.trail_points.clear();
        emitter.trail_lengths.clear();
        emitter.gpu_system = nullptr;
        emitter.gpu_emitter = {};
        if (!live.emitter.is_valid()) {
            continue;
        }
        m_system->update(live.emitter, transform.matrix,
                         static_cast<float>(seconds) * emitter.time_scale, emitter.emitting);
        // On the GPU, the Renderer asks for them as it draws (ADR 0066).
        if (m_system->on_gpu()) {
            emitter.gpu_system = m_system.get();
            emitter.gpu_emitter = live.emitter;
            continue;
        }
        // Each particle's frame of the flipbook, as the part of the texture it shows.
        const std::uint32_t columns = std::max(emitter.desc.frame_columns, 1u);
        const std::uint32_t rows = std::max(emitter.desc.frame_rows, 1u);
        const float frame_width = 1.0f / static_cast<float>(columns);
        const float frame_height = 1.0f / static_cast<float>(rows);
        for (const particles::Particle& particle : m_system->particles(live.emitter)) {
            const auto column = static_cast<float>(particle.frame % columns);
            const auto row = static_cast<float>((particle.frame / columns) % rows);
            emitter.particles.push_back(renderer::ParticleQuad{
                .position = particle.position,
                .size = particle.size,
                .color = particle.color,
                .rotation = particle.rotation,
                .uv = core::Vec4{column * frame_width, row * frame_height,
                                 (column + 1.0f) * frame_width, (row + 1.0f) * frame_height}});
        }
        alive += static_cast<std::uint32_t>(emitter.particles.size());

        // Each particle's trail, narrowing and fading from the particle to where it was oldest.
        const std::span<const core::Vec3> trail = m_system->trail_points(live.emitter);
        const std::span<const std::uint32_t> lengths = m_system->trail_lengths(live.emitter);
        const std::span<const renderer::ParticleQuad> quads = emitter.particles;
        std::size_t first = 0;
        for (std::size_t index = 0; index < lengths.size() && index < quads.size(); ++index) {
            const std::uint32_t length = lengths[index];
            if (first + length > trail.size()) {
                break;
            }
            const renderer::ParticleQuad& head = quads[index];
            const float width = emitter.desc.trail_width > 0.0f ? emitter.desc.trail_width
                                                                : head.size;
            for (std::uint32_t at = 0; at <= length; ++at) {
                // From the oldest, at 0, to the particle itself, at 1.
                const float along = static_cast<float>(at + 1) / static_cast<float>(length + 1);
                emitter.trail_points.push_back(renderer::TrailPoint{
                    .position = at < length ? trail[first + at] : head.position,
                    .width = width * along,
                    .color = core::Vec4{head.color.x, head.color.y, head.color.z,
                                        head.color.w * along}});
            }
            emitter.trail_lengths.push_back(length + 1);
            first += length;
        }
    }
    update_trails(world, seconds);
    // Emitters whose entities are gone, or lost their emitter, from this world, and those of
    // destroyed worlds.
    m_worlds.note(world);
    for (auto it = m_live.begin(); it != m_live.end();) {
        const bool gone = it->first.first == world_id ? it->second.seen != m_update
                                                      : m_worlds.destroyed(it->first.first);
        if (gone) {
            release(it->second);
            it = m_live.erase(it);
        } else {
            ++it;
        }
    }
    m_worlds.prune();
    DREAM_PROFILE_VALUE("Particles alive", alive);
}

void Particles::update_trails(World& world, double seconds) {
    const auto step = static_cast<float>(seconds);
    for (const auto [entity, transform, trail] :
         world.registry().view<const WorldTransform, Trail>().each()) {
        const core::Vec3 here = core::transform_point(transform.matrix, core::Vec3{});
        // The old points age, and go once they are older than the trail lasts.
        for (Trail::Point& point : trail.history) {
            point.age += step;
        }
        std::erase_if(trail.history,
                      [&](const Trail::Point& point) { return point.age >= trail.seconds; });
        // A new point once the entity has moved far enough from the last.
        const bool moved = trail.history.empty() ||
                           core::length(here - trail.history.back().position) >= trail.min_distance;
        if (trail.emitting && moved) {
            if (trail.history.size() >= k_max_trail_history) {
                trail.history.erase(trail.history.begin());
            }
            trail.history.push_back(Trail::Point{.position = here, .age = 0.0f});
        }
        // Its ribbon: the points, oldest first, then the entity, where it is now.
        trail.points.clear();
        const auto add = [&](core::Vec3 position, float age) {
            const float t = std::clamp(age / std::max(trail.seconds, 1e-6f), 0.0f, 1.0f);
            trail.points.push_back(renderer::TrailPoint{
                .position = position,
                .width = trail.width + (trail.end_width - trail.width) * t,
                .color = core::lerp(trail.color, trail.end_color, t)});
        };
        for (const Trail::Point& point : trail.history) {
            add(point.position, point.age);
        }
        if (trail.emitting && !trail.history.empty() &&
            core::length(here - trail.history.back().position) > 0.0f) {
            add(here, 0.0f);
        }
        trail.length = static_cast<std::uint32_t>(trail.points.size());
    }
}

void Particles::warm_up(World& world, double seconds) {
    constexpr double k_step = 1.0 / 60.0;
    for (double done = 0.0; done + k_step * 0.5 < seconds; done += k_step) {
        update(world, k_step);
    }
}

Particles::Live* Particles::find(const World& world, Entity entity) {
    const auto found = m_live.find(
        {world.id(), static_cast<std::uint32_t>(entt::to_integral(entity))});
    return found != m_live.end() && found->second.emitter.is_valid() ? &found->second : nullptr;
}

const Particles::Live* Particles::find(const World& world, Entity entity) const {
    const auto found = m_live.find(
        {world.id(), static_cast<std::uint32_t>(entt::to_integral(entity))});
    return found != m_live.end() && found->second.emitter.is_valid() ? &found->second : nullptr;
}

void Particles::burst(World& world, Entity entity, std::uint32_t count) {
    Live* const live = find(world, entity);
    const WorldTransform* const transform = world.registry().try_get<WorldTransform>(entity);
    if (live == nullptr || transform == nullptr || m_system == nullptr) {
        return;
    }
    m_system->burst(live->emitter, transform->matrix, count);
}

void Particles::restart(World& world, Entity entity) {
    if (Live* const live = find(world, entity); live != nullptr && m_system != nullptr) {
        m_system->restart(live->emitter);
        if (auto* const emitter = world.registry().try_get<ParticleEmitter>(entity)) {
            emitter->particles.clear();
        }
    }
}

bool Particles::finished(const World& world, Entity entity) const {
    const Live* const live = find(world, entity);
    return live != nullptr && m_system != nullptr && m_system->finished(live->emitter);
}

void Particles::release(Live& live) {
    if (m_system != nullptr && live.emitter.is_valid()) {
        m_system->destroy_emitter(live.emitter);
    }
    live.emitter = {};
}

} // namespace dream::runtime
