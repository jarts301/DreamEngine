#include "dream/runtime/behaviors.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/navigation.h"
#include "dream/runtime/perception.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

using behavior::Status;
using core::Vec3;

constexpr float k_far_away = 1000.0f;
constexpr std::array<std::string_view, 4> k_own_acts{"go_to", "turn_to", "wait", "forget"};

core::Result<BehaviorAsset> load_behavior(AssetLoadContext& context) {
    const auto file = context.files.read(context.path);
    if (!file.has_value()) {
        return file.error();
    }
    const auto* const text = reinterpret_cast<const char*>(file.value().data());
    return BehaviorAsset{std::string(text, file.value().size())};
}

core::Result<void> read_behavior(ComponentContext& context) {
    if (auto known = context.data.check_keys({"plan", "patrol", "enabled"}); !known.has_value()) {
        return known;
    }
    const core::Result<std::string> path = context.data.text("plan");
    if (!path.has_value()) {
        return path.error();
    }
    auto plan = context.assets.load<BehaviorAsset>(path.value());
    if (!plan.has_value()) {
        return plan.error();
    }
    Behavior made{.plan = std::move(plan).value()};
    SettingReader read(context.data);
    read.flag("enabled", made.enabled);
    if (context.data.has("patrol")) {
        std::vector<std::string> names;
        read.take([&] { return context.data.strings("patrol"); }, names);
        for (const std::string& name : names) {
            const Entity place = context.find(name);
            if (place == k_no_entity) {
                read.fail(std::format("no entity named '{}'", name));
                break;
            }
            made.patrol.push_back(place);
        }
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Behavior>(context.entity, std::move(made));
    return {};
}

float across(Vec3 from, Vec3 to) {
    return std::hypot(to.x - from.x, to.z - from.z);
}

// Turns `rotation`, around Y, toward where +yaw is to the left, by at most `most`. Whether it got
// there.
bool turn_toward(core::Quat& rotation, float yaw, float most) {
    const core::Quat aim = core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
    const float angle = 2.0f * std::acos(std::min(std::abs(core::dot(rotation, aim)), 1.0f));
    rotation = angle <= most ? aim : core::slerp(rotation, aim, most / angle);
    return angle <= most + 1e-3f;
}

float yaw_of(core::Quat rotation) {
    const Vec3 forward = core::rotate(rotation, {0.0f, 0.0f, -1.0f});
    return std::atan2(-forward.x, -forward.z);
}

} // namespace

struct Behaviors::Live {
    const BehaviorAsset* asset = nullptr;
    std::uint64_t version = 0;
    behavior::PlanHandle plan;
    behavior::MindHandle mind;
    Vec3 home;
    std::size_t next_on_patrol = 0;
    std::uint32_t seed = 0;
    // How many things it has left to chance.
    std::uint32_t chances = 0;
    bool warned = false;

    // By the action's id.
    struct Doing {
        float elapsed = 0.0f;
        // What it chose as it began: a place, how long, or which way.
        std::optional<Vec3> place;
        float amount = 0.0f;
    };
    std::vector<Doing> doing;

    std::uint32_t chance() {
        std::uint32_t mixed = seed * 2654435761u + ++chances * 40503u;
        mixed ^= mixed >> 15;
        return mixed * 2246822519u;
    }
};

// Has the module's decisions carried out for one entity.
class Behaviors::Runner final : public behavior::Actor {
public:
    Runner(Behaviors& behaviors, World& world, Entity entity, Live& live)
        : m_behaviors(behaviors), m_world(world), m_entity(entity), m_live(live) {}

    [[nodiscard]] Status act(const behavior::Action& action, bool begins, float seconds) override {
        // An action before this one may have destroyed it.
        return m_world.registry().valid(m_entity)
                   ? m_behaviors.act(m_world, m_entity, m_live, action, begins, seconds)
                   : Status::Failed;
    }
    void stop(const behavior::Action& action) override {
        if (m_world.registry().valid(m_entity)) {
            m_behaviors.stop(m_world, m_entity, m_live, action);
        }
    }

private:
    Behaviors& m_behaviors;
    World& m_world;
    Entity m_entity;
    Live& m_live;
};

Behaviors::Behaviors() = default;

Behaviors::~Behaviors() {
    if (m_module == nullptr) {
        return;
    }
    for (const auto& [entity, live] : m_live) {
        m_module->destroy_mind(live->mind);
    }
    for (const auto& [text, plan] : m_plans) {
        m_module->destroy_plan(plan);
    }
}

