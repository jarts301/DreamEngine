#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/animation_graph/animation_graph.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_animation_graph_graph(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::animation_graph;
using doctest::Approx;

const std::vector<GraphClip> k_clips{{"idle", 2.0f},  {"walk", 1.0f}, {"run", 0.5f},
                                     {"swing", 0.8f}, {"left", 1.0f}, {"right", 1.0f}};
enum Clip : std::uint32_t { Idle, Walk, Run, Swing, Left, Right };

std::unique_ptr<AnimationGraphs> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_animation_graph_graph(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"graph"};
    return std::move(registry.create<AnimationGraphs>(preference, config).value().instance);
}

struct Playing {
    std::unique_ptr<AnimationGraphs> graphs = make();
    InstanceHandle hero;
    GraphHandle graph;
    std::vector<Play> plays;

    explicit Playing(std::string_view text) {
        const auto made = graphs->create_graph(text, k_clips);
        REQUIRE_MESSAGE(made.has_value(), made.error().message);
        graph = made.value();
        hero = graphs->create_instance(graph).value();
    }
    void step(float seconds) {
        graphs->update(hero, seconds, plays);
    }
    float weight(std::uint32_t clip, std::uint32_t layer = 0) const {
        float total = 0.0f;
        for (const Play& play : plays) {
            total += play.clip == clip && play.layer == layer ? play.weight : 0.0f;
        }
        return total;
    }
    const Play& play(std::uint32_t clip) const {
        const auto found = std::ranges::find(plays, clip, &Play::clip);
        REQUIRE(found != plays.end());
        return *found;
    }
    std::string state(std::uint32_t layer = 0) const {
        return std::string(graphs->state(hero, layer)->name);
    }
};

constexpr std::string_view k_hero = R"(
[parameters]
speed = 0.0
armed = false
attack = "trigger"

[graph]
layers = ["body", "arms"]
remember = 0.2

[body]
start = "move"

[body.states.move]
blend = "speed"
clips = ["idle", "walk", "run"]
at = [0.0, 1.0, 3.0]

[arms]
start = "free"
joints = ["spine"]

[arms.states.free]
[arms.states.free.to.swing]
when = ["attack", "armed"]
fade = 0.1

[arms.states.swing]
clip = "swing"
loop = false
[arms.states.swing.to.free]
after = 1.0
fade = 0.2
)";

} // namespace

TEST_CASE("Graph blends clips by a number, in step with each other") {
    Playing hero(k_hero);
    hero.step(0.0f);
    CHECK(hero.weight(Idle) == Approx(1.0f));
    CHECK(hero.plays.size() == 1);

    REQUIRE(hero.graphs->set(hero.hero, "speed", 2.0f));
    hero.step(0.3f);
    CHECK(hero.weight(Walk) == Approx(0.5f));
    CHECK(hero.weight(Run) == Approx(0.5f));
    // Both are the same part of the way through, at the length between theirs.
    CHECK(hero.play(Walk).time == Approx(0.4f));
    CHECK(hero.play(Run).time == Approx(0.2f));
    CHECK(hero.play(Walk).step == Approx(0.4f));

    // Past the last clip, only that. Around the end, the step says how far it really went.
    hero.graphs->set(hero.hero, "speed", 9.0f);
    hero.step(0.4f);
    CHECK(hero.weight(Run) == Approx(1.0f));
    CHECK(hero.play(Run).from == Approx(0.2f));
    CHECK(hero.play(Run).step == Approx(0.4f));
    CHECK(hero.play(Run).time == Approx(0.1f));
    CHECK(hero.play(Run).leads);
}

TEST_CASE("Graph blends by two numbers") {
    Playing hero(R"(
[parameters]
right = 0.0
forward = 0.0
[graph]
layers = ["body"]
[body]
start = "move"
[body.states.move]
blend = ["right", "forward"]
clips = ["idle", "walk", "left", "right"]
at = [0.0, 0.0,  0.0, 1.0,  -1.0, 0.0,  1.0, 0.0]
)");
    const auto at = [&](float right, float forward) {
        hero.graphs->set(hero.hero, "right", right);
        hero.graphs->set(hero.hero, "forward", forward);
        hero.step(0.0f);
        float total = 0.0f;
        for (const Play& play : hero.plays) {
            total += play.weight;
        }
        CHECK(total == Approx(1.0f));
    };
    at(0.0f, 1.0f);
    CHECK(hero.weight(Walk) == Approx(1.0f));
    at(-0.5f, 0.0f);
    CHECK(hero.weight(Left) == Approx(0.5f));
    CHECK(hero.weight(Idle) == Approx(0.5f));
    at(0.7f, 0.7f);
    CHECK(hero.weight(Walk) == Approx(hero.weight(Right)));
    CHECK(hero.weight(Left) == Approx(0.0f));
    at(-40.0f, -3.0f);
    CHECK(hero.weight(Left) > 0.9f);
}

TEST_CASE("Graph changes state on a trigger, over the layer below, and back at the end") {
    Playing hero(k_hero);
    CHECK(hero.graphs->layers(hero.graph)[1].joints == std::vector<std::string>{"spine"});
    // Not armed, the attack is forgotten.
    REQUIRE(hero.graphs->trigger(hero.hero, "attack"));
    hero.step(0.25f);
    CHECK(hero.state(1) == "free");
    hero.graphs->set(hero.hero, "armed", 1.0f);
    hero.step(0.1f);
    CHECK(hero.state(1) == "free");

    hero.graphs->trigger(hero.hero, "attack");
    hero.step(0.05f);
    CHECK(hero.state(1) == "swing");
    CHECK(hero.graphs->state(hero.hero, 1)->changing);
    CHECK(hero.weight(Swing, 1) == Approx(0.5f));
    CHECK(hero.weight(Idle, 0) == Approx(1.0f));
    hero.step(0.05f);
    CHECK(hero.weight(Swing, 1) == Approx(1.0f));
    hero.step(0.8f);
    CHECK(hero.play(Swing).time == Approx(0.8f));
    CHECK(hero.graphs->state(hero.hero, 1)->progress == Approx(1.0f));

    // It fades out held at its end, where nothing passes any more.
    hero.step(0.1f);
    CHECK(hero.state(1) == "free");
    CHECK(hero.weight(Swing, 1) == Approx(0.5f));
    CHECK(hero.play(Swing).step == 0.0f);
    CHECK_FALSE(hero.play(Swing).leads);
    hero.step(0.1f);
    CHECK(hero.weight(Swing, 1) == Approx(0.0f));
}

