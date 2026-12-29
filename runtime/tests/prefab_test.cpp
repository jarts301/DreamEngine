#include "dream/runtime/prefab.h"

#include "dream/runtime/scene_loader.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using doctest::Approx;
using dream::runtime::tests::FakePlatform;
using dream::runtime::tests::FakeState;

namespace {

struct Glow {
    float power = 0.0f;
    bool warm = false;
};
struct Tied {
    Entity to = k_no_entity;
};

constexpr std::string_view k_lamp = R"(
[entities.pole.transform]
position = [0, 1, 0]
[entities.bulb]
parent = "pole"
[entities.bulb.transform]
position = [0, 2, 0]
[entities.bulb.glow]
power = 5.0
warm = true
[entities.chain.tied]
to = "bulb"
)";

constexpr std::string_view k_street = R"(
[entities.left]
prefab = "assets:/prefabs/lamp.toml"
[entities.left.transform]
position = [-3, 0, 0]
[entities.right]
prefab = "assets:/prefabs/lamp.toml"
[entities.right.overrides.bulb.glow]
power = 1.0
[entities.bulb.glow]
power = 9.0
[entities.wire.tied]
to = "bulb"
)";

struct Fixture {
    FakeState state;
    FakePlatform platform{state};
    VirtualFileSystem files{platform};
    AssetManager assets{files};
    SceneLoader scenes{files, assets};

    Fixture() {
        scenes.register_component("glow", [](ComponentContext& context) -> core::Result<void> {
            Glow glow;
            SettingReader read(context.data);
            read.number("power", glow.power);
            read.flag("warm", glow.warm);
            context.world.registry().emplace<Glow>(context.entity, glow);
            return read.result();
        });
        scenes.register_component("tied", [](ComponentContext& context) -> core::Result<void> {
            const Entity to = context.find(context.data.text("to").value());
            context.world.registry().emplace<Tied>(context.entity, to);
            return {};
        });
        add("prefabs/lamp.toml", k_lamp);
        add("prefabs/street.toml", k_street);
    }

    void add(const char* path, std::string_view text) {
        const auto view = std::as_bytes(std::span(text));
        state.assets[path] = {view.begin(), view.end()};
    }
    std::unique_ptr<World> parse(std::string_view text) {
        auto world = scenes.parse(text);
        if (!world.has_value()) {
            FAIL(world.error().message);
        }
        return std::move(world).value();
    }
    void expect_error(std::string_view scene, std::string_view expected) {
        CAPTURE(scene);
        const auto world = scenes.parse(scene);
        REQUIRE_FALSE(world.has_value());
        CAPTURE(world.error().message);
        CHECK(world.error().message.find(expected) != std::string::npos);
    }
};

float height(const World& world, std::string_view name) {
    return world.registry().get<WorldTransform>(world.find(name)).matrix.columns[3].y;
}
float side(const World& world, std::string_view name) {
    return world.registry().get<WorldTransform>(world.find(name)).matrix.columns[3].x;
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "A scene has copies of a prefab, each with its own changes") {
    const auto world = parse(k_street);
    CHECK(world->registry().view<const Name>().size() == 10);
    CHECK(side(*world, "left/bulb") == Approx(-3.0f));
    CHECK(height(*world, "left/bulb") == Approx(3.0f));
    CHECK(side(*world, "right/bulb") == Approx(0.0f));

    const auto glow = [&](std::string_view name) {
        return world->registry().get<Glow>(world->find(name));
    };
    CHECK(glow("left/bulb").power == Approx(5.0f));
    CHECK(glow("right/bulb").power == Approx(1.0f));
    // What an override leaves out stays the prefab's.
    CHECK(glow("right/bulb").warm);
    CHECK(glow("bulb").power == Approx(9.0f));
}

TEST_CASE_FIXTURE(Fixture, "Names inside a prefab mean its own entities, then the scene's") {
    add("prefabs/bell.toml", "[entities.rope.tied]\nto = \"tower\"\n");
    const auto world = parse(std::string(k_street) + "[entities.tower]\n[entities.bell]\nprefab = "
                                                     "\"assets:/prefabs/bell.toml\"\n");
    const auto tied = [&](std::string_view name) {
        return world->registry().get<Tied>(world->find(name)).to;
    };
    CHECK(tied("left/chain") == world->find("left/bulb"));
    CHECK(tied("right/chain") == world->find("right/bulb"));
    CHECK(tied("wire") == world->find("bulb"));
    CHECK(tied("bell/rope") == world->find("tower"));
}

TEST_CASE_FIXTURE(Fixture, "Prefabs hold other prefabs") {
    const auto world = parse(R"(
[entities.north]
prefab = "assets:/prefabs/street.toml"
[entities.north.transform]
position = [0, 10, 0]
[entities.north.overrides."left/bulb".glow]
power = 2.0
)");
    CHECK(height(*world, "north/left/bulb") == Approx(13.0f));
    CHECK(side(*world, "north/left/bulb") == Approx(-3.0f));
    const auto power = [&](std::string_view name) {
        return world->registry().get<Glow>(world->find(name)).power;
    };
    CHECK(power("north/left/bulb") == Approx(2.0f));
    CHECK(power("north/right/bulb") == Approx(1.0f));
    CHECK(world->registry().get<Tied>(world->find("north/left/chain")).to ==
          world->find("north/left/bulb"));
}

