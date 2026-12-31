#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/behavior/behavior.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <set>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_behavior_tree(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::behavior;

std::unique_ptr<Behaviors> create() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_behavior_tree(registry).has_value());
    const std::vector<std::string> preference{"tree"};
    return std::move(registry.create<Behaviors>(preference, core::Config{}).value().instance);
}

// Notes what it is told: "+name" as it begins and "-name" as it is stopped.
struct Player final : Actor {
    std::map<std::string, Status, std::less<>> answers;
    std::vector<std::string> notes;
    std::vector<std::string> acted;

    Status act(const Action& action, bool begins, float) override {
        if (begins) {
            notes.push_back("+" + action.name);
        }
        acted.push_back(action.name);
        const auto found = answers.find(action.name);
        return found != answers.end() ? found->second : Status::Running;
    }
    void stop(const Action& action) override {
        notes.push_back("-" + action.name);
    }
};

struct Guard {
    std::unique_ptr<Behaviors> behaviors = create();
    PlanHandle plan;
    MindHandle mind;
    Player player;

    explicit Guard(std::string_view text, std::uint32_t seed = 1) {
        const auto made = behaviors->create_plan(text);
        INFO((made.has_value() ? std::string() : made.error().message));
        REQUIRE(made.has_value());
        plan = made.value();
        mind = behaviors->create_mind(plan, seed).value();
    }
    void go(int times = 1, float seconds = 0.1f) {
        for (int i = 0; i < times; ++i) {
            player.acted.clear();
            behaviors->update(mind, seconds, player);
        }
    }
    std::vector<std::string> notes() {
        return std::exchange(player.notes, {});
    }
};

using Notes = std::vector<std::string>;

constexpr std::string_view k_guard = R"(
[values]
sees = false
distance = 100.0

[tree]
start = "guard"

[nodes.guard]
first = ["attack", "chase", "rounds"]

[nodes.attack]
when = ["sees", "distance < 1.5"]
do = "swing"
keep = true
cooldown = 1.0

[nodes.chase]
when = "sees"
do = "go_to"
to = "noticed"
speed = 2.5

[nodes.rounds]
steps = ["next", "rest"]
repeat = true

[nodes.next]
do = "walk"

[nodes.rest]
do = "wait"
seconds = 2
)";

std::string mistake(std::string_view text) {
    const auto made = create()->create_plan(text);
    return made.has_value() ? "none" : made.error().message;
}

} // namespace

TEST_CASE("The first that can be done is done, and more important ones interrupt") {
    Guard guard(k_guard);
    guard.go();
    CHECK(guard.notes() == Notes{"+walk"});
    CHECK(guard.behaviors->describe(guard.mind) == "guard > rounds > next");
    guard.player.answers["walk"] = Status::Done;
    guard.go();
    CHECK(guard.notes() == Notes{"+wait"});

    REQUIRE(guard.behaviors->set(guard.mind, "sees", 1.0f));
    guard.go();
    CHECK(guard.notes() == Notes{"-wait", "+go_to"});
    guard.go();
    CHECK(guard.notes().empty());

    // An attack goes on once begun, though its conditions no longer hold.
    guard.behaviors->set(guard.mind, "distance", 1.0f);
    guard.go();
    CHECK(guard.notes() == Notes{"-go_to", "+swing"});
    guard.behaviors->set(guard.mind, "distance", 5.0f);
    guard.go(3);
    CHECK(guard.notes().empty());
    guard.player.answers["swing"] = Status::Done;
    guard.go();
    guard.behaviors->set(guard.mind, "distance", 1.0f);
    guard.go();
    // It rests before the next one.
    CHECK(guard.notes() == Notes{"+go_to"});
    guard.go(11);
    CHECK(guard.notes().front() == "-go_to");

    // Out of sight, the chase ends by itself.
    guard.behaviors->set(guard.mind, "sees", 0.0f);
    guard.go(2);
    CHECK(guard.behaviors->describe(guard.mind).starts_with("guard > rounds"));
    CHECK_FALSE(guard.behaviors->set(guard.mind, "seen", 1.0f));
}

TEST_CASE("An action's settings reach the game") {
    Guard guard(k_guard);
    const auto actions = guard.behaviors->actions(guard.plan);
    REQUIRE(actions.size() == 4);
    CHECK(actions[1].name == "go_to");
    CHECK(actions[1].text("to") == "noticed");
    CHECK(actions[1].number("speed", 0.0f) == 2.5f);
    CHECK(actions[1].number("reach", 0.7f) == 0.7f);
    CHECK(actions[3].number("seconds", 0.0f) == 2.0f);
    CHECK(actions[1].setting("when") == nullptr);
    CHECK(actions[3].flag("seconds", true));
}

