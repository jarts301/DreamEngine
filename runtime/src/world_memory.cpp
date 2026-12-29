#include "dream/runtime/world_memory.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/level.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

using world_state::Value;

// The runtime's own, which no name in a scene file or of a value is likely to be.
constexpr std::string_view k_gone = "#gone";
constexpr std::string_view k_place = "#place";
constexpr std::string_view k_game = "#game";

std::string joined(std::string_view first, std::string_view second) {
    return std::format("{}/{}", first, second);
}

std::string key_of(const World& world, Entity entity) {
    const Registry& registry = world.registry();
    const Remembered* const remembered =
        registry.valid(entity) ? registry.try_get<Remembered>(entity) : nullptr;
    if (remembered == nullptr) {
        return {};
    }
    if (!remembered->key.empty()) {
        return remembered->key;
    }
    const Name* const name = registry.try_get<Name>(entity);
    return name != nullptr ? joined("", name->value) : std::string();
}

Value place_of(const Transform& transform) {
    return std::vector<double>{transform.position.x, transform.position.y, transform.position.z,
                               transform.rotation.x, transform.rotation.y, transform.rotation.z,
                               transform.rotation.w};
}

core::Result<void> read_remembered(ComponentContext& context) {
    if (auto known = context.data.check_keys({"place"}); !known.has_value()) {
        return known;
    }
    Remembered remembered;
    SettingReader read(context.data);
    read.flag("place", remembered.place);
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Remembered>(context.entity, std::move(remembered));
    return {};
}

} // namespace

core::Result<void> WorldMemory::initialize(App& app) {
    core::Result<std::unique_ptr<world_state::WorldState>> state =
        app.create_module<world_state::WorldState>();
    if (!state.has_value()) {
        return state.error();
    }
    return initialize(app, std::move(state).value());
}

core::Result<void> WorldMemory::initialize(App& app,
                                           std::unique_ptr<world_state::WorldState> state) {
    if (state == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "WorldMemory needs a world_state module"};
    }
    m_state = std::move(state);
    m_watched.clear();
    app.scenes().register_component(
        "remembered", &read_remembered,
        {core::FieldInfo{.name = "place",
                         .kind = core::FieldKind::Flag,
                         .fallback = core::ConfigValue{true},
                         .help = "Whether it comes back where it was left"}});
    return {};
}

void WorldMemory::set(const World& world, Entity entity, std::string_view name, Value value) {
    const std::string key = key_of(world, entity);
    if (key.empty()) {
        DREAM_LOG_ERROR("WorldMemory: '{}' isn't kept, as its entity has no 'remembered' component",
                        name);
        return;
    }
    if (m_state != nullptr) {
        m_state->set(joined(key, name), std::move(value));
    }
}

std::optional<Value> WorldMemory::get(const World& world, Entity entity,
                                      std::string_view name) const {
    const std::string key = key_of(world, entity);
    return m_state != nullptr && !key.empty() ? m_state->get(joined(key, name)) : std::nullopt;
}

bool WorldMemory::is_set(const World& world, Entity entity, std::string_view name) const {
    return get(world, entity, name) == Value{true};
}

void WorldMemory::set(std::string_view name, Value value) {
    if (m_state != nullptr) {
        m_state->set(joined(k_game, name), std::move(value));
    }
}

std::optional<Value> WorldMemory::get(std::string_view name) const {
    return m_state != nullptr ? m_state->get(joined(k_game, name)) : std::nullopt;
}

std::string WorldMemory::write() const {
    return m_state != nullptr ? m_state->write() : std::string();
}

core::Result<void> WorldMemory::read(std::string_view text) {
    if (m_state == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "WorldMemory::initialize must succeed before it reads"};
    }
    return m_state->read(text);
}

void WorldMemory::clear() {
    if (m_state != nullptr) {
        m_state->clear();
    }
}

bool WorldMemory::is_gone(std::string_view area, std::string_view name) const {
    return m_state != nullptr &&
           m_state->get(joined(joined(area, name), k_gone)) == std::optional(Value{true});
}

void WorldMemory::restore(World& world, Entity entity, std::string_view area,
                          std::string_view name) {
    Remembered* const remembered = world.registry().try_get<Remembered>(entity);
    if (m_state == nullptr || remembered == nullptr) {
        return;
    }
    remembered->key = joined(area, name);
    m_watched[std::string(area)].push_back(Watched{entity, remembered->key});
    if (!remembered->place) {
        return;
    }
    const std::optional<Value> kept = m_state->get(joined(remembered->key, k_place));
    const auto* const numbers =
        kept.has_value() ? std::get_if<std::vector<double>>(&*kept) : nullptr;
    // A save can be from another version of the game, or changed by hand.
    if (numbers == nullptr || numbers->size() != 7 ||
        !std::ranges::all_of(*numbers, [](double number) { return std::isfinite(number); })) {
        return;
    }
    const auto at = [&](std::size_t index) { return static_cast<float>((*numbers)[index]); };
    Transform& transform = world.registry().get<Transform>(entity);
    transform.position = {at(0), at(1), at(2)};
    transform.rotation = core::Quat{at(3), at(4), at(5), at(6)};
}

void WorldMemory::note(const World& world, std::string_view area, bool leaving) {
    const auto found = m_watched.find(std::string(area));
    if (m_state == nullptr || found == m_watched.end()) {
        return;
    }
    const Registry& registry = world.registry();
    std::erase_if(found->second, [&](const Watched& watched) {
        // One the player carries is no longer in its area, and mustn't be there twice.
        if (!registry.valid(watched.entity) || !registry.all_of<InArea>(watched.entity)) {
            m_state->set(joined(watched.key, k_gone), true);
            m_state->erase(joined(watched.key, k_place));
            return true;
        }
        const Remembered* const remembered = registry.try_get<Remembered>(watched.entity);
        if (remembered != nullptr && remembered->place) {
            m_state->set(joined(watched.key, k_place),
                         place_of(registry.get<Transform>(watched.entity)));
        }
        return false;
    });
    if (leaving) {
        m_watched.erase(found);
    }
}

void WorldMemory::forget_loading(std::string_view area) {
    m_watched.erase(std::string(area));
}

} // namespace dream::runtime
