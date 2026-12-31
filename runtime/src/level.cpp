#include "dream/runtime/level.h"

#include "dream/core/clock.h"
#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "dream/runtime/world_memory.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace dream::runtime {

using core::Vec3;
using level_streaming::Area;
using level_streaming::AreaWish;
using level_streaming::Wish;

namespace {

core::Error level_error(std::string_view path, std::string_view message) {
    return core::Error{core::ErrorCode::ParseError, std::format("Level '{}': {}", path, message)};
}

std::optional<Vec3> read_corner(const core::Config& config, const std::string& key) {
    const auto numbers = config.get_float_list(key);
    if (!numbers.has_value() || numbers->size() != 3 ||
        !std::ranges::all_of(*numbers, [](double value) { return std::isfinite(value); })) {
        return std::nullopt;
    }
    return Vec3{static_cast<float>((*numbers)[0]), static_cast<float>((*numbers)[1]),
                static_cast<float>((*numbers)[2])};
}

} // namespace

Level::Level() = default;

Level::~Level() {
    close();
}

core::Result<void> Level::initialize(App& app) {
    core::Result<std::unique_ptr<level_streaming::LevelStreaming>> streaming =
        app.create_module<level_streaming::LevelStreaming>();
    if (!streaming.has_value()) {
        return streaming.error();
    }
    if (app.has_module<visibility::Visibility>()) {
        if (auto ready = m_sight.initialize(app); !ready.has_value()) {
            return ready;
        }
    }
    return initialize(app, std::move(streaming).value());
}

core::Result<void> Level::initialize(App& app,
                                     std::unique_ptr<level_streaming::LevelStreaming> streaming) {
    if (streaming == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Level needs a level_streaming module"};
    }
    close();
    m_app = &app;
    m_streaming = std::move(streaming);
    m_on_scenes_changed = app.events().subscribe<ScenesChanged>(
        [this](const ScenesChanged& changed) { reload(changed); });
    return {};
}