TEST_CASE("What interrupts and then can't be done isn't tried again at once") {
    Guard guard(k_guard);
    guard.go();
    guard.player.answers["go_to"] = Status::Failed;
    guard.behaviors->set(guard.mind, "sees", 1.0f);
    guard.go();
    CHECK(guard.notes() == Notes{"+walk", "-walk", "+go_to", "+walk"});
    guard.go(3);
    CHECK(guard.notes().empty());
    guard.go(3);
    CHECK(guard.notes() == Notes{"-walk", "+go_to", "+walk"});
}

TEST_CASE("Steps end at one that fails, unless it doesn't count") {
    const auto plan = [](const char* extra) {
        return std::string(R"(
[tree]
start = "all"
[nodes.all]
steps = ["one", "two"]
[nodes.two]
do = "two"
[nodes.one]
do = "one"
)") + extra;
    };
    Guard strict(plan(""));
    strict.player.answers["one"] = Status::Failed;
    strict.go();
    CHECK(strict.notes() == Notes{"+one"});
    Guard loose(plan("result = \"done\""));
    loose.player.answers["one"] = Status::Failed;
    loose.go();
    CHECK(loose.notes() == Notes{"+one", "+two"});
}

TEST_CASE("Time limits, repeats and doing things together") {
    Guard guard(R"(
[tree]
start = "all"
[nodes.all]
steps = ["search", "leave"]
[nodes.search]
together = ["look", "mutter"]
at_most = 0.5
result = "done"
[nodes.look]
do = "look"
[nodes.mutter]
do = "mutter"
repeat = 2
[nodes.leave]
do = "leave"
)");
    guard.player.answers["mutter"] = Status::Done;
    guard.go();
    CHECK(guard.player.acted == Notes{"look", "mutter"});
    guard.go();
    CHECK(guard.player.acted == Notes{"look", "mutter"});
    guard.go();
    CHECK(guard.player.acted == Notes{"look"});
    guard.notes();
    guard.go(3);
    CHECK(guard.notes() == Notes{"-look", "+leave"});

    // The first of those together ends the others.
    Guard other(R"(
[tree]
start = "both"
[nodes.both]
together = ["a", "b"]
[nodes.a]
do = "a"
[nodes.b]
do = "b"
)");
    other.go();
    other.player.answers["a"] = Status::Done;
    other.go();
    CHECK(other.notes() == Notes{"+a", "+b", "-b"});
}

TEST_CASE("Chance picks among those that can be done, differently for each seed") {
    constexpr std::string_view plan = R"(
[values]
far = false
[tree]
start = "any"
[nodes.any]
random = ["a", "b", "c"]
[nodes.a]
do = "a"
[nodes.b]
do = "b"
[nodes.c]
when = "far"
do = "c"
)";
    std::set<std::string> picked;
    for (std::uint32_t seed = 0; seed < 20; ++seed) {
        Guard guard(plan, seed);
        guard.go(2);
        REQUIRE(guard.player.acted.size() == 1);
        picked.insert(guard.player.acted.front());
        Guard same(plan, seed);
        same.go(2);
        CHECK(same.player.acted == guard.player.acted);
    }
    CHECK(picked == std::set<std::string>{"a", "b"});
}

TEST_CASE("Starting over cuts short what goes on") {
    Guard guard(k_guard);
    guard.go();
    guard.behaviors->reset(guard.mind, guard.player);
    CHECK(guard.notes() == Notes{"+walk", "-walk"});
    CHECK(guard.behaviors->describe(guard.mind).empty());
    guard.go();
    CHECK(guard.notes() == Notes{"+walk"});
    guard.behaviors->destroy_mind(guard.mind);
    guard.go();
    CHECK(guard.notes().empty());
}

TEST_CASE("Mistakes in a file say where they are") {
    const auto with = [](const char* rest) {
        return std::string("[values]\nsees = false\nfar = 1.0\n[tree]\nstart = \"a\"\n") + rest;
    };
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"")) == "none");
    CHECK(mistake("[nodes.a]\ndo = \"x\"").find("start") != std::string::npos);
    CHECK(mistake("speed = 2\n" + with("[nodes.a]\ndo = \"x\"")).find("'speed'") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.b]\ndo = \"x\"")).find("nodes.a") != std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\n[nodes.b]\ndo = \"x\"")).find("nodes.b") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\nsteps = [\"b\"]\n[nodes.b]\nfirst = [\"a\"]")).find("back") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\nsteps = [\"b\"]\nspeed = 2\n[nodes.b]\ndo = \"x\""))
              .find("nodes.a.speed") != std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\nsteps = [\"b\"]")).find("one of") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\nwhen = \"hears\"")).find("hears") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\nwhen = \"far\"")).find("compare") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\nwhen = \"sees > 1\"")).find("compared") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\nwhen = \"far > near\"")).find("near") !=
          std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\nrepeat = 0")).find("repeat") != std::string::npos);
    CHECK(mistake(with("[nodes.a]\ndo = \"x\"\ncooldown = -1")).find("cooldown") !=
          std::string::npos);
}
