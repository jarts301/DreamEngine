#include "dream/runtime/acoustics.h"

#include "dream/core/math/bounds.h"
#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace dream::runtime {
namespace {

using core::Vec3;

// How far to each side of an opening its rooms are looked for, past its own edge, in meters.
constexpr float k_beside = 0.3f;

bool positive(Vec3 v) {
    return v.x > 0.0f && v.y > 0.0f && v.z > 0.0f;
}

core::Result<void> read_room(ComponentContext& context) {
    if (auto known =
            context.data.check_keys({"half_extents", "offset", "echo", "seconds", "softness"});
        !known.has_value()) {
        return known;
    }
    SoundRoom room;
    SettingReader read(context.data);
    read.vec3("half_extents", room.half_extents);
    read.vec3("offset", room.offset);
    read.number("echo", room.echo);
    read.number("seconds", room.seconds);
    read.number("softness", room.softness);
    if (!context.data.has("half_extents") || !positive(room.half_extents)) {
        read.fail("a sound_room needs 'half_extents' above 0");
    }
    if (!(room.echo >= 0.0f && room.echo <= 1.0f) ||
        !(room.softness >= 0.0f && room.softness <= 1.0f)) {
        read.fail("'echo' and 'softness' must be from 0 to 1");
    }
    if (!(room.seconds > 0.0f && room.seconds <= 20.0f)) {
        read.fail("'seconds' must be above 0, up to 20");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<SoundRoom>(context.entity, room);
    return {};
}

core::Result<void> read_opening(ComponentContext& context) {
    if (auto known = context.data.check_keys({"half_extents", "offset", "open"});
        !known.has_value()) {
        return known;
    }
    SoundOpening opening;
    SettingReader read(context.data);
    read.vec3("half_extents", opening.half_extents);
    read.vec3("offset", opening.offset);
    read.number("open", opening.open);
    if (!positive(opening.half_extents)) {
        read.fail("'half_extents' must be more than 0");
    }
    if (!(opening.open >= 0.0f && opening.open <= 1.0f)) {
        read.fail("'open' must be from 0 to 1");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<SoundOpening>(context.entity, opening);
    return {};
}

bool inside(const core::Aabb& box, Vec3 p) {
    return p.x >= box.min.x && p.x <= box.max.x && p.y >= box.min.y && p.y <= box.max.y &&
           p.z >= box.min.z && p.z <= box.max.z;
}

class Rays final : public acoustics::Walls {
public:
    Rays(const Physics3D* physics, std::uint32_t layers) : m_physics(physics), m_layers(layers) {}

    [[nodiscard]] bool clear(Vec3 from, Vec3 to) override {
        const Vec3 way = to - from;
        const float distance = core::length(way);
        // What makes the sound, such as a radio, is often a body itself.
        constexpr float k_own = 0.4f;
        if (m_physics == nullptr || distance <= k_own) {
            return true;
        }
        return !m_physics
                    ->cast_ray(from, way / distance, distance - k_own,
                               QueryFilter3D{.layers = m_layers})
                    .has_value();
    }

private:
    const Physics3D* m_physics;
    std::uint32_t m_layers;
};

audio::Effect effect_of(const acoustics::Heard& heard) {
    return {.volume = heard.volume, .low_pass = heard.low_pass, .echo = heard.echo};
}

} // namespace

Acoustics::~Acoustics() {
    if (m_audio != nullptr) {
        m_audio->m_acoustics = nullptr;
    }
}

core::Result<void> Acoustics::initialize(App& app, Audio& audio) {
    core::Result<std::unique_ptr<acoustics::Acoustics>> module =
        app.create_module<acoustics::Acoustics>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, audio, std::move(module).value());
}

core::Result<void> Acoustics::initialize(App& app, Audio& audio,
                                         std::unique_ptr<acoustics::Acoustics> module) {
    if (module == nullptr || audio.device() == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Acoustics needs an acoustics module, and Audio to be initialized"};
    }
    m_module = std::move(module);
    m_audio = &audio;
    audio.m_acoustics = this;

    using core::FieldInfo;
    using core::FieldKind;
    const auto number = [](const char* name, double fallback, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = core::ConfigValue{fallback},
                         .help = help};
    };
    const auto vector = [](const char* name, std::vector<double> fallback) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Vec3,
                         .fallback = core::ConfigValue{std::move(fallback)}};
    };
    app.scenes().register_component(
        "sound_room", &read_room,
        {vector("half_extents", {5.0, 1.5, 5.0}), vector("offset", {0.0, 0.0, 0.0}),
         number("echo", 0.3, "How much it echoes, from 0 to 1"),
         number("seconds", 1.0, "How long it echoes"),
         number("softness", 0.5, "From 0, as between tiles, to 1, as between curtains")});
    app.scenes().register_component("sound_opening", &read_opening,
                                    {vector("half_extents", {0.5, 1.0, 0.1}),
                                     vector("offset", {0.0, 0.0, 0.0}),
                                     number("open", 1.0, "0 while its door is closed")});
    return {};
}

