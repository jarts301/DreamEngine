#pragma once

#include "dream/behavior/behavior.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/world.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
class Navigation;
class Perception;

// A behavior file's text, which the project's behavior module reads.
struct BehaviorAsset {
    std::string text;
};

// Has an entity decide for itself what it does, such as an enemy (ADR 0179). In scene files:
//
//     [entities.guard.behavior]
//     plan = "assets:/behaviors/guard.behavior.toml"
//     patrol = ["post_a", "post_b"]     # Optional: entities whose places it goes to in turn.
//     enabled = true
//
//     registry.get<Behavior>(guard).set("hurt", 1.0f);
struct Behavior {
    AssetRef<BehaviorAsset> plan;
    std::vector<Entity> patrol;
    // Once off, what it is doing is cut short, and it begins again when it is back on.
    bool enabled = true;

    // Numbers, and flags as 0 or 1, by name, kept until set again.
    std::map<std::string, float, std::less<>> values;
    void set(std::string_view name, float value) {
        if (const auto found = values.find(name); found != values.end()) {
            found->second = value;
        } else {
            values.emplace(std::string(name), value);
        }
    }

    // Set by Behaviors::update: what it is doing, by the plan's own names.
    std::string doing;
};

// What a plan has an entity do, for the game's own actions.
struct BehaviorAction {
    World& world;
    Entity entity = k_no_entity;
    const behavior::Action& action;
    // The first time it is called for this action, and the time after it was cut short, whose
    // answer doesn't count.
    bool begins = false;
    bool stops = false;
    // Since the last call, and since the action began.
    float seconds = 0.0f;
    float elapsed = 0.0f;
};

// Runs the Behaviors of a world with the project's behavior module. Typical use:
//
//     on_start:   behaviors.initialize(app, &navigation, &perception);   // before loading scenes
//                 behaviors.on("attack", [this](const BehaviorAction& now) { return attack(now);
//                 });
//     on_update:  perception.update(*world, seconds);
//                 behaviors.update(*world, seconds);
//                 navigation.update(*world, seconds);
//
// It sets these for each plan that has them in its [values]:
//
//     sees, hears     whether it does, whomever it knows best
//     noticed         whether it has noticed someone, whom it may no longer see
//     suspects        whether it knows of something without having noticed anyone
//     distance        how far away that is, or was when it last knew, in meters; 1000 for nothing
//     unseen          how long ago it last saw or heard them, in seconds; 1000 for nothing
//     patrols         whether it has a patrol
//
// and carries out these actions, whose settings are all optional but `to`:
//
//     go_to     to = "noticed", where the one it knows best is or was last; "near_noticed", a place
//               around that, up to `radius` (4) away; "patrol", its next place there; "home", where
//               it was at first; "around_home", up to `radius` away from it; or an entity's name.
//               speed and reach, as Navigator has them.
//     turn_to   to, as go_to's, or by = degrees. speed = 180, in degrees per second.
//     wait      seconds = 1, and up to `more` = 0 longer, by chance.
//     forget    whomever it knows of.
class Behaviors {
public:
    using Act = std::function<behavior::Status(const BehaviorAction&)>;

    Behaviors();
    ~Behaviors();
    Behaviors(const Behaviors&) = delete;
    Behaviors& operator=(const Behaviors&) = delete;

    // Creates the configured behavior module, and registers the scene component. Fails if the
    // project lists no module. The others may be null, for a game without them, and must outlive
    // this.
    [[nodiscard]] core::Result<void> initialize(App& app, Navigation* navigation = nullptr,
                                                Perception* perception = nullptr);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<behavior::Behaviors> module,
                                                Navigation* navigation = nullptr,
                                                Perception* perception = nullptr);

    // What an action does, in place of the one above with the same name if there is one. Call it
    // before the first update. It may destroy entities, but not the world.
    void on(std::string_view action, Act act);

    // Call once a frame, after Perception::update and before Navigation::update.
    void update(World& world, float seconds);

    // Has it begin again, such as when it is put somewhere else.
    void reset(World& world, Entity entity);

private:
    struct Live;
    class Runner;

    // Not valid for a file with a mistake, which it has logged.
    [[nodiscard]] behavior::PlanHandle plan_of(const BehaviorAsset& asset);
    void set_values(const World& world, Entity entity, Live& live);
    void drop_gone(const World& world);
    [[nodiscard]] std::optional<core::Vec3> place(World& world, Entity entity, Live& live,
                                                  const behavior::Action& action, bool begins);
    behavior::Status act(World& world, Entity entity, Live& live, const behavior::Action& action,
                         bool begins, float seconds);
    void stop(World& world, Entity entity, Live& live, const behavior::Action& action);
    behavior::Status go_to(World& world, Entity entity, Live& live, const behavior::Action& action,
                           bool begins);
    behavior::Status turn_to(World& world, Entity entity, Live& live,
                             const behavior::Action& action, bool begins, float seconds);

    std::unique_ptr<behavior::Behaviors> m_module;
    Navigation* m_navigation = nullptr;
    Perception* m_perception = nullptr;
    std::map<std::string, Act, std::less<>> m_acts;
    // By the file's text, so that a file read again gets a plan of its own.
    std::map<std::string, behavior::PlanHandle, std::less<>> m_plans;
    std::uint64_t m_world = 0;
    std::unordered_map<Entity, std::unique_ptr<Live>> m_live;
    // Counts up, for each to be given to chance differently, and the same in every run.
    std::uint32_t m_seed = 0;
};

} // namespace dream::runtime