TEST_CASE_FIXTURE(Fixture, "Mistakes in prefabs are reported") {
    expect_error("[entities.a]\nprefab = 3\n", "'prefab' must be a string");
    expect_error("[entities.a]\nprefab = \"assets:/none.toml\"\n", "prefab 'assets:/none.toml'");
    expect_error("[entities.a]\nprefab = \"assets:/prefabs/lamp.toml\"\ncolor = 1\n",
                 "unknown setting 'color'");
    const std::string copy = "[entities.a]\nprefab = \"assets:/prefabs/lamp.toml\"\n";
    expect_error(copy + "[entities.a.overrides.shade.glow]\n", "overrides 'shade'");
    expect_error(copy + "[entities.a.overrides]\nbulb = 1\n", "'overrides' holds a table");
    expect_error(copy + "[entities.a.overrides.bulb]\nparent = \"b\"\n", "components' tables");
    expect_error(copy + "[entities.\"a/bulb\"]\n", "Two entities are named 'a/bulb'");
    // Only a prefab's copy has overrides.
    expect_error("[entities.a.overrides.bulb.glow]\n", "unknown component 'overrides'");

    add("prefabs/one.toml", "[entities.a]\nprefab = \"assets:/prefabs/two.toml\"\n");
    add("prefabs/two.toml", "[entities.a]\nprefab = \"assets:/prefabs/one.toml\"\n");
    expect_error("[entities.a]\nprefab = \"assets:/prefabs/one.toml\"\n", "it uses itself");
}

TEST_CASE("Prefabs that would make too many entities are refused") {
    // Each holds ten of the one before.
    std::map<std::string, std::string, std::less<>> all{{"p0", "[entities.a]\n"}};
    for (int level = 1; level < 10; ++level) {
        std::string& text = all["p" + std::to_string(level)];
        for (int copy = 0; copy < 10; ++copy) {
            text += "[entities.c" + std::to_string(copy) + "]\nprefab = \"p" +
                    std::to_string(level - 1) + "\"\n";
        }
    }
    const PrefabReader read =
        [&](std::string_view path) -> core::Result<std::shared_ptr<const core::Config>> {
        return std::make_shared<const core::Config>(
            core::Config::parse(all.find(path)->second).value());
    };
    std::vector<std::string> used;
    const auto expanded =
        expand_prefabs(core::Config::parse("[entities.a]\nprefab = \"p9\"\n").value(), read, used);
    REQUIRE_FALSE(expanded.has_value());
    CHECK(expanded.error().message.find("more than") != std::string::npos);
    CHECK(used.size() == 10);
}

TEST_CASE_FIXTURE(Fixture, "Prefabs load in the background, and leave out what the game says") {
    add("street.toml", k_street);
    World world;
    const SceneEdits edits{
        .leave_out = [](std::string_view name) { return name == "left" || name == "right/pole"; },
        .finish = {}};
    const auto load = scenes.load_in_background("assets:/street.toml", &world, edits);
    for (int frame = 0; frame < 1000 && !load->update(1.0); ++frame) {
        assets.finish_background_loads();
    }
    REQUIRE(load->done());
    REQUIRE_FALSE(load->error().has_value());
    CHECK(world.find("left") == k_no_entity);
    CHECK(world.find("left/bulb") == k_no_entity);
    CHECK(world.find("right") != k_no_entity);
    CHECK(world.find("right/bulb") == k_no_entity);
    CHECK(world.find("right/chain") != k_no_entity);
}

TEST_CASE_FIXTURE(Fixture, "A scene counts as changed when a prefab of its prefabs changes") {
    add("scene.toml", "[entities.a]\nprefab = \"assets:/prefabs/street.toml\"\n");
    state.reports_versions = true;
    for (const char* path : {"scene.toml", "prefabs/street.toml", "prefabs/lamp.toml"}) {
        state.asset_versions[path] = 1;
    }
    REQUIRE(scenes.load("assets:/scene.toml").has_value());
    CHECK(scenes.changed_scenes().empty());
    state.asset_versions["prefabs/lamp.toml"] = 2;
    CHECK(scenes.changed_scenes() == std::vector<std::string>{"assets:/scene.toml"});
    CHECK(scenes.changed_scenes().empty());
}

TEST_CASE_FIXTURE(Fixture, "Tools learn which entities a scene's components name") {
    const auto scene = scenes.parse_text(k_street);
    REQUIRE(scene.has_value());
    CHECK(scene.value().prefabs == std::vector<std::string>{"assets:/prefabs/lamp.toml"});
    SceneReferences references;
    REQUIRE(scenes.build(scene.value().config, &references).has_value());
    CHECK(references["wire"]["tied"] == std::vector<std::string>{"bulb"});
    CHECK(references["left/chain"]["tied"] == std::vector<std::string>{"left/bulb"});
    CHECK_FALSE(references.contains("bulb"));
}

TEST_CASE("A rotation gives back the degrees that make it") {
    for (float x = -90.0f; x <= 90.0f; x += 15.0f) {
        for (float y = -180.0f; y <= 180.0f; y += 45.0f) {
            for (float z = -180.0f; z <= 180.0f; z += 45.0f) {
                CAPTURE(x);
                CAPTURE(y);
                CAPTURE(z);
                const core::Quat rotation = quat_from_euler_degrees({x, y, z});
                const core::Quat again = quat_from_euler_degrees(euler_degrees_from_quat(rotation));
                CHECK(std::abs(core::dot(rotation, again)) == Approx(1.0f).epsilon(0.0001));
            }
        }
    }
    const core::Vec3 same =
        euler_degrees_from_quat(quat_from_euler_degrees({20.0f, -130.0f, 45.0f}));
    CHECK(same.x == Approx(20.0f));
    CHECK(same.y == Approx(-130.0f));
    CHECK(same.z == Approx(45.0f));
}