core::Result<void> Level::open(std::string_view path, World& world) {
    if (m_app == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Level::initialize must succeed before a level opens"};
    }
    close();
    // Those left by a level whose world was destroyed before it closed. Not in close(), which a
    // level destroyed after its App calls too.
    for (const std::string& bundle : m_mounted) {
        m_app->asset_source()->unmount(bundle);
    }
    m_mounted.clear();
    const auto file = m_app->files().read(path);
    if (!file.has_value()) {
        return core::Error{file.error().code,
                           std::format("Level '{}': {}", path, file.error().message)};
    }
    const core::Result<core::Config> parsed = core::Config::parse(
        std::string_view(reinterpret_cast<const char*>(file.value().data()), file.value().size()));
    if (!parsed.has_value()) {
        return level_error(path, parsed.error().message);
    }
    const core::Config& config = parsed.value();

    std::vector<Area> areas;
    std::vector<Status> status;
    const std::vector<std::string_view> names = config.tables_in("areas");
    if (names.empty()) {
        return level_error(path, "it has no areas, each a table such as [areas.hall]");
    }
    for (const std::string_view name : names) {
        const std::string prefix = std::format("areas.{}", name);
        const auto invalid = [&](std::string_view message) {
            return level_error(path, std::format("area '{}': {}", name, message));
        };
        for (const std::string_view key : config.keys_in(prefix)) {
            if (key != "scene" && key != "min" && key != "max" && key != "doors" &&
                key != "always") {
                return invalid(std::format("unknown setting '{}'", key));
            }
        }
        const auto scene = config.get_string(prefix + ".scene");
        if (!scene.has_value()) {
            return invalid("'scene' must be a scene file's path");
        }
        const auto min = read_corner(config, prefix + ".min");
        const auto max = read_corner(config, prefix + ".max");
        if (!min.has_value() || !max.has_value() || min->x >= max->x || min->y >= max->y ||
            min->z >= max->z) {
            return invalid("'min' and 'max' must be three numbers each, with min below max");
        }
        Status one{.scene = std::string(*scene)};
        if (config.contains(prefix + ".always")) {
            const auto always = config.get_bool(prefix + ".always");
            if (!always.has_value()) {
                return invalid("'always' must be true or false");
            }
            one.always = *always;
        }
        constexpr std::string_view k_assets = "assets:/";
        if (m_app->asset_source() != nullptr && scene->starts_with(k_assets)) {
            const std::string_view bundle =
                m_app->asset_database().bundle_of(scene->substr(k_assets.size()));
            one.bundle = bundle == "base" ? "" : bundle;
        }
        areas.push_back(Area{.name = std::string(name), .bounds = {*min, *max}});
        status.push_back(std::move(one));
    }
    for (std::size_t from = 0; from < areas.size(); ++from) {
        const std::string key = std::format("areas.{}.doors", areas[from].name);
        if (!config.contains(key)) {
            continue;
        }
        const auto doors = config.get_string_list(key);
        if (!doors.has_value()) {
            return level_error(
                path, std::format("area '{}': 'doors' must be a list of areas", areas[from].name));
        }
        for (const std::string& door : *doors) {
            const auto to = std::ranges::find(areas, door, &Area::name);
            if (to == areas.end()) {
                return level_error(path, std::format("area '{}' has a door to '{}', which the "
                                                     "level doesn't have",
                                                     areas[from].name, door));
            }
            areas[from].doors.push_back(static_cast<std::uint32_t>(to - areas.begin()));
        }
    }

    std::vector<visibility::Opening> openings;
    std::vector<std::string> opening_names;
    for (const std::string_view name : config.tables_in("openings")) {
        const std::string prefix = std::format("openings.{}", name);
        const auto invalid = [&](std::string_view message) {
            return level_error(path, std::format("opening '{}': {}", name, message));
        };
        for (const std::string_view key : config.keys_in(prefix)) {
            if (key != "between" && key != "min" && key != "max") {
                return invalid(std::format("unknown setting '{}'", key));
            }
        }
        const auto between = config.get_string_list(prefix + ".between");
        if (!between.has_value() || between->size() != 2 || (*between)[0] == (*between)[1]) {
            return invalid("'between' must be two areas");
        }
        const auto from = std::ranges::find(areas, (*between)[0], &Area::name);
        const auto to = std::ranges::find(areas, (*between)[1], &Area::name);
        if (from == areas.end() || to == areas.end()) {
            return invalid(
                std::format("the level has no area '{}'", (*between)[from == areas.end() ? 0 : 1]));
        }
        const auto min = read_corner(config, prefix + ".min");
        const auto max = read_corner(config, prefix + ".max");
        if (!min.has_value() || !max.has_value() || min->x > max->x || min->y > max->y ||
            min->z > max->z) {
            return invalid("'min' and 'max' must be three numbers each, with min not above max");
        }
        openings.push_back({.from = static_cast<std::uint32_t>(from - areas.begin()),
                            .to = static_cast<std::uint32_t>(to - areas.begin()),
                            .bounds = {*min, *max}});
        opening_names.emplace_back(name);
    }
    if (!openings.empty()) {
        // Doors without one: nobody said what they show, so all of it.
        const std::size_t given = openings.size();
        for (std::uint32_t from = 0; from < areas.size(); ++from) {
            for (const std::uint32_t to : areas[from].doors) {
                const bool known = std::any_of(
                    openings.begin(), openings.begin() + static_cast<std::ptrdiff_t>(given),
                    [&](const visibility::Opening& opening) {
                        return (opening.from == from && opening.to == to) ||
                               (opening.from == to && opening.to == from);
                    });
                if (!known) {
                    openings.push_back({.from = from, .to = to, .bounds = {}});
                }
            }
        }
    }

    std::vector<core::Aabb> places;
    for (const Area& area : areas) {
        places.push_back(area.bounds);
    }
    m_sight.set_places(std::move(places), std::move(openings));
    m_openings = std::move(opening_names);
    m_path = path;
    m_areas = std::move(areas);
    m_status = std::move(status);
    m_wishes.assign(m_areas.size(), AreaWish{});
    m_streaming->set_areas(m_areas);
    m_world = &world;
    m_world_lifetime = world.lifetime();
    return {};
}

void Level::close() {
    if (m_world != nullptr && !m_world_lifetime.expired()) {
        cancel_load();
        for (std::uint32_t area = 0; area < m_status.size(); ++area) {
            if (m_status[area].state == AreaState::Ready) {
                unload(area);
            }
        }
        unload_some(std::numeric_limits<double>::infinity());
    }
    m_load.reset();
    m_loading.reset();
    m_world = nullptr;
    m_sight.set_places({}, {});
    m_openings.clear();
    m_areas.clear();
    m_status.clear();
    m_wishes.clear();
}

