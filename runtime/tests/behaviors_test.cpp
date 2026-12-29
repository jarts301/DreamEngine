#include "dream/runtime/behaviors.h"

#include "dream/runtime/app.h"
#include "dream/runtime/navigation.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <format>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;

namespace {

// Its plans are one action, which begins again once it is done: the action's name, and settings
// after it as "key=value".
class OneAction final : public behavior::Behaviors {
public:
    core::Result<behavior::PlanHandle> create_plan(std::string_view text) override {
        if (text.starts_with("bad")) {
            return core::Error{core::ErrorCode::InvalidArgument, "it is bad"};
        }
        behavior::Action action;
        std::istringstream words{std::string(text)};
        std::string word;
        words >> action.name;
        while (words >> word) {
            const std::size_t equals = word.find('=');
            const std::string value = word.substr(equals + 1);
            const bool number = value.find_first_not_of("-.0123456789") == std::string::npos;
            action.settings.emplace_back(word.substr(0, equals),
                                         number ? core::ConfigValue{std::stod(value)}
                                                : core::ConfigValue{value});
        }
        plans[++last] = {action};
        return behavior::PlanHandle{.index = last, .generation = 1};
    }
    std::span<const behavior::Action> actions(behavior::PlanHandle plan) const override {
        return plans.at(plan.index);
    }
    void destroy_plan(behavior::PlanHandle plan) override {
        plans.erase(plan.index);
    }
    core::Result<behavior::MindHandle> create_mind(behavior::PlanHandle plan,
                                                   std::uint32_t) override {
        minds[++last] = {plan.index, false, {}};
        return behavior::MindHandle{.index = last, .generation = 1};
    }
    void destroy_mind(behavior::MindHandle mind) override {
        minds.erase(mind.index);
    }
    bool set(behavior::MindHandle mind, std::string_view name, float value) override {
        minds.at(mind.index).values[std::string(name)] = value;
        return name != "unknown";
    }
    void update(behavior::MindHandle mind, float seconds, behavior::Actor& actor) override {
        Mind& one = minds.at(mind.index);
        const behavior::Action action = plans.at(one.plan).front();
        const behavior::Status status = actor.act(action, !one.runs, seconds);
        one.runs = status == behavior::Status::Running;
        ends.push_back(status);
    }
    void reset(behavior::MindHandle mind, behavior::Actor& actor) override {
        const auto found = minds.find(mind.index);
        if (found != minds.end() && std::exchange(found->second.runs, false)) {
            actor.stop(plans.at(found->second.plan).front());
        }
    }
    std::string describe(behavior::MindHandle mind) const override {
        return minds.at(mind.index).runs ? "busy" : "";
    }

    struct Mind {
        std::uint32_t plan = 0;
        bool runs = false;
        std::map<std::string, float> values;
    };
    std::map<std::uint32_t, std::vector<behavior::Action>> plans;
    std::map<std::uint32_t, Mind> minds;
    std::vector<behavior::Status> ends;
    std::uint32_t last = 0;
};

struct Fixture {
    FakeState platform;
    core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    OneAction* module = nullptr;
    Behaviors behaviors;
    World world;

