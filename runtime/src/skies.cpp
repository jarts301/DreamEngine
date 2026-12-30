#include "dream/runtime/skies.h"

#include "dream/core/job_system.h"
#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

using core::Vec3;

constexpr float k_pi = 3.14159265358979f;
constexpr float k_to_radians = k_pi / 180.0f;
// As prefilter_environment's first level.
constexpr std::uint32_t k_width = 256;
constexpr std::uint32_t k_height = 128;
constexpr std::uint32_t k_most_workers = 6;
// How far the sun goes, as the cosine of 0.2 degrees, before the sky is made again.
constexpr float k_same_sun = 0.999994f;
// How much brighter the sun's disc is than a white surface that it lights. The real one is some
// 50,000 times, more than a screen or bloom has any use for.
constexpr float k_disc_light = 60.0f;

core::Result<void> read_sky(ComponentContext& context) {
    if (auto known = context.data.check_keys({"haze", "ground", "altitude", "brightness", "night",
                                              "sun_size", "sun_direction", "tints_fog"});
        !known.has_value()) {
        return known;
    }
    Sky sky;
    SettingReader read(context.data);
    read.number("haze", sky.haze);
    read.vec3("ground", sky.ground);
    read.number("altitude", sky.altitude);
    read.number("brightness", sky.brightness);
    read.vec3("night", sky.night);
    read.number("sun_size", sky.sun_size);
    if (context.data.has("sun_direction")) {
        Vec3 direction;
        read.vec3("sun_direction", direction);
        if (!(core::length(direction) > 0.0f)) {
            read.fail("'sun_direction' must point somewhere");
        }
        sky.sun_direction = direction;
    }
    read.flag("tints_fog", sky.tints_fog);
    if (!(sky.haze >= 0.0f && sky.haze <= 100.0f)) {
        read.fail("'haze' must be from 0 to 100");
    }
    const auto share = [](float value) { return value >= 0.0f && value <= 1.0f; };
    if (!share(sky.ground.x) || !share(sky.ground.y) || !share(sky.ground.z)) {
        read.fail("'ground' must be a color from 0 to 1");
    }
    if (!(sky.brightness >= 0.0f) || !(sky.sun_size >= 0.0f && sky.sun_size <= 90.0f) ||
        !(sky.night.x >= 0.0f && sky.night.y >= 0.0f && sky.night.z >= 0.0f)) {
        read.fail("'brightness' and 'night' can't be negative, and 'sun_size' is up to 90");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Sky>(context.entity, sky);
    return {};
}

bool same(Vec3 a, Vec3 b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool same(const sky::Air& a, const sky::Air& b) {
    return a.haze == b.haze && same(a.ground, b.ground) && a.altitude == b.altitude;
}

// A direction with length 1, or straight up for one without any.
Vec3 unit(Vec3 direction) {
    const float length = core::length(direction);
    return length > 1e-6f ? direction / length : Vec3{0.0f, 1.0f, 0.0f};
}

} // namespace

Skies::Skies() = default;
Skies::~Skies() = default;

core::Result<void> Skies::initialize(App& app) {
    auto module = app.create_module<sky::Skies>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> Skies::initialize(App& app, std::unique_ptr<sky::Skies> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Skies needs a sky module"};
    }
    m_next = {};
    m_module = std::move(module);
    m_device = app.device();
    if (m_jobs == nullptr) {
        // Threads of their own, as a frame's jobs mustn't wait behind a sky, and no more than half
        // of the processor's.
        m_jobs = std::make_unique<core::JobSystem>(
            std::clamp(core::JobSystem::default_worker_count() / 2, 1u, k_most_workers));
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
    const auto color = [](const char* name, std::vector<double> fallback, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Color,
                         .fallback = core::ConfigValue{std::move(fallback)},
                         .help = help};
    };
    app.scenes().register_component(
        "sky", &read_sky,
        {number("haze", 1.0, 20.0f, "0 is no dust in the air, 1 a clear day and 5 a milky one"),
         color("ground", {0.2, 0.19, 0.17}, "Below the horizon"),
         number("altitude", 0.0, 10000.0f, "How high the scene is over the sea, in meters"),
         number("brightness", 1.0, 5.0f, "Of the sky, and not the sun"),
         color("night", {0.0, 0.0, 0.0}, "What the sky is never darker than"),
         number("sun_size", 0.53, 10.0f, "How wide the sun's disc is, in degrees"),
         FieldInfo{.name = "tints_fog",
                   .kind = FieldKind::Flag,
                   .fallback = core::ConfigValue{false},
                   .help = "Gives the scene's fog the colors of the horizon"}});
    return {};
}

core::Result<Skies::Picture> Skies::make(sky::Skies& module, core::JobSystem& jobs,
                                         std::shared_ptr<const sky::Sky> sky, const Asked& asked) {
    if (sky == nullptr) {
        auto made = module.create(asked.air);
        if (!made.has_value()) {
            return made.error();
        }
        sky = std::move(made).value();
    }
    Picture picture;
    picture.sky = std::move(sky);
    picture.air = asked.air;
    paint(jobs, asked, picture);
    return picture;
}

void Skies::paint(core::JobSystem& jobs, const Asked& asked, Picture& picture) {
    DREAM_PROFILE_ZONE("Make a sky");
    std::vector<Vec3> ways;
    ways.reserve(std::size_t{k_width} * k_height);
    // As environment.slang maps directions to images.
    for (std::uint32_t y = 0; y < k_height; ++y) {
        const float down = (static_cast<float>(y) + 0.5f) / static_cast<float>(k_height) * k_pi;
        for (std::uint32_t x = 0; x < k_width; ++x) {
            const float around =
                ((static_cast<float>(x) + 0.5f) / static_cast<float>(k_width) - 0.5f) * 2.0f * k_pi;
            ways.push_back(Vec3{std::sin(down) * std::sin(around), std::cos(down),
                                -std::sin(down) * std::cos(around)});
        }
    }
    std::vector<Vec3> light(ways.size());
    jobs.parallel_for(ways.size(), std::size_t{k_width} * 4, [&](std::size_t from, std::size_t to) {
        picture.sky->look(asked.to_sun, std::span<const Vec3>(ways).subspan(from, to - from),
                          std::span<Vec3>(light).subspan(from, to - from));
    });
    for (Vec3& texel : light) {
        texel = {std::max(texel.x, asked.night.x), std::max(texel.y, asked.night.y),
                 std::max(texel.z, asked.night.z)};
    }

    // The row right over the horizon, and the part of it within 30 degrees of the sun.
    const std::size_t row = std::size_t{k_height / 2 - 2} * k_width;
    const Vec3 level{asked.to_sun.x, 0.0f, asked.to_sun.z};
    const Vec3 sunward = core::length(level) > 1e-3f ? level / core::length(level) : Vec3{};
    Vec3 near_sun{};
    float weight = 0.0f;
    for (std::size_t x = 0; x < k_width; ++x) {
        picture.around = picture.around + light[row + x] / static_cast<float>(k_width);
        if (core::dot(ways[row + x], sunward) > 0.866f) {
            near_sun = near_sun + light[row + x];
            weight += 1.0f;
        }
    }
    if (weight > 0.0f) {
        const Vec3 more = near_sun / weight - picture.around;
        picture.toward_sun = {std::max(more.x, 0.0f), std::max(more.y, 0.0f),
                              std::max(more.z, 0.0f)};
    }

    HdrImage image{k_width, k_height, {}};
    image.pixels.reserve(light.size() * 3);
    for (const Vec3& texel : light) {
        image.pixels.insert(image.pixels.end(), {texel.x, texel.y, texel.z});
    }
    picture.texture = prefilter_environment(image, &jobs);
}

core::Result<void> Skies::show(core::Result<Picture> made) {
    if (!made.has_value()) {
        return made.error();
    }
    Picture& picture = made.value();
    const core::Result<rhi::TextureHandle> texture =
        m_device->create_texture(picture.texture.desc, picture.texture.pixels);
    if (!texture.has_value()) {
        return texture.error();
    }
    m_sky = std::move(picture.sky);
    m_air = picture.air;
    m_around = picture.around;
    m_toward_sun = picture.toward_sun;
    m_map = AssetRef<EnvironmentAsset>(std::make_shared<const EnvironmentAsset>(
        EnvironmentAsset{.radiance = GpuTexture(*m_device, texture.value()),
                         .levels = picture.texture.desc.mip_levels,
                         .surroundings = environment_surroundings(picture.texture)}));
    ++m_made;
    return {};
}

core::Result<void> Skies::renew(const Asked& now, bool starts) {
    if (m_next.valid()) {
        if (!starts && m_next.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return {};
        }
        if (auto shown = show(m_next.get()); !shown.has_value()) {
            return shown;
        }
    }
    const bool same_as_asked = m_asked.has_value() && same(m_asked->air, now.air) &&
                               same(m_asked->night, now.night) &&
                               core::dot(m_asked->to_sun, now.to_sun) >= k_same_sun;
    if (same_as_asked) {
        return {};
    }
    m_asked = now;
    std::shared_ptr<const sky::Sky> sky;
    if (m_sky != nullptr && same(m_air, now.air)) {
        sky = m_sky;
    }
    if (starts) {
        return show(make(*m_module, *m_jobs, std::move(sky), now));
    }
    m_next = std::async(std::launch::async,
                        [module = m_module.get(), jobs = m_jobs.get(), sky = std::move(sky), now] {
                            return make(*module, *jobs, sky, now);
                        });
    return {};
}

void Skies::update(World& world) {
    if (m_module == nullptr || m_device == nullptr || m_failed) {
        return;
    }
    DREAM_PROFILE_ZONE("Update the sky");
    Registry& registry = world.registry();
    const Entity entity = registry.view<const Sky>().front();
    if (entity == k_no_entity) {
        return;
    }
    const Sky sky = registry.get<Sky>(entity);
    const Entity sun = registry.view<const DirectionalLight>().front();
    DirectionalLight* const light =
        sun == k_no_entity ? nullptr : &registry.get<DirectionalLight>(sun);
    const Vec3 travels =
        sky.sun_direction.value_or(light != nullptr ? light->direction : Vec3{0.0f, -1.0f, 0.0f});
    const Asked now{.air = {.haze = sky.haze, .ground = sky.ground, .altitude = sky.altitude},
                    .night = sky.night,
                    .to_sun = unit(travels * -1.0f)};

    const bool starts = !m_map || m_world != &world || m_entity != entity;
    if (auto renewed = renew(now, starts); !renewed.has_value()) {
        DREAM_LOG_ERROR("The sky can't be made: {}", renewed.error().message);
        m_failed = true;
        return;
    }
    m_world = &world;
    m_entity = entity;

    const float strength = light != nullptr ? light->intensity : 1.0f;
    const Vec3 shines = m_sky->sunlight(now.to_sun);
    if (light != nullptr && !sky.sun_direction.has_value()) {
        light->color = shines;
    }
    EnvironmentLight& environment = registry.get_or_emplace<EnvironmentLight>(entity);
    environment.map = m_map;
    environment.intensity = sky.brightness * strength;
    environment.rotation_degrees = 0.0f;
    environment.sun = {.toward = now.to_sun,
                       .light = shines * (k_disc_light * strength),
                       .radius = sky.sun_size * 0.5f * k_to_radians};
    if (sky.tints_fog) {
        if (const Entity mist = registry.view<const Fog>().front(); mist != k_no_entity) {
            Fog& fog = registry.get<Fog>(mist);
            fog.color = m_around * environment.intensity;
            fog.sun_color = m_toward_sun * environment.intensity;
        }
    }
}

} // namespace dream::runtime