core::Result<void> Behaviors::initialize(App& app, Navigation* navigation, Perception* perception) {
    core::Result<std::unique_ptr<behavior::Behaviors>> module =
        app.create_module<behavior::Behaviors>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value(), navigation, perception);
}

core::Result<void> Behaviors::initialize(App& app, std::unique_ptr<behavior::Behaviors> module,
                                         Navigation* navigation, Perception* perception) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Behaviors needs a behavior module"};
    }
    m_live.clear();
    m_plans.clear();
    m_module = std::move(module);
    m_navigation = navigation;
    m_perception = perception;
    app.assets().register_loader<BehaviorAsset>(&load_behavior);
    using core::FieldInfo;
    using core::FieldKind;
    app.scenes().register_component("behavior", &read_behavior,
                                    {FieldInfo{.name = "plan",
                                               .kind = FieldKind::Asset,
                                               .fallback = core::ConfigValue{std::string()},
                                               .help = "The file that says what it does"},
                                     FieldInfo{.name = "enabled",
                                               .kind = FieldKind::Flag,
                                               .fallback = core::ConfigValue{true}}});
    return {};
}

void Behaviors::on(std::string_view action, Act act) {
    m_acts.insert_or_assign(std::string(action), std::move(act));
}

behavior::PlanHandle Behaviors::plan_of(const BehaviorAsset& asset) {
    if (const auto found = m_plans.find(asset.text); found != m_plans.end()) {
        return found->second;
    }
    const core::Result<behavior::PlanHandle> made = m_module->create_plan(asset.text);
    if (!made.has_value()) {
        // Kept without a plan, so it is logged once.
        DREAM_LOG_ERROR("A behavior can't be used: {}", made.error().message);
        m_plans.emplace(asset.text, behavior::PlanHandle{});
        return {};
    }
    for (const behavior::Action& action : m_module->actions(made.value())) {
        if (!m_acts.contains(action.name) &&
            std::ranges::find(k_own_acts, action.name) == k_own_acts.end()) {
            DREAM_LOG_ERROR("A behavior asks for '{}', which nothing does: give it to "
                            "Behaviors::on. Until then it fails",
                            action.name);
        }
    }
    m_plans.emplace(asset.text, made.value());
    return made.value();
}

void Behaviors::drop_gone(const World& world) {
    const Registry& registry = world.registry();
    const bool another = std::exchange(m_world, world.id()) != world.id();
    std::erase_if(m_live, [&](const auto& entry) {
        const auto& [entity, live] = entry;
        if (!another && registry.valid(entity) && registry.all_of<Behavior, Transform>(entity)) {
            return false;
        }
        m_module->destroy_mind(live->mind);
        return true;
    });
}

void Behaviors::set_values(const World& world, Entity entity, Live& live) {
    const Registry& registry = world.registry();
    const std::optional<Awareness> known =
        m_perception != nullptr ? m_perception->surest(entity) : std::nullopt;
    const auto set = [&](std::string_view name, float value) {
        (void)m_module->set(live.mind, name, value);
    };
    const auto flag = [](bool on) { return on ? 1.0f : 0.0f; };
    set("sees", flag(known.has_value() && known->sees));
    set("hears", flag(known.has_value() && known->hears));
    set("noticed", flag(known.has_value() && known->noticed));
    set("suspects", flag(known.has_value() && !known->noticed));
    set("unseen", known.has_value() ? known->seconds : k_far_away);
    float distance = k_far_away;
    if (known.has_value()) {
        // To the one it sees, rather than to the place on them that it sees.
        const Transform* const other = known->sees && registry.valid(known->entity)
                                           ? registry.try_get<Transform>(known->entity)
                                           : nullptr;
        const Vec3 at = other != nullptr && !registry.all_of<Parent>(known->entity)
                            ? other->position
                            : known->position;
        distance = across(registry.get<Transform>(entity).position, at);
    }
    set("distance", distance);
    const Behavior& behavior = registry.get<Behavior>(entity);
    set("patrols", flag(!behavior.patrol.empty()));
    for (const auto& [name, value] : behavior.values) {
        if (!m_module->set(live.mind, name, value) && !std::exchange(live.warned, true)) {
            DREAM_LOG_WARNING("Entity {}'s behavior has no '{}' in its [values] to set",
                              entt::to_integral(entity), name);
        }
    }
}