std::optional<std::uint32_t> Level::find(std::string_view name) const {
    const auto found = std::ranges::find(m_areas, name, &Area::name);
    return found == m_areas.end()
               ? std::nullopt
               : std::optional(static_cast<std::uint32_t>(found - m_areas.begin()));
}

AreaState Level::state(std::string_view name) const {
    const std::optional<std::uint32_t> area = find(name);
    return area.has_value() ? m_status[*area].state : AreaState::Unloaded;
}

void Level::keep(std::string_view name, bool keep) {
    if (const std::optional<std::uint32_t> area = find(name)) {
        m_status[*area].keep = keep;
    }
}

void Level::set_open(std::string_view opening, bool open) {
    if (const auto found = std::ranges::find(m_openings, opening); found != m_openings.end()) {
        m_sight.set_open(static_cast<std::uint32_t>(found - m_openings.begin()), open);
    }
}

void Level::remember_in(WorldMemory* memory) {
    m_memory = memory;
}

std::string Level::memory_key(std::uint32_t area) const {
    return std::format("{}/{}", m_path, m_areas[area].name);
}

void Level::note_places() {
    if (m_memory == nullptr || m_world == nullptr || m_world_lifetime.expired()) {
        return;
    }
    for (std::uint32_t area = 0; area < m_status.size(); ++area) {
        if (m_status[area].state == AreaState::Ready) {
            m_memory->note(*m_world, memory_key(area), false);
        }
    }
}

AreaWish Level::wish_of(std::uint32_t area) const {
    AreaWish wish = m_wishes[area];
    if (m_status[area].always || m_status[area].keep) {
        // After where the player is, unless that is here too.
        if (wish.wish != Wish::Load) {
            wish = AreaWish{Wish::Load, std::numeric_limits<float>::lowest()};
        }
    }
    return wish;
}

void Level::update(Vec3 viewer, float seconds) {
    if (m_world == nullptr || m_world_lifetime.expired()) {
        return;
    }
    DREAM_PROFILE_ZONE("Level");
    m_streaming->update(viewer, seconds, m_wishes);
    for (std::uint32_t area = 0; area < m_status.size(); ++area) {
        if (wish_of(area).wish != Wish::Unload) {
            continue;
        }
        if (m_loading == area) {
            cancel_load();
        } else if (m_status[area].state == AreaState::Ready) {
            unload(area);
        } else if (m_status[area].state == AreaState::Failed) {
            m_status[area].state = AreaState::Unloaded;
        }
    }

    const core::TimePoint start = core::now();
    const double budget = m_app->assets().seconds_left();
    unload_some(budget);
    load_some(budget - std::chrono::duration<double>(core::now() - start).count());
}

void Level::finish_loading() {
    if (m_world == nullptr || m_world_lifetime.expired()) {
        return;
    }
    unload_some(std::numeric_limits<double>::infinity());
    while (m_loading.has_value() || next_to_load().has_value()) {
        load_some(std::numeric_limits<double>::infinity());
        m_app->assets().finish_background_loads();
    }
}

std::optional<std::uint32_t> Level::next_to_load() const {
    std::optional<std::uint32_t> best;
    float highest = 0.0f;
    for (std::uint32_t area = 0; area < m_status.size(); ++area) {
        const AreaWish wish = wish_of(area);
        if (m_status[area].state == AreaState::Unloaded && wish.wish == Wish::Load &&
            (!best.has_value() || wish.priority > highest)) {
            best = area;
            highest = wish.priority;
        }
    }
    return best;
}

