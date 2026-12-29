#include "dream/runtime/interactions.h"

#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <utility>

namespace dream::runtime {
namespace {

using core::Vec3;

core::Result<void> read_interactable(ComponentContext& context) {
    if (auto known = context.data.check_keys(
            {"action", "reach", "offset", "hold_seconds", "priority", "enabled"});
        !known.has_value()) {
        return known;
    }
    Interactable thing;
    SettingReader read(context.data);
    if (context.data.has("action")) {
        read.text("action", thing.action);
    }
    read.number("reach", thing.reach);
    read.vec3("offset", thing.offset);
    read.number("hold_seconds", thing.hold_seconds);
    read.integer("priority", thing.priority);
    read.flag("enabled", thing.enabled);
    if (!(thing.reach > 0.0f)) {
        read.fail("'reach' must be more than 0");
    }
    if (!(thing.hold_seconds >= 0.0f)) {
        read.fail("'hold_seconds' must be 0 or more");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Interactable>(context.entity, std::move(thing));
    return {};
}

// Whether `entity` is `above`, or a child of it, however far down.
bool belongs_to(const Registry& registry, Entity entity, Entity above) {
    while (registry.valid(entity)) {
        if (entity == above) {
            return true;
        }
        const Parent* const parent = registry.try_get<Parent>(entity);
        if (parent == nullptr) {
            return false;
        }
        entity = parent->entity;
    }
    return false;
}

} // namespace

core::Result<void> Interactions::initialize(App& app) {
    core::Result<std::unique_ptr<interaction::Interaction>> module =
        app.create_module<interaction::Interaction>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> Interactions::initialize(App& app,
                                            std::unique_ptr<interaction::Interaction> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Interactions needs an interaction module"};
    }
    m_app = &app;
    m_interaction = std::move(module);
    using core::FieldInfo;
    using core::FieldKind;
    app.scenes().register_component(
        "interactable", &read_interactable,
        {FieldInfo{.name = "action",
                   .kind = FieldKind::Text,
                   .fallback = core::ConfigValue{std::string()},
                   .help = "Which kind it is, for the game to tell"},
         FieldInfo{.name = "reach", .kind = FieldKind::Number, .fallback = core::ConfigValue{1.5}},
         FieldInfo{.name = "offset",
                   .kind = FieldKind::Vec3,
                   .fallback = core::ConfigValue{std::vector<double>{0.0, 0.0, 0.0}}},
         FieldInfo{
             .name = "hold_seconds", .kind = FieldKind::Number, .fallback = core::ConfigValue{0.0}},
         FieldInfo{.name = "priority",
                   .kind = FieldKind::Integer,
                   .fallback = core::ConfigValue{std::int64_t{0}}},
         FieldInfo{
             .name = "enabled", .kind = FieldKind::Flag, .fallback = core::ConfigValue{true}}});
    return {};
}

bool Interactions::behind_wall(const World& world, Vec3 from, Vec3 to, Entity by,
                               Entity entity) const {
    const Vec3 way = to - from;
    const float distance = core::length(way);
    if (m_physics == nullptr || !(distance > 1e-4f)) {
        return false;
    }
    const auto hit = m_physics->cast_ray(from, way / distance, distance,
                                         QueryFilter3D{.layers = m_walls, .ignore = by});
    // What is hung on a wall or stands on a table is a little inside of it.
    constexpr float k_slack = 0.05f;
    return hit.has_value() && hit->distance < distance - k_slack &&
           !belongs_to(world.registry(), hit->entity, entity) &&
           !belongs_to(world.registry(), entity, hit->entity);
}

void Interactions::update(World& world, const interaction::Player& player, Entity by,
                          bool button_down, float seconds) {
    const bool pressed = button_down && !m_was_down;
    m_was_down = button_down;
    if (m_interaction == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Interactions");
    m_candidates.clear();
    m_entities.clear();
    for (const auto [entity, thing, transform] :
         world.registry().view<const Interactable, const WorldTransform>().each()) {
        if (!thing.enabled || entity == by) {
            continue;
        }
        const Vec3 at = core::transform_point(transform.matrix, thing.offset);
        if (!(core::length(at - player.position) <= thing.reach) ||
            behind_wall(world, player.position, at, by, entity)) {
            continue;
        }
        m_candidates.push_back({.id = entt::to_integral(entity),
                                .position = at,
                                .reach = thing.reach,
                                .priority = thing.priority});
        m_entities.push_back(entity);
    }
    const std::optional<std::size_t> chosen = m_interaction->choose(
        player, m_candidates,
        m_current != k_no_entity ? std::optional<std::uint64_t>(entt::to_integral(m_current))
                                 : std::nullopt);
    const Entity now =
        chosen.has_value() && *chosen < m_entities.size() ? m_entities[*chosen] : k_no_entity;
    if (now != m_current) {
        m_current = now;
        m_using = false;
    }
    if (pressed) {
        m_using = m_current != k_no_entity;
        m_held = 0.0f;
    } else if (m_using) {
        m_held += seconds;
    }
    if (!button_down) {
        m_using = false;
    }
    m_progress = 0.0f;
    if (!m_using) {
        return;
    }
    const Interactable& thing = world.registry().get<Interactable>(m_current);
    if (m_held < thing.hold_seconds) {
        m_progress = std::clamp(m_held / thing.hold_seconds, 0.0f, 1.0f);
        return;
    }
    m_using = false;
    // Last, as a listener may destroy the entity, or the world.
    m_app->events().publish(Interacted{&world, m_current, thing.action});
}

} // namespace dream::runtime
