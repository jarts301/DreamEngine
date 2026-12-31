#include "dream/runtime/navigation.h"

#include "dream/core/log.h"
#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "shape_surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <utility>

namespace dream::runtime {
namespace {

using core::Quat;
using core::Vec3;

// A goal that moved this far, in meters, needs a new way, but not more often than this, in seconds.
constexpr float k_goal_moved = 0.3f;
constexpr float k_plan_again = 0.2f;
// How often one that can't get there looks again.
constexpr float k_try_again = 0.7f;
// How near a corner is reached.
constexpr float k_at_corner = 0.15f;
// How often to see whether it gets anywhere, and how often it may not.
constexpr float k_stuck_seconds = 0.8f;
constexpr int k_most_stuck = 3;

core::Result<void> read_navigator(ComponentContext& context,
                                  const std::vector<navigation::WalkerKind>& kinds) {
    if (auto known = context.data.check_keys({"kind", "speed", "turn_speed", "reach"});
        !known.has_value()) {
        return known;
    }
    Navigator navigator;
    SettingReader read(context.data);
    if (context.data.has("kind")) {
        std::string name;
        read.text("kind", name);
        const auto found = std::ranges::find(kinds, name, &navigation::WalkerKind::name);
        if (found == kinds.end()) {
            read.fail(
                std::format("no walker named '{}' in the setting 'navigation.walkers'", name));
        } else {
            navigator.kind = static_cast<std::uint32_t>(found - kinds.begin());
        }
    }
    std::optional<float> turn;
    read.number("speed", navigator.speed);
    read.angle("turn_speed", turn);
    read.number("reach", navigator.reach);
    if (!(navigator.speed >= 0.0f) || !(turn.value_or(0.0f) >= 0.0f) || !(navigator.reach > 0.0f)) {
        read.fail("a navigator's speeds can't be negative, and 'reach' must be more than 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    navigator.turn_speed_radians = turn.value_or(navigator.turn_speed_radians);
    context.world.registry().emplace_or_replace<Navigator>(context.entity, std::move(navigator));
    return {};
}

core::Result<void> read_blocker(ComponentContext& context) {
    if (auto known = context.data.check_keys({"half_extents", "offset", "enabled"});
        !known.has_value()) {
        return known;
    }
    NavigationBlocker blocker;
    SettingReader read(context.data);
    read.vec3("half_extents", blocker.half_extents);
    read.vec3("offset", blocker.offset);
    read.flag("enabled", blocker.enabled);
    const Vec3 half = blocker.half_extents;
    if (!(half.x > 0.0f && half.y > 0.0f && half.z > 0.0f)) {
        read.fail("'half_extents' must be more than 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<NavigationBlocker>(context.entity, blocker);
    return {};
}

core::Error mistake(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

core::Result<std::vector<navigation::WalkerKind>> read_kinds(const core::Config& config) {
    std::vector<navigation::WalkerKind> kinds;
    for (const std::string_view name : config.tables_in("navigation.walkers")) {
        navigation::WalkerKind kind{.name = std::string(name)};
        float slope = 45.0f;
        const std::string table = std::format("navigation.walkers.{}", name);
        for (const std::string_view key : config.keys_in(table)) {
            float* const into = key == "radius"        ? &kind.radius
                                : key == "height"      ? &kind.height
                                : key == "step_height" ? &kind.step_height
                                : key == "max_slope"   ? &slope
                                                       : nullptr;
            const auto value = config.get_float(std::format("{}.{}", table, key));
            if (into == nullptr || !value.has_value()) {
                return mistake(std::format("Setting '{}.{}' must be a number, and one of radius, "
                                           "height, step_height and max_slope",
                                           table, key));
            }
            *into = static_cast<float>(*value);
        }
        kind.max_slope_radians = core::radians(slope);
        kinds.push_back(std::move(kind));
    }
    if (kinds.empty()) {
        kinds.push_back({.name = "default"});
    }
    return kinds;
}

core::Result<std::uint32_t> read_level_layers(const core::Config& config) {
    if (!config.contains("navigation.layers")) {
        return physics3d::k_all_layers;
    }
    const auto names = config.get_string_list("navigation.layers");
    if (!names.has_value() || names->empty()) {
        return mistake("Setting 'navigation.layers' must be a list of layers' names");
    }
    // Without the setting, Physics3D has this one layer.
    static const std::array<std::string, 1> k_default_layers{"default"};
    const std::span<const std::string> known =
        config.get_string_list("physics3d.layers").value_or(k_default_layers);
    std::uint32_t bits = 0;
    for (const std::string& name : *names) {
        const auto found = std::ranges::find(known, name);
        if (found == known.end()) {
            return mistake(std::format("Setting 'navigation.layers': there is no layer '{}' in "
                                       "'physics3d.layers'",
                                       name));
        }
        bits |= std::uint32_t{1} << static_cast<std::uint32_t>(found - known.begin());
    }
    return bits;
}

Vec3 flat(Vec3 v) {
    return {v.x, 0.0f, v.z};
}

bool same_turn(Quat a, Quat b) {
    return std::abs(core::dot(a, b)) > 0.9999f;
}

} // namespace

core::Result<void> Navigation::initialize(App& app) {
    core::Result<std::unique_ptr<navigation::Navigation>> module =
        app.create_module<navigation::Navigation>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> Navigation::initialize(App& app,
                                          std::unique_ptr<navigation::Navigation> module) {
    if (module == nullptr) {
        return mistake("Navigation needs a navigation module");
    }
    core::Result<std::vector<navigation::WalkerKind>> kinds = read_kinds(app.config());
    if (!kinds.has_value()) {
        return kinds.error();
    }
    const core::Result<std::uint32_t> layers = read_level_layers(app.config());
    if (!layers.has_value()) {
        return layers.error();
    }
    if (auto set = module->set_kinds(kinds.value()); !set.has_value()) {
        return set;
    }
    m_pieces.clear();
    m_blockers.clear();
    m_world = 0;
    m_module = std::move(module);
    m_kinds = std::move(kinds).value();
    m_layers = layers.value();

    using core::FieldInfo;
    using core::FieldKind;
    std::vector<std::string> names;
    for (const navigation::WalkerKind& kind : m_kinds) {
        names.push_back(kind.name);
    }
    app.scenes().register_component(
        "navigator",
        [known = m_kinds](ComponentContext& context) { return read_navigator(context, known); },
        {FieldInfo{.name = "kind",
                   .kind = FieldKind::Choice,
                   .fallback = core::ConfigValue{names.front()},
                   .choices = names,
                   .help = "Which of the project's walkers it is"},
         FieldInfo{.name = "speed", .kind = FieldKind::Number, .fallback = core::ConfigValue{1.5}},
         FieldInfo{.name = "turn_speed",
                   .kind = FieldKind::Number,
                   .fallback = core::ConfigValue{360.0},
                   .help = "Degrees per second, or 0 to never turn by itself"},
         FieldInfo{
             .name = "reach", .kind = FieldKind::Number, .fallback = core::ConfigValue{0.3}}});
    app.scenes().register_component(
        "navigation_blocker", &read_blocker,
        {FieldInfo{.name = "half_extents",
                   .kind = FieldKind::Vec3,
                   .fallback = core::ConfigValue{std::vector<double>{0.5, 1.0, 0.5}}},
         FieldInfo{.name = "offset",
                   .kind = FieldKind::Vec3,
                   .fallback = core::ConfigValue{std::vector<double>{0.0, 0.0, 0.0}}},
         FieldInfo{
             .name = "enabled", .kind = FieldKind::Flag, .fallback = core::ConfigValue{true}}});
    return {};
}

std::optional<std::uint32_t> Navigation::kind(std::string_view name) const {
    const auto found = std::ranges::find(m_kinds, name, &navigation::WalkerKind::name);
    return found == m_kinds.end()
               ? std::nullopt
               : std::optional<std::uint32_t>(static_cast<std::uint32_t>(found - m_kinds.begin()));
}

void Navigation::read_bodies(const Registry& registry) {
    for (const auto [entity, body, transform] :
         registry.view<const RigidBody3D, const Transform>().each()) {
        if (body.desc.motion != physics3d::MotionType::Static || body.desc.is_sensor ||
            body.failed || (body.desc.layers & m_layers) == 0) {
            continue;
        }
        Piece& piece = m_pieces[entity];
        piece.seen = true;
        // A body made again may have another shape. It gets its first one some time after this.
        const bool made_again = piece.body.is_valid() && piece.body != body.body;
        const bool same = piece.handle.is_valid() && !made_again &&
                          core::length(piece.position - transform.position) < 1e-3f &&
                          same_turn(piece.rotation, transform.rotation);
        piece.body = body.body;
        if (same) {
            continue;
        }
        m_module->remove_piece(piece.handle);
        piece.position = transform.position;
        piece.rotation = transform.rotation;
        piece.handle = m_module->add_piece(
            surface_of(body.desc.shape, transform.position, transform.rotation));
    }
}

void Navigation::read_blockers(const Registry& registry) {
    for (const auto [entity, blocker, transform] :
         registry.view<const NavigationBlocker, const WorldTransform>().each()) {
        if (!blocker.enabled) {
            continue;
        }
        const Vec3 at = core::transform_point(transform.matrix, blocker.offset);
        const Quat rotation = core::rotation_of(transform.matrix);
        const auto [found, added] = m_blockers.try_emplace(entity);
        Piece& piece = found->second;
        piece.seen = true;
        const bool moves = !added && core::length(piece.last - at) > 1e-3f;
        piece.last = at;
        const bool same = piece.handle.is_valid() && core::length(piece.position - at) < 0.05f &&
                          same_turn(piece.rotation, rotation) &&
                          piece.half_extents == blocker.half_extents;
        // A door that swings closes the way where it comes to rest, not everywhere it passes.
        if (same || moves) {
            continue;
        }
        m_module->remove_piece(piece.handle);
        piece.position = at;
        piece.rotation = rotation;
        piece.half_extents = blocker.half_extents;
        piece.handle = m_module->add_piece(
            surface_of(physics3d::BoxShape{blocker.half_extents}, at, rotation));
    }
}

void Navigation::drop_unseen() {
    for (auto* const pieces : {&m_pieces, &m_blockers}) {
        for (auto it = pieces->begin(); it != pieces->end();) {
            if (std::exchange(it->second.seen, false)) {
                ++it;
            } else {
                m_module->remove_piece(it->second.handle);
                it = pieces->erase(it);
            }
        }
    }
}

void Navigation::read_level(World& world) {
    if (world.id() != m_world) {
        m_world = world.id();
        drop_unseen(); // None has been seen, so all of the last world's go.
    }
    read_bodies(world.registry());
    read_blockers(world.registry());
    drop_unseen();
}

void Navigation::finish(World& world) {
    if (m_module == nullptr) {
        return;
    }
    world.update_transforms();
    read_level(world);
    m_module->finish();
}

void Navigation::update(World& world, float seconds) {
    if (m_module == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Navigation");
    read_level(world);
    m_module->update();
    walk(world, seconds);
}

void Navigation::plan(const Vec3& at, Navigator& navigator) {
    Navigator::Progress& progress = navigator.progress;
    const navigation::Found found =
        m_module->find_path(navigator.kind, at, *navigator.goal, navigator.corners);
    progress.planned_for = *navigator.goal;
    progress.version = m_module->version();
    progress.age = 0.0f;
    progress.has_plan = true;
    progress.whole = found == navigation::Found::Whole;
    progress.next = 0;
    progress.was_at = at;
    progress.since = 0.0f;
}

void Navigation::walk(World& world, float seconds) {
    Registry& registry = world.registry();
    m_movers.clear();
    m_walking.clear();
    for (const auto [entity, character, transform] :
         registry.view<Character3D, const Transform>().each()) {
        navigation::Mover mover{.position = transform.position,
                                .velocity = flat(character.velocity),
                                .wanted = flat(character.velocity),
                                .radius = character.desc.shape.radius,
                                .steers = false};
        m_walking.push_back(k_no_entity);
        Navigator* const navigator = registry.try_get<Navigator>(entity);
        if (navigator == nullptr) {
            m_movers.push_back(mover);
            continue;
        }
        Navigator::Progress& progress = navigator->progress;
        if (!navigator->goal.has_value()) {
            if (std::exchange(progress.walks, false)) {
                character.walk = {};
            }
            progress = {};
            navigator->corners.clear();
            navigator->state = Navigator::State::Idle;
            m_movers.push_back(mover);
            continue;
        }

        const Vec3 at = transform.position;
        progress.age += seconds;
        const bool moved = core::length(progress.planned_for - *navigator->goal) > k_goal_moved;
        const bool changed = progress.version != m_module->version();
        const bool waits = navigator->state == Navigator::State::Blocked;
        if (!progress.has_plan || ((moved || changed) && progress.age >= k_plan_again) ||
            (waits && progress.age >= k_try_again)) {
            const int stuck = moved || changed ? 0 : progress.stuck;
            plan(at, *navigator);
            progress.stuck = stuck;
        }

        // Around the corners it has reached.
        while (progress.next + 1 < navigator->corners.size() &&
               core::length(flat(navigator->corners[progress.next] - at)) < k_at_corner) {
            ++progress.next;
        }
        const bool has_way = progress.next < navigator->corners.size();
        const Vec3 way = has_way ? flat(navigator->corners[progress.next] - at) : Vec3{};
        const float distance = core::length(way);
        const bool last = progress.next + 1 >= navigator->corners.size();
        // Where the way ends, which the ground may keep a little from the goal.
        const bool there = has_way && last && distance <= navigator->reach;
        const bool stands_at_goal =
            core::length(flat(*navigator->goal - at)) <= navigator->reach &&
            std::abs(navigator->goal->y - at.y) < character.desc.shape.half_height * 2.0f;
        if (stands_at_goal || (there && progress.whole && !moved)) {
            navigator->state = Navigator::State::Arrived;
            progress.stuck = 0;
        } else if (!has_way || (there && !progress.whole) || progress.stuck >= k_most_stuck) {
            navigator->state = Navigator::State::Blocked;
            // Lets it try again after a while.
            progress.stuck = progress.age >= k_try_again * 0.9f ? 0 : progress.stuck;
        } else {
            navigator->state = Navigator::State::Walking;
        }

        mover.kind = navigator->kind;
        mover.wanted = {};
        if (navigator->state == Navigator::State::Walking) {
            // Slower into its place, so that it doesn't walk past it.
            const float speed =
                last ? std::min(navigator->speed, 0.2f + distance * 4.0f) : navigator->speed;
            mover.wanted = distance > 1e-4f ? way * (speed / distance) : Vec3{};
            mover.steers = true;

            progress.since += seconds;
            if (progress.since >= k_stuck_seconds) {
                const bool slow = core::length(at - progress.was_at) <
                                  0.15f * std::min(navigator->speed, speed) * progress.since;
                progress.was_at = at;
                progress.since = 0.0f;
                progress.stuck = slow ? progress.stuck + 1 : 0;
                if (slow) {
                    const int stuck = progress.stuck;
                    plan(at, *navigator);
                    progress.stuck = stuck;
                }
            }
        }
        progress.walks = true;
        m_walking.back() = entity;
        m_movers.push_back(mover);
    }

    m_module->steer(m_movers);
    for (std::size_t i = 0; i < m_walking.size(); ++i) {
        if (m_walking[i] == k_no_entity) {
            continue;
        }
        auto [character, transform, navigator] =
            registry.get<Character3D, Transform, const Navigator>(m_walking[i]);
        character.walk = flat(m_movers[i].wanted);
        if (navigator.turn_speed_radians > 0.0f && core::length(character.walk) > 0.05f) {
            const Quat aim = core::quat_from_axis_angle(
                {0.0f, 1.0f, 0.0f}, std::atan2(-character.walk.x, -character.walk.z));
            const float angle =
                2.0f * std::acos(std::min(std::abs(core::dot(transform.rotation, aim)), 1.0f));
            const float most = navigator.turn_speed_radians * seconds;
            transform.rotation =
                angle <= most ? aim : core::slerp(transform.rotation, aim, most / angle);
        }
    }
}

void Navigation::debug_draw(const World& world, DebugLines& lines, std::uint32_t kind) const {
    if (m_module == nullptr) {
        return;
    }
    std::vector<Vec3> edges;
    m_module->outline(kind, edges);
    const Vec3 up{0.0f, 0.03f, 0.0f};
    for (std::size_t i = 0; i + 1 < edges.size(); i += 2) {
        lines.line(edges[i] + up, edges[i + 1] + up, {0.1f, 0.4f, 1.0f, 1.0f});
    }
    for (const auto [entity, navigator, transform] :
         world.registry().view<const Navigator, const Transform>().each()) {
        Vec3 from = transform.position;
        for (std::size_t i = navigator.progress.next; i < navigator.corners.size(); ++i) {
            lines.line(from + up * 2.0f, navigator.corners[i] + up * 2.0f,
                       {1.0f, 0.8f, 0.1f, 1.0f});
            from = navigator.corners[i];
        }
    }
}

} // namespace dream::runtime