    Fixture() {
        auto made = std::make_unique<OneAction>();
        module = made.get();
        REQUIRE(behaviors.initialize(app, std::move(made)).has_value());
    }
    Entity add(const std::string& plan, Vec3 at = {}) {
        const Entity entity = world.create_entity();
        world.registry().emplace_or_replace<Transform>(entity, Transform{.position = at});
        world.registry().emplace<Navigator>(entity);
        world.registry().emplace<Behavior>(
            entity, Behavior{.plan = std::make_shared<const BehaviorAsset>(BehaviorAsset{plan})});
        return entity;
    }
    void go(int times = 1) {
        for (int i = 0; i < times; ++i) {
            behaviors.update(world, 0.1f);
        }
    }
    behavior::Status last() {
        return module->ends.back();
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture,
                  "A game's action is told when it begins, how long it is and when it stops") {
    std::vector<std::string> notes;
    behaviors.on("hit", [&](const BehaviorAction& now) {
        notes.push_back(std::format("{}{} {:.1f} {}", now.begins ? "begins " : "",
                                    now.stops ? "stops " : "", now.elapsed,
                                    now.action.number("power", 0.0f)));
        return behavior::Status::Running;
    });
    const Entity guard = add("hit power=3");
    go(3);
    CHECK(notes == std::vector<std::string>{"begins  0.0 3", " 0.1 3", " 0.2 3"});
    CHECK(world.registry().get<Behavior>(guard).doing == "busy");
    notes.clear();
    world.registry().get<Behavior>(guard).enabled = false;
    go(2);
    CHECK(notes == std::vector<std::string>{"stops  0.2 3"});
    CHECK(world.registry().get<Behavior>(guard).doing.empty());
    world.registry().get<Behavior>(guard).enabled = true;
    go();
    behaviors.reset(world, guard);
    CHECK(notes.size() == 3);
}

TEST_CASE_FIXTURE(Fixture, "Its values are the game's own and what it perceives") {
    const Entity guard = add("wait");
    world.registry().get<Behavior>(guard).set("hurt", 1.0f);
    world.registry().get<Behavior>(guard).set("hurt", 2.0f);
    world.registry().get<Behavior>(guard).patrol = {guard};
    go();
    const auto& values = module->minds.begin()->second.values;
    CHECK(values.at("hurt") == 2.0f);
    CHECK(values.at("patrols") == 1.0f);
    // There is no Perception, so it knows of nobody.
    CHECK(values.at("sees") == 0.0f);
    CHECK(values.at("noticed") == 0.0f);
    CHECK(values.at("distance") == 1000.0f);
}

TEST_CASE_FIXTURE(Fixture, "go_to follows the patrol, one place after the other") {
    const Entity a = world.create_entity();
    world.registry().emplace_or_replace<Transform>(a, Transform{.position = {1.0f, 0.0f, 0.0f}});
    const Entity b = world.create_entity();
    world.registry().emplace_or_replace<Transform>(b, Transform{.position = {2.0f, 0.0f, 0.0f}});
    const Entity guard = add("go_to to=patrol speed=2.5 reach=0.4");
    world.registry().get<Behavior>(guard).patrol = {a, b};
    Navigator& navigator = world.registry().get<Navigator>(guard);
    for (const float x : {1.0f, 2.0f, 1.0f}) {
        go();
        REQUIRE(navigator.goal.has_value());
        CHECK(navigator.goal->x == x);
        CHECK(navigator.speed == 2.5f);
        CHECK(navigator.reach == 0.4f);
        CHECK(last() == behavior::Status::Running);
        navigator.state = Navigator::State::Arrived;
        go();
        CHECK(last() == behavior::Status::Done);
        CHECK_FALSE(navigator.goal.has_value());
    }
    // On to the next one when it can't get there.
    go();
    navigator.state = Navigator::State::Blocked;
    go();
    CHECK(last() == behavior::Status::Failed);
    go();
    CHECK(navigator.goal->x == 1.0f);

    // A place that is gone is no place, and it doesn't walk on.
    world.destroy_entity(a);
    go();
    CHECK(last() == behavior::Status::Failed);
    CHECK_FALSE(navigator.goal.has_value());
}

TEST_CASE_FIXTURE(Fixture, "go_to goes home, and stops when it is cut short") {
    const Entity guard = add("go_to to=home", {5.0f, 0.0f, 0.0f});
    go();
    world.registry().get<Transform>(guard).position = {};
    go();
    const Navigator& navigator = world.registry().get<Navigator>(guard);
    CHECK(navigator.goal->x == 5.0f);
    behaviors.reset(world, guard);
    CHECK_FALSE(navigator.goal.has_value());

    // Without a navigator, or to someone that nobody perceives, it fails.
    add("go_to to=noticed");
    go();
    CHECK(std::ranges::count(module->ends, behavior::Status::Failed) == 1);
    world.registry().remove<Navigator>(guard);
    module->ends.clear();
    go();
    CHECK(std::ranges::count(module->ends, behavior::Status::Failed) == 2);
}

TEST_CASE_FIXTURE(Fixture, "turn_to turns by an angle, and wait waits") {
    const Entity guard = add("turn_to by=90 speed=90");
    const auto forward = [&] {
        return core::rotate(world.registry().get<Transform>(guard).rotation,
                            Vec3{0.0f, 0.0f, -1.0f});
    };
    go(5);
    CHECK(last() == behavior::Status::Running);
    CHECK(forward().x == doctest::Approx(-0.707f).epsilon(0.01));
    go(6);
    CHECK(std::ranges::count(module->ends, behavior::Status::Done) == 1);

    world.destroy_entity(guard);
    module->ends.clear();
    add("wait seconds=0.45");
    go(5);
    CHECK(last() == behavior::Status::Running);
    go();
    CHECK(last() == behavior::Status::Done);
}

TEST_CASE_FIXTURE(Fixture, "An action may destroy its own entity and others") {
    std::vector<Entity> guards;
    behaviors.on("burst", [&](const BehaviorAction& now) {
        for (const Entity guard : guards) {
            now.world.destroy_entity(guard);
        }
        return behavior::Status::Running;
    });
    guards = {add("burst"), add("burst"), add("burst")};
    go(2);
    CHECK(module->ends.size() == 1);
    CHECK(module->minds.empty());

    // Another world's entities have the same numbers, and minds of their own.
    add("wait seconds=100");
    go();
    World other;
    behaviors.update(other, 0.1f);
    CHECK(module->minds.empty());
}

TEST_CASE_FIXTURE(Fixture, "A plan with a mistake leaves its entity doing nothing") {
    add("bad");
    go(3);
    CHECK(module->ends.empty());
    // One that nobody carries out fails, rather than waiting forever.
    add("dance");
    go();
    CHECK(last() == behavior::Status::Failed);
}

TEST_CASE_FIXTURE(Fixture, "Behaviors says what is wrong in a scene") {
    for (const char* const wrong :
         {"enabled = true", "plan = \"assets:/none.behavior.toml\"", "plan = 3", "plann = \"x\""}) {
        CHECK_FALSE(app.scenes().parse(std::string("[entities.a.behavior]\n") + wrong).has_value());
    }
}
