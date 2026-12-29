#include "dream/runtime/hits.h"

#include "dream/core/config.h"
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

using core::Mat4;
using core::Vec3;
using core::Vec4;
using hit_detection::Capsule;

constexpr std::size_t k_most_groups = 32;

using GroupNames = std::vector<std::string>;

core::Result<std::uint32_t> group_bits(const GroupNames& groups, std::string_view name) {
    const auto found = std::ranges::find(groups, name);
    if (found == groups.end()) {
        return scene_error(
            std::format("no group named '{}' in the setting 'hit_detection.groups'", name));
    }
    return std::uint32_t{1} << static_cast<std::uint32_t>(found - groups.begin());
}

// What a weapon and a hurt box have in common.
template <typename Shape>
void read_shape(SettingReader& read, const GroupNames& groups, Shape& to) {
    read.vec3("from", to.from);
    to.to = to.from;
    read.vec3("to", to.to);
    read.number("radius", to.radius);
    if (!(to.radius > 0.0f)) {
        read.fail("'radius' must be more than 0");
    }
    if (read.data().has("groups")) {
        GroupNames names;
        read.take([&] { return read.data().strings("groups"); }, names);
        to.groups = 0;
        for (const std::string& name : names) {
            std::uint32_t bit = 0;
            read.take([&] { return group_bits(groups, name); }, bit);
            to.groups |= bit;
        }
    }
}

core::Result<void> read_weapon(ComponentContext& context, const GroupNames& groups) {
    if (auto known = context.data.check_keys({"from", "to", "radius", "groups"});
        !known.has_value()) {
        return known;
    }
    Weapon weapon;
    SettingReader read(context.data);
    read_shape(read, groups, weapon);
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Weapon>(context.entity, std::move(weapon));
    return {};
}

core::Result<void> read_hurt_box(ComponentContext& context, const GroupNames& groups) {
    if (auto known = context.data.check_keys({"from", "to", "radius", "groups", "part"});
        !known.has_value()) {
        return known;
    }
    HurtBox box;
    SettingReader read(context.data);
    read_shape(read, groups, box);
    read.text("part", box.part);
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<HurtBox>(context.entity, std::move(box));
    return {};
}

template <typename Shape> Capsule in_world(const Shape& shape, const Mat4& matrix) {
    const auto at = [&](Vec3 point) {
        const Vec4 placed = matrix * Vec4{point.x, point.y, point.z, 1.0f};
        return Vec3{placed.x, placed.y, placed.z};
    };
    // As wide as its entity's largest scale, so a stretched one is never missed.
    float scale = 0.0f;
    for (std::size_t i = 0; i < 3; ++i) {
        const Vec4& column = matrix.columns[i];
        scale = std::max(scale, core::length(Vec3{column.x, column.y, column.z}));
    }
    return Capsule{at(shape.from), at(shape.to), shape.radius * scale};
}

Entity owner_of(const Registry& registry, Entity entity, Entity given) {
    if (given != k_no_entity) {
        return given;
    }
    while (const Parent* const parent = registry.try_get<Parent>(entity)) {
        if (!registry.valid(parent->entity)) {
            break;
        }
        entity = parent->entity;
    }
    return entity;
}

void draw(DebugLines& lines, const Capsule& capsule, Vec4 color) {
    const Vec3 way = capsule.b - capsule.a;
    const float length = core::length(way);
    if (!(length > 1e-5f)) {
        lines.sphere(capsule.a, {}, capsule.radius, color);
        return;
    }
    // Turned from upright to the way it points.
    const Vec3 up = way / length;
    const Vec3 axis = core::cross(Vec3{0.0f, 1.0f, 0.0f}, up);
    const float sine = core::length(axis);
    const core::Quat turn = core::quat_from_axis_angle(
        sine > 1e-5f ? axis / sine : Vec3{1.0f, 0.0f, 0.0f}, std::atan2(sine, up.y));
    lines.capsule((capsule.a + capsule.b) * 0.5f, turn, 0.5f * length, capsule.radius, color);
}

} // namespace

core::Result<void> Hits::initialize(App& app) {
    core::Result<std::unique_ptr<hit_detection::HitDetection>> detection =
        app.create_module<hit_detection::HitDetection>();
    if (!detection.has_value()) {
        return detection.error();
    }
    return initialize(app, std::move(detection).value());
}

core::Result<void> Hits::initialize(App& app,
                                    std::unique_ptr<hit_detection::HitDetection> detection) {
    if (detection == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Hits needs a module"};
    }
    GroupNames groups{"default"};
    if (app.config().contains("hit_detection.groups")) {
        const auto names = app.config().get_string_list("hit_detection.groups");
        if (!names.has_value() || names->empty() || names->size() > k_most_groups) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'hit_detection.groups' must be a list of 1 to 32 names"};
        }
        groups.assign(names->begin(), names->end());
    }
    m_groups = std::move(groups);
    m_detection = std::move(detection);
    m_app = &app;
    app.scenes().register_component("weapon", [names = m_groups](ComponentContext& context) {
        return read_weapon(context, names);
    });
    app.scenes().register_component("hurt_box", [names = m_groups](ComponentContext& context) {
        return read_hurt_box(context, names);
    });
    return {};
}