void Behaviors::update(World& world, float seconds) {
    if (m_module == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Behaviors");
    drop_gone(world);
    Registry& registry = world.registry();
    // Copied first, as what they do may destroy entities, or make new ones.
    std::vector<Entity> entities;
    for (const auto [entity, behavior, transform] :
         registry.view<const Behavior, const Transform>().each()) {
        entities.push_back(entity);
    }
    for (const Entity entity : entities) {
        if (!registry.valid(entity) || !registry.all_of<Behavior, Transform>(entity)) {
            continue;
        }
        const Behavior& behavior = registry.get<Behavior>(entity);
        std::unique_ptr<Live>& slot = m_live[entity];
        if (slot == nullptr) {
            slot = std::make_unique<Live>();
            slot->home = registry.get<Transform>(entity).position;
            slot->seed = ++m_seed;
        }
        Live& live = *slot;
        Runner runner(*this, world, entity, live);
        if (live.asset != behavior.plan.get() || live.version != behavior.plan.version()) {
            m_module->reset(live.mind, runner);
            m_module->destroy_mind(live.mind);
            live.mind = {};
            live.asset = behavior.plan.get();
            live.version = behavior.plan.version();
            live.plan = live.asset != nullptr ? plan_of(*live.asset) : behavior::PlanHandle{};
            if (live.plan.is_valid()) {
                live.mind =
                    m_module->create_mind(live.plan, live.seed).value_or(behavior::MindHandle{});
                live.doing.assign(m_module->actions(live.plan).size(), {});
            }
        }
        if (!live.mind.is_valid()) {
            continue;
        }
        if (behavior.enabled) {
            set_values(world, entity, live);
            m_module->update(live.mind, seconds, runner);
        } else {
            m_module->reset(live.mind, runner);
        }
        if (registry.valid(entity)) {
            if (Behavior* const now = registry.try_get<Behavior>(entity)) {
                now->doing = m_module->describe(live.mind);
            }
        }
    }
}

void Behaviors::reset(World& world, Entity entity) {
    const auto found = m_live.find(entity);
    if (m_module == nullptr || world.id() != m_world || found == m_live.end()) {
        return;
    }
    Runner runner(*this, world, entity, *found->second);
    m_module->reset(found->second->mind, runner);
}

std::optional<Vec3> Behaviors::place(World& world, Entity entity, Live& live,
                                     const behavior::Action& action, bool begins) {
    const Registry& registry = world.registry();
    const std::string_view to = action.text("to");
    const auto of = [&](Entity other) -> std::optional<Vec3> {
        const Transform* const at =
            registry.valid(other) ? registry.try_get<Transform>(other) : nullptr;
        if (at == nullptr) {
            return std::nullopt;
        }
        // One inside another is where the last World::update_transforms had it.
        return registry.all_of<Parent>(other)
                   ? core::transform_point(registry.get<WorldTransform>(other).matrix, {})
                   : at->position;
    };
    const auto noticed = [&]() -> std::optional<Vec3> {
        const auto known = m_perception != nullptr ? m_perception->surest(entity) : std::nullopt;
        if (!known.has_value()) {
            return std::nullopt;
        }
        return known->sees && known->entity != k_no_entity ? of(known->entity)
                                                           : std::optional<Vec3>(known->position);
    };
    if (to == "noticed") {
        return noticed();
    }
    if (to == "patrol") {
        const Behavior& behavior = registry.get<Behavior>(entity);
        return behavior.patrol.empty()
                   ? std::nullopt
                   : of(behavior.patrol[live.next_on_patrol % behavior.patrol.size()]);
    }
    if (to == "home") {
        return live.home;
    }
    // These two and a name are looked up once, as the action begins.
    std::optional<Vec3>& chosen = live.doing[action.id].place;
    if (!begins) {
        return chosen;
    }
    chosen.reset();
    if (to == "near_noticed" || to == "around_home") {
        const std::optional<Vec3> middle = to == "around_home" ? live.home : noticed();
        const Navigator* const navigator = registry.try_get<Navigator>(entity);
        if (middle.has_value() && navigator != nullptr && m_navigation != nullptr &&
            m_navigation->module() != nullptr) {
            chosen = m_navigation->module()->random_place(
                navigator->kind, *middle, action.number("radius", 4.0f), live.chance());
        }
    } else if (const Entity other = world.find(to); other != k_no_entity) {
        chosen = of(other);
    } else {
        DREAM_LOG_WARNING("A behavior has '{}' go to '{}', which isn't there", action.name, to);
    }
    return chosen;
}

Status Behaviors::go_to(World& world, Entity entity, Live& live, const behavior::Action& action,
                        bool begins) {
    Navigator* const navigator = world.registry().try_get<Navigator>(entity);
    if (navigator == nullptr) {
        if (begins) {
            DREAM_LOG_WARNING("Entity {} has no navigator, so its behavior can't have it go "
                              "anywhere",
                              entt::to_integral(entity));
        }
        return Status::Failed;
    }
    const std::optional<Vec3> to = place(world, entity, live, action, begins);
    if (!to.has_value()) {
        navigator->stop();
        return Status::Failed;
    }
    navigator->speed = action.number("speed", navigator->speed);
    navigator->reach = action.number("reach", 0.3f);
    if (begins) {
        // What an action before this one came to doesn't count.
        navigator->stop();
        navigator->progress.has_plan = false;
    }
    navigator->go_to(*to);
    if (begins || navigator->state == Navigator::State::Walking) {
        return Status::Running;
    }
    const bool arrived = navigator->state == Navigator::State::Arrived;
    if (action.text("to") == "patrol") {
        // On to the next, even when this one can't be reached.
        ++live.next_on_patrol;
    }
    navigator->stop();
    return arrived ? Status::Done : Status::Failed;
}

Status Behaviors::turn_to(World& world, Entity entity, Live& live, const behavior::Action& action,
                          bool begins, float seconds) {
    Transform& transform = world.registry().get<Transform>(entity);
    float& yaw = live.doing[action.id].amount;
    if (action.setting("by") != nullptr) {
        if (begins) {
            yaw = yaw_of(transform.rotation) + core::radians(action.number("by", 0.0f));
        }
    } else {
        const std::optional<Vec3> to = place(world, entity, live, action, begins);
        if (!to.has_value()) {
            return Status::Failed;
        }
        const Vec3 way = *to - transform.position;
        if (std::hypot(way.x, way.z) < 1e-3f) {
            return Status::Done;
        }
        yaw = std::atan2(-way.x, -way.z);
    }
    const float speed = core::radians(std::max(action.number("speed", 180.0f), 1.0f));
    return turn_toward(transform.rotation, yaw, speed * seconds) ? Status::Done : Status::Running;
}

Status Behaviors::act(World& world, Entity entity, Live& live, const behavior::Action& action,
                      bool begins, float seconds) {
    if (action.id >= live.doing.size()) {
        return Status::Failed;
    }
    Live::Doing& doing = live.doing[action.id];
    doing.elapsed = begins ? 0.0f : doing.elapsed + seconds;
    if (const auto found = m_acts.find(action.name); found != m_acts.end()) {
        return found->second(BehaviorAction{.world = world,
                                            .entity = entity,
                                            .action = action,
                                            .begins = begins,
                                            .seconds = seconds,
                                            .elapsed = doing.elapsed});
    }
    if (action.name == "go_to") {
        return go_to(world, entity, live, action, begins);
    }
    if (action.name == "turn_to") {
        return turn_to(world, entity, live, action, begins, seconds);
    }
    if (action.name == "wait") {
        if (begins) {
            const float part = static_cast<float>(live.chance() >> 16) / 65535.0f;
            doing.amount = action.number("seconds", 1.0f) + action.number("more", 0.0f) * part;
        }
        return doing.elapsed >= doing.amount ? Status::Done : Status::Running;
    }
    if (action.name == "forget") {
        if (m_perception != nullptr) {
            m_perception->forget(entity);
        }
        return Status::Done;
    }
    return Status::Failed;
}

void Behaviors::stop(World& world, Entity entity, Live& live, const behavior::Action& action) {
    if (const auto found = m_acts.find(action.name); found != m_acts.end()) {
        (void)found->second(BehaviorAction{
            .world = world,
            .entity = entity,
            .action = action,
            .stops = true,
            .elapsed = action.id < live.doing.size() ? live.doing[action.id].elapsed : 0.0f});
    } else if (action.name == "go_to") {
        if (Navigator* const navigator = world.registry().try_get<Navigator>(entity)) {
            navigator->stop();
        }
    }
}

} // namespace dream::runtime
