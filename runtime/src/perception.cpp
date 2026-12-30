#include "dream/runtime/perception.h"

#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

using core::Vec3;
using GroupNames = std::vector<std::string>;

constexpr std::size_t k_most_groups = 32;
constexpr std::size_t k_most_points = 16;

// The module keeps 0 for nobody, which is an entity's number too.
std::uint64_t to_id(Entity entity) {
    return entity == k_no_entity ? 0 : std::uint64_t{entt::to_integral(entity)} + 1;
}
Entity from_id(std::uint64_t id) {
    return id == 0 ? k_no_entity : static_cast<Entity>(static_cast<entt::id_type>(id - 1));
}

void read_groups(SettingReader& read, const char* key, const GroupNames& groups,
                 std::uint32_t& bits) {
    if (!read.data().has(key)) {
        return;
    }
    GroupNames names;
    read.take([&] { return read.data().strings(key); }, names);
    bits = 0;
    for (const std::string& name : names) {
        const auto found = std::ranges::find(groups, name);
        if (found == groups.end()) {
            read.fail(std::format("no group named '{}' in the setting 'perception.groups'", name));
            return;
        }
        bits |= std::uint32_t{1} << static_cast<std::uint32_t>(found - groups.begin());
    }
}

core::Result<void> read_watcher(ComponentContext& context, const GroupNames& groups) {
    if (auto known =
            context.data.check_keys({"looks_for", "eyes", "sight", "angle", "close", "hearing",
                                     "notice_seconds", "forget_seconds", "enabled"});
        !known.has_value()) {
        return known;
    }
    Watcher watcher;
    perception::Senses& senses = watcher.senses;
    SettingReader read(context.data);
    read_groups(read, "looks_for", groups, watcher.groups);
    read.vec3("eyes", watcher.eyes);
    read.number("sight", senses.sight);
    read.number("angle", senses.angle);
    read.number("close", senses.close);
    read.number("hearing", senses.hearing);
    read.number("notice_seconds", senses.notice_seconds);
    read.number("forget_seconds", senses.forget_seconds);
    read.flag("enabled", watcher.enabled);
    if (!(senses.sight >= 0.0f) || !(senses.close >= 0.0f) || !(senses.hearing >= 0.0f) ||
        !(senses.notice_seconds >= 0.0f) || !(senses.forget_seconds >= 0.0f)) {
        read.fail("a watcher's senses can't be negative");
    }
    if (!(senses.angle >= 0.0f && senses.angle <= 360.0f)) {
        read.fail("'angle' must be from 0 to 360");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Watcher>(context.entity, watcher);
    return {};
}

core::Result<void> read_noticeable(ComponentContext& context, const GroupNames& groups) {
    if (auto known = context.data.check_keys({"groups", "points", "visible", "enabled"});
        !known.has_value()) {
        return known;
    }
    Noticeable one;
    SettingReader read(context.data);
    read_groups(read, "groups", groups, one.groups);
    read.number("visible", one.visible);
    read.flag("enabled", one.enabled);
    if (context.data.has("points")) {
        std::vector<float> numbers;
        read.take([&] { return context.data.numbers("points"); }, numbers);
        if (numbers.empty() || numbers.size() % 3 != 0 || numbers.size() > k_most_points * 3) {
            read.fail(std::format("'points' must have three numbers for each of 1 to {} places",
                                  k_most_points));
        } else {
            one.points.clear();
            for (std::size_t i = 0; i < numbers.size(); i += 3) {
                one.points.push_back({numbers[i], numbers[i + 1], numbers[i + 2]});
            }
        }
    }
    if (!(one.visible >= 0.0f)) {
        read.fail("'visible' must be 0 or more");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Noticeable>(context.entity, std::move(one));
    return {};
}

bool belongs_to(const Registry& registry, Entity entity, Entity above) {
    while (registry.valid(entity)) {
        if (entity == above) {
            return true;
        }
        const Parent* const parent = registry.try_get<Parent>(entity);
        entity = parent != nullptr ? parent->entity : k_no_entity;
    }
    return false;
}

class Walls final : public perception::Sight {
public:
    Walls(const Registry& registry, const Physics3D* physics, std::uint32_t layers)
        : m_registry(registry), m_physics(physics), m_layers(layers) {}

    [[nodiscard]] bool clear(std::uint64_t watcher, Vec3 from, Vec3 to,
                             std::uint64_t subject) override {
        const Vec3 way = to - from;
        const float distance = core::length(way);
        if (m_physics == nullptr || !(distance > 1e-4f)) {
            return true;
        }
        const Entity looks = from_id(watcher);
        const auto hit = m_physics->cast_ray(from, way / distance, distance,
                                             QueryFilter3D{.layers = m_layers, .ignore = looks});
        // A noise on the floor is a little inside of it.
        constexpr float k_slack = 0.05f;
        return !hit.has_value() || hit->distance >= distance - k_slack ||
               belongs_to(m_registry, hit->entity, looks) ||
               (subject != 0 && belongs_to(m_registry, hit->entity, from_id(subject)));
    }

private:
    const Registry& m_registry;
    const Physics3D* m_physics;
    std::uint32_t m_layers;
};

// Where an entity looks.
Vec3 forward_of(const core::Mat4& matrix) {
    const core::Vec4& back = matrix.columns[2];
    return core::normalized(Vec3{-back.x, -back.y, -back.z});
}

Awareness from_module(const perception::Awareness& one) {
    return {.entity = from_id(one.subject),
            .level = one.level,
            .noticed = one.noticed,
            .sees = one.sees,
            .hears = one.hears,
            .position = one.position,
            .seconds = one.seconds};
}

} // namespace

core::Result<void> Perception::initialize(App& app) {
    core::Result<std::unique_ptr<perception::Perception>> module =
        app.create_module<perception::Perception>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> Perception::initialize(App& app,
                                          std::unique_ptr<perception::Perception> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Perception needs a perception module"};
    }
    GroupNames groups{"default"};
    if (app.config().contains("perception.groups")) {
        const auto names = app.config().get_string_list("perception.groups");
        if (!names.has_value() || names->empty() || names->size() > k_most_groups) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'perception.groups' must be a list of 1 to 32 names"};
        }
        groups.assign(names->begin(), names->end());
    }
    m_module = std::move(module);

    using core::FieldInfo;
    using core::FieldKind;
    const auto number = [](const char* name, double fallback, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = core::ConfigValue{fallback},
                         .help = help};
    };
    const FieldInfo enabled{
        .name = "enabled", .kind = FieldKind::Flag, .fallback = core::ConfigValue{true}};
    app.scenes().register_component(
        "watcher", [groups](ComponentContext& context) { return read_watcher(context, groups); },
        {FieldInfo{.name = "eyes",
                   .kind = FieldKind::Vec3,
                   .fallback = core::ConfigValue{std::vector<double>{0.0, 1.6, 0.0}}},
         number("sight", 14.0, "How far it sees, in meters"),
         number("angle", 110.0, "How wide it sees, in degrees from side to side"),
         number("close", 1.2, "It notices anyone this near, in meters"),
         number("hearing", 1.0, "0 for deaf"),
         number("notice_seconds", 0.3, "How soon it notices someone right in front of it"),
         number("forget_seconds", 8.0, "How long it remembers someone out of sight"), enabled});
    app.scenes().register_component(
        "noticeable",
        [groups](ComponentContext& context) { return read_noticeable(context, groups); },
        {number("visible", 1.0, "0 can't be seen, and less than 1 is harder to"), enabled});
    return {};
}