std::span<const WeaponHit> Hits::update(World& world) {
    m_hits.clear();
    if (m_detection == nullptr) {
        return m_hits;
    }
    DREAM_PROFILE_ZONE("Hits");
    Registry& registry = world.registry();
    m_strikes.clear();
    m_targets.clear();
    m_weapons.clear();
    m_boxes.clear();

    // Where each is now is noted even when nothing swings, so a swing's first frame counts whole.
    for (const auto [entity, weapon, transform] :
         registry.view<Weapon, const WorldTransform>().each()) {
        const Capsule now = in_world(weapon, transform.matrix);
        if (weapon.swinging) {
            m_strikes.push_back({
                .shape = {weapon.before.value_or(now), now},
                .owner = entt::to_integral(owner_of(registry, entity, weapon.owner)),
                .groups = weapon.groups,
            });
            m_weapons.push_back(entity);
        }
        weapon.before = now;
    }
    for (const auto [entity, box, transform] :
         registry.view<HurtBox, const WorldTransform>().each()) {
        const Capsule now = in_world(box, transform.matrix);
        if (!m_strikes.empty()) {
            m_targets.push_back({
                .shape = {box.before.value_or(now), now},
                .owner = entt::to_integral(owner_of(registry, entity, box.owner)),
                .groups = box.groups,
            });
            m_boxes.push_back(entity);
        }
        box.before = now;
    }

    if (!m_strikes.empty()) {
        m_detection->find(m_strikes, m_targets, m_found);
        for (const hit_detection::Hit& found : m_found) {
            const Entity box = m_boxes[found.target];
            WeaponHit hit{
                .weapon = m_weapons[found.strike],
                .box = box,
                .part = registry.get<HurtBox>(box).part,
                .point = found.point,
                .normal = found.normal,
            };
            Weapon& weapon = registry.get<Weapon>(hit.weapon);
            hit.attacker = owner_of(registry, hit.weapon, weapon.owner);
            hit.victim = owner_of(registry, box, registry.get<HurtBox>(box).owner);
            const hit_detection::Moving& way = m_strikes[found.strike].shape;
            if (std::ranges::find(weapon.struck, hit.victim) != weapon.struck.end() ||
                behind_wall(hit, core::lerp(way.before.a, way.now.a, found.when))) {
                continue;
            }
            weapon.struck.push_back(hit.victim);
            m_hits.push_back(std::move(hit));
        }
        for (const Entity entity : m_weapons) {
            Weapon& weapon = registry.get<Weapon>(entity);
            if (weapon.ending) {
                weapon.swinging = false;
                weapon.ending = false;
            }
        }
    }
    // For the next flush, when listeners may destroy what they like.
    for (const WeaponHit& hit : m_hits) {
        m_app->events().enqueue(hit);
    }
    return m_hits;
}

bool Hits::behind_wall(const WeaponHit& hit, Vec3 from) const {
    if (m_physics == nullptr) {
        return false;
    }
    const Vec3 way = hit.point - from;
    const float distance = core::length(way);
    if (!(distance > 1e-4f)) {
        return false;
    }
    const auto wall = m_physics->cast_ray(from, way / distance, distance,
                                          {.layers = m_walls, .ignore = hit.attacker});
    return wall.has_value() && wall->entity != hit.victim && wall->entity != hit.box;
}

core::Result<std::uint32_t> Hits::groups(std::initializer_list<std::string_view> names) const {
    std::uint32_t bits = 0;
    for (const std::string_view name : names) {
        const core::Result<std::uint32_t> bit = group_bits(m_groups, name);
        if (!bit.has_value()) {
            return bit.error();
        }
        bits |= bit.value();
    }
    return bits;
}

void Hits::debug_draw(const World& world, DebugLines& lines) {
    const Registry& registry = world.registry();
    for (const auto [entity, box, transform] :
         registry.view<const HurtBox, const WorldTransform>().each()) {
        draw(lines, in_world(box, transform.matrix), {0.3f, 0.9f, 0.4f, 1.0f});
    }
    for (const auto [entity, weapon, transform] :
         registry.view<const Weapon, const WorldTransform>().each()) {
        draw(lines, in_world(weapon, transform.matrix),
             weapon.swinging ? Vec4{1.0f, 0.25f, 0.2f, 1.0f} : Vec4{0.7f, 0.7f, 0.7f, 1.0f});
    }
}

} // namespace dream::runtime