TEST_CASE("Graph remembers an attack for a moment") {
    Playing hero(k_hero);
    hero.graphs->trigger(hero.hero, "attack");
    hero.step(0.1f);
    hero.graphs->set(hero.hero, "armed", 1.0f);
    hero.step(0.05f);
    CHECK(hero.state(1) == "swing");
}

TEST_CASE("Graph changes again before a change ends, without a jump") {
    Playing hero(R"(
[parameters]
to_walk = false
to_run = false
hurt = "trigger"
[graph]
layers = ["body"]
[body]
start = "idle"
[body.states.idle]
clip = "idle"
[body.states.idle.to.walk]
when = ["to_walk"]
fade = 1.0
[body.states.walk]
clip = "walk"
rate = 2.0
[body.states.walk.to.run]
when = ["to_run"]
fade = 1.0
[body.states.run]
clip = "run"
[body.states.swing]
clip = "swing"
loop = false
[body.any.swing]
when = ["hurt"]
fade = 0.0
)");
    hero.graphs->set(hero.hero, "to_walk", 1.0f);
    hero.step(0.5f);
    CHECK(hero.weight(Walk) == Approx(0.5f));
    CHECK(hero.play(Walk).step == Approx(1.0f));
    hero.graphs->set(hero.hero, "to_run", 1.0f);
    hero.step(0.0f);
    CHECK(hero.weight(Idle) == Approx(0.5f));
    CHECK(hero.weight(Walk) == Approx(0.5f));
    CHECK(hero.weight(Run) == Approx(0.0f));
    hero.step(0.5f);
    CHECK(hero.weight(Idle) == Approx(0.25f));
    CHECK(hero.weight(Walk) == Approx(0.25f));
    CHECK(hero.weight(Run) == Approx(0.5f));

    // From anywhere, and at once. Hurt again, it isn't started over.
    hero.graphs->trigger(hero.hero, "hurt");
    hero.step(0.1f);
    CHECK(hero.plays.size() == 1);
    CHECK(hero.weight(Swing) == Approx(1.0f));
    hero.graphs->trigger(hero.hero, "hurt");
    hero.step(0.1f);
    CHECK(hero.play(Swing).time == Approx(0.2f));
}

TEST_CASE("Graph tells wrong names from right ones") {
    Playing hero(k_hero);
    CHECK_FALSE(hero.graphs->set(hero.hero, "sped", 1.0f));
    CHECK_FALSE(hero.graphs->set(hero.hero, "attack", 1.0f));
    CHECK_FALSE(hero.graphs->trigger(hero.hero, "speed"));
    CHECK_FALSE(hero.graphs->state(hero.hero, 7).has_value());
    hero.graphs->destroy_instance(hero.hero);
    hero.step(0.1f);
    CHECK(hero.plays.empty());
}

TEST_CASE("Graph refuses files with mistakes") {
    const auto graphs = make();
    const std::string start = "[graph]\nlayers = [\"body\"]\n[body]\nstart = \"a\"\n";
    const std::string speed = "[parameters]\nspeed = 0.0\ngo = false\nhit = \"trigger\"\n" + start;
    CHECK(graphs->create_graph(start + "[body.states.a]\nclip = \"walk\"", k_clips).has_value());
    for (const std::string& text : std::vector<std::string>{
             "",
             "[graph]\nlayers = [\"body\"]",
             start,
             start + "[body.states.a]\nclip = \"fly\"",
             start + "[body.states.a]\nclip = \"walk\"\nlop = true",
             start + "[body.states.a]\nclip = \"walk\"\n[legs]\nstart = \"a\"",
             start + "joints = [\"spine\"]\n[body.states.a]\nclip = \"walk\"",
             start + "[body.states.a]\nclip = \"walk\"\n[body.states.a.to.b]\nafter = 1.0",
             start + "[body.states.a]\nclip = \"walk\"\n[body.any.a]\nfade = 1.0",
             speed + "[body.states.a]\nblend = \"speed\"\nclips = [\"idle\", \"walk\"]\nat = [0.0]",
             speed + "[body.states.a]\nblend = \"speed\"\nclips = [\"idle\", \"walk\"]\n"
                     "at = [1.0, 1.0]",
             speed + "[body.states.a]\nblend = \"go\"\nclips = [\"idle\"]\nat = [0.0]",
             speed + "[body.states.a]\nclip = \"walk\"\n[body.any.a]\nwhen = [\"speed\"]",
             speed + "[body.states.a]\nclip = \"walk\"\n[body.any.a]\nwhen = [\"!hit\"]",
             speed + "[body.states.a]\nclip = \"walk\"\n[body.any.a]\nwhen = [\"speed > fast\"]",
             speed + "[body.states.a]\nclip = \"walk\"\n[body.any.a]\nwhen = [\"go > 1\"]",
         }) {
        CAPTURE(text);
        CHECK_FALSE(graphs->create_graph(text, k_clips).has_value());
    }
}