void Perception::make_noise(Vec3 position, float reach, Entity by) {
    if (reach > 0.0f) {
        m_noises.push_back({position, reach, by});
    }
}

void Perception::update(World& world, float seconds) {
    if (m_module == nullptr) {
        m_noises.clear();
        return;
    }
    DREAM_PROFILE_ZONE("Perception");
    const Registry& registry = world.registry();
    Walls walls(registry, m_physics, m_walls);
    if (std::exchange(m_world, world.id()) != world.id()) {
        // The same numbers mean others in another world.
        m_module->update(0.0f, {}, {}, {}, walls);
    }
    m_watchers.clear();
    m_subjects.clear();
    m_points.clear();
    m_heard.clear();

    std::size_t count = 0;
    const auto noticeables = registry.view<const Noticeable, const WorldTransform>();
    for (const auto [entity, one, transform] : noticeables.each()) {
        count += one.enabled ? one.points.size() : 0;
    }
    m_points.reserve(count); // So that the spans into it stay.
    for (const auto [entity, one, transform] : noticeables.each()) {
        if (!one.enabled) {
            continue;
        }
        const std::size_t first = m_points.size();
        for (const Vec3 point : one.points) {
            m_points.push_back(core::transform_point(transform.matrix, point));
        }
        m_subjects.push_back({.id = to_id(entity),
                              .points = std::span(m_points).subspan(first),
                              .visible = one.visible,
                              .groups = one.groups});
    }
    for (const auto [entity, watcher, transform] :
         registry.view<const Watcher, const WorldTransform>().each()) {
        if (watcher.enabled) {
            m_watchers.push_back({.id = to_id(entity),
                                  .eyes = core::transform_point(transform.matrix, watcher.eyes),
                                  .forward = forward_of(transform.matrix),
                                  .senses = watcher.senses,
                                  .groups = watcher.groups});
        }
    }
    for (const NoiseMade& noise : m_noises) {
        const Noticeable* const by =
            registry.valid(noise.by) ? registry.try_get<Noticeable>(noise.by) : nullptr;
        m_heard.push_back({.position = noise.position,
                           .reach = noise.reach,
                           .subject = by != nullptr && by->enabled ? to_id(noise.by) : 0,
                           // Anyone may listen to what nobody made.
                           .groups = by != nullptr ? by->groups : 0xFFFF'FFFF});
    }
    m_noises.clear();
    m_module->update(seconds, m_watchers, m_subjects, m_heard, walls);
}

std::vector<Awareness> Perception::known(Entity watcher) const {
    std::vector<Awareness> all;
    if (m_module != nullptr) {
        for (const perception::Awareness& one : m_module->known(to_id(watcher))) {
            all.push_back(from_module(one));
        }
    }
    return all;
}

std::optional<Awareness> Perception::surest(Entity watcher) const {
    if (m_module == nullptr) {
        return std::nullopt;
    }
    const auto known = m_module->known(to_id(watcher));
    return known.empty() ? std::nullopt : std::optional<Awareness>(from_module(known.front()));
}

void Perception::tell(Entity watcher, Entity subject, Vec3 position) {
    if (m_module != nullptr) {
        m_module->tell(to_id(watcher), to_id(subject), position);
    }
}

void Perception::forget(Entity watcher) {
    if (m_module != nullptr) {
        m_module->forget(to_id(watcher));
    }
}

void Perception::debug_draw(const World& world, DebugLines& lines) const {
    for (const auto [entity, watcher, transform] :
         world.registry().view<const Watcher, const WorldTransform>().each()) {
        if (!watcher.enabled) {
            continue;
        }
        const std::optional<Awareness> known = surest(entity);
        const core::Vec4 color = !known.has_value() ? core::Vec4{0.8f, 0.8f, 0.8f, 1.0f}
                                 : known->noticed   ? core::Vec4{1.0f, 0.1f, 0.05f, 1.0f}
                                                    : core::Vec4{1.0f, 0.7f, 0.05f, 1.0f};
        const Vec3 eyes = core::transform_point(transform.matrix, watcher.eyes);
        const Vec3 forward = forward_of(transform.matrix);
        const float half = core::radians(watcher.senses.angle * 0.5f);
        constexpr int k_pieces = 12;
        Vec3 last = eyes;
        for (int i = 0; i <= k_pieces; ++i) {
            const float angle = half * (2.0f * static_cast<float>(i) / k_pieces - 1.0f);
            const Vec3 at =
                eyes +
                core::rotate(core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, angle), forward) *
                    watcher.senses.sight;
            lines.line(last, at, color);
            last = at;
        }
        lines.line(last, eyes, color);
        if (known.has_value()) {
            lines.cross(known->position, 0.3f, color);
        }
    }
}

} // namespace dream::runtime