void Acoustics::read_rooms(const World& world) {
    m_rooms.clear();
    m_openings.clear();
    const Registry& registry = world.registry();
    for (const auto [entity, room, transform] :
         registry.view<const SoundRoom, const WorldTransform>().each()) {
        m_rooms.push_back({.bounds = core::transformed(transform.matrix,
                                                       core::Aabb{room.offset - room.half_extents,
                                                                  room.offset + room.half_extents}),
                           .echo = room.echo,
                           .seconds = room.seconds,
                           .softness = room.softness});
    }
    // The smallest one there, as a closet may be inside of a hall.
    const auto room_at = [&](Vec3 point) {
        std::uint32_t best = acoustics::k_outside;
        float smallest = 0.0f;
        for (std::uint32_t i = 0; i < m_rooms.size(); ++i) {
            const Vec3 size = m_rooms[i].bounds.max - m_rooms[i].bounds.min;
            const float volume = size.x * size.y * size.z;
            if (inside(m_rooms[i].bounds, point) &&
                (best == acoustics::k_outside || volume < smallest)) {
                best = i;
                smallest = volume;
            }
        }
        return best;
    };
    for (const auto [entity, opening, transform] :
         registry.view<const SoundOpening, const WorldTransform>().each()) {
        const Vec3 half = opening.half_extents;
        const Vec3 side = half.x <= half.y && half.x <= half.z ? Vec3{half.x, 0.0f, 0.0f}
                          : half.z <= half.y                   ? Vec3{0.0f, 0.0f, half.z}
                                                               : Vec3{0.0f, half.y, 0.0f};
        const Vec3 at = core::transform_point(transform.matrix, opening.offset);
        const Vec3 across = core::transform_direction(transform.matrix, side);
        const float length = core::length(across);
        if (!(length > 0.0f)) {
            continue;
        }
        const Vec3 beside = across * ((length + k_beside) / length);
        m_openings.push_back(
            {.from = room_at(at - beside),
             .to = room_at(at + beside),
             .bounds = core::transformed(transform.matrix,
                                         core::Aabb{opening.offset - half, opening.offset + half}),
             .open = opening.open});
    }
    m_module->set_rooms(m_rooms, m_openings);
}

void Acoustics::place(const World* world, float seconds) {
    if (m_module == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Acoustics");
    m_listens = false;
    if (world != nullptr) {
        const auto listeners = world->registry().view<const AudioListener, const WorldTransform>();
        if (const Entity listener = listeners.front(); listener != k_no_entity) {
            m_listener =
                core::transform_point(listeners.get<const WorldTransform>(listener).matrix, Vec3{});
            m_listens = true;
        }
    }
    audio::AudioDevice& device = *m_audio->device();
    if (!m_listens) {
        for (const Audio::Placed& placed : m_audio->m_placed) {
            device.set_position(placed.voice, placed.position);
        }
        return;
    }
    read_rooms(*world);
    m_sources.clear();
    for (const Audio::Placed& placed : m_audio->m_placed) {
        m_sources.push_back({.id = (std::uint64_t{placed.voice.generation} << 32) |
                                   std::uint64_t{placed.voice.index},
                             .position = placed.position});
    }
    m_heard.assign(m_sources.size(), {});
    Rays rays(m_physics, m_walls);
    const acoustics::Echo echo = m_module->update(seconds, m_listener, m_sources, m_heard, rays);
    for (std::size_t i = 0; i < m_heard.size(); ++i) {
        device.set_position(m_audio->m_placed[i].voice, m_heard[i].position);
        device.set_effect(m_audio->m_placed[i].voice, effect_of(m_heard[i]));
    }
    device.set_echo({.seconds = echo.seconds, .softness = echo.softness});
}

void Acoustics::begin(audio::PlayDesc& desc) {
    if (m_module == nullptr || !m_listens) {
        return;
    }
    Rays rays(m_physics, m_walls);
    const acoustics::Heard heard = m_module->hear(m_listener, *desc.position, rays);
    desc.position = heard.position;
    desc.effect = effect_of(heard);
}

void Acoustics::debug_draw(const World& world, DebugLines& lines) const {
    const Registry& registry = world.registry();
    const auto box = [&](const core::Mat4& matrix, Vec3 offset, Vec3 half, core::Vec4 color) {
        const core::Aabb bounds =
            core::transformed(matrix, core::Aabb{offset - half, offset + half});
        lines.box((bounds.min + bounds.max) * 0.5f, core::Quat{}, (bounds.max - bounds.min) * 0.5f,
                  color);
    };
    for (const auto [entity, room, transform] :
         registry.view<const SoundRoom, const WorldTransform>().each()) {
        box(transform.matrix, room.offset, room.half_extents, {0.1f, 0.4f, 1.0f, 1.0f});
    }
    for (const auto [entity, opening, transform] :
         registry.view<const SoundOpening, const WorldTransform>().each()) {
        box(transform.matrix, opening.offset, opening.half_extents,
            {1.0f - opening.open, opening.open, 0.1f, 1.0f});
    }
    if (!m_listens) {
        return;
    }
    for (std::size_t i = 0; i < m_heard.size(); ++i) {
        // Weaker for what is quieter.
        const float strength = 0.25f + 0.75f * m_heard[i].volume;
        const core::Vec4 color{strength, 0.8f * strength, 0.1f, 1.0f};
        lines.line(m_listener, m_heard[i].position, color);
        lines.cross(m_heard[i].position, 0.3f, color);
    }
}

} // namespace dream::runtime