void Level::load_some(double seconds) {
    if (!m_loading.has_value()) {
        const std::optional<std::uint32_t> next = next_to_load();
        if (!next.has_value()) {
            return;
        }
        Status& status = m_status[*next];
        // One that the game mounted is the game's to unmount.
        if (!status.bundle.empty() && !m_app->asset_source()->mounted(status.bundle)) {
            const auto mounted = m_app->asset_source()->mount(status.bundle);
            if (!mounted.has_value()) {
                DREAM_LOG_ERROR("Level: area '{}': {}", m_areas[*next].name,
                                mounted.error().message);
                status.state = AreaState::Failed;
                return;
            }
            m_mounted.push_back(status.bundle);
        }
        status.state = AreaState::Loading;
        m_loading = next;
        SceneEdits edits;
        if (m_memory != nullptr) {
            const std::string key = memory_key(*next);
            // Those of a world that was destroyed before the level closed.
            m_memory->forget_loading(key);
            edits.leave_out = [memory = m_memory, key](std::string_view name) {
                return memory->is_gone(key, name);
            };
            edits.finish = [memory = m_memory, key, world = m_world](Entity entity,
                                                                     std::string_view name) {
                memory->restore(*world, entity, key, name);
            };
        }
        m_load = m_app->scenes().load_in_background(status.scene, m_world, std::move(edits));
    }
    if (!m_load->update(seconds)) {
        return;
    }

    const std::uint32_t area = *m_loading;
    const std::unique_ptr<SceneLoad> load = std::exchange(m_load, nullptr);
    m_loading.reset();
    if (load->error().has_value()) {
        if (m_memory != nullptr) {
            m_memory->forget_loading(memory_key(area));
        }
        DREAM_LOG_ERROR("Level: area '{}': {}", m_areas[area].name, load->error()->message);
        set_unloaded(area, AreaState::Failed);
        return;
    }
    Registry& registry = m_world->registry();
    for (const Entity entity : load->entities()) {
        if (registry.valid(entity)) {
            registry.emplace_or_replace<InArea>(entity, area);
        }
    }
    m_status[area].state = AreaState::Ready;
    // Last, as a listener may close the level.
    m_app->events().publish(AreaLoaded{m_world, m_areas[area].name, area});
}

void Level::cancel_load() {
    if (!m_loading.has_value()) {
        return;
    }
    m_load.reset();
    if (m_memory != nullptr) {
        m_memory->forget_loading(memory_key(*m_loading));
    }
    set_unloaded(*std::exchange(m_loading, std::nullopt), AreaState::Unloaded);
}

void Level::unload(std::uint32_t area) {
    if (m_memory != nullptr) {
        m_memory->note(*m_world, memory_key(area), true);
    }
    m_status[area].state = AreaState::Unloading;
    for (const auto [entity, in] : m_world->registry().view<const InArea>().each()) {
        if (in.area == area) {
            m_status[area].leaving.push_back(entity);
        }
    }
    // Last, as a listener may close the level.
    m_app->events().publish(AreaUnloading{m_world, m_areas[area].name, area});
}

void Level::unload_some(double seconds) {
    const core::TimePoint start = core::now();
    for (std::uint32_t area = 0; area < m_status.size(); ++area) {
        if (m_status[area].state != AreaState::Unloading) {
            continue;
        }
        std::vector<Entity>& leaving = m_status[area].leaving;
        while (!leaving.empty()) {
            const Entity entity = leaving.back();
            leaving.pop_back();
            // Not one that the game took out of the area since.
            const InArea* const in = m_world->registry().valid(entity)
                                         ? m_world->registry().try_get<InArea>(entity)
                                         : nullptr;
            if (in != nullptr && in->area == area) {
                m_world->destroy_entity(entity);
            }
            if (std::chrono::duration<double>(core::now() - start).count() >= seconds) {
                break;
            }
        }
        if (!leaving.empty()) {
            return;
        }
        set_unloaded(area, AreaState::Unloaded);
    }
}

void Level::set_unloaded(std::uint32_t area, AreaState state) {
    m_status[area].state = state;
    const std::string& bundle = m_status[area].bundle;
    const auto mounted = std::ranges::find(m_mounted, bundle);
    if (mounted == m_mounted.end()) {
        return;
    }
    const bool used = std::ranges::any_of(m_status, [&](const Status& other) {
        return other.bundle == bundle && other.state != AreaState::Unloaded &&
               other.state != AreaState::Failed;
    });
    if (!used) {
        m_app->asset_source()->unmount(bundle);
        m_mounted.erase(mounted);
    }
}

void Level::reload(const ScenesChanged& changed) {
    if (m_world == nullptr || m_world_lifetime.expired()) {
        return;
    }
    // The next updates load them again.
    for (std::uint32_t area = 0; area < m_status.size(); ++area) {
        if (std::ranges::find(changed.paths, m_status[area].scene) == changed.paths.end()) {
            continue;
        }
        if (m_loading == area) {
            cancel_load();
        } else if (m_status[area].state == AreaState::Ready) {
            // Whoever changed it wants to see it as it now is.
            if (m_memory != nullptr) {
                m_memory->forget_loading(memory_key(area));
            }
            unload(area);
        } else if (m_status[area].state == AreaState::Failed) {
            m_status[area].state = AreaState::Unloaded;
        }
    }
}

} // namespace dream::runtime
