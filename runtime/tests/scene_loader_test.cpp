#include "dream/runtime/scene_loader.h"

#include "fake_platform.h"

#include <doctest/doctest.h>

#include <format>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>

using namespace dream;
using namespace dream::runtime;
using core::Vec3;
using doctest::Approx;
using dream::runtime::tests::FakePlatform;
using dream::runtime::tests::FakeState;

namespace {

struct Spin {
    float speed = 0.0f;
};

struct Label {
    std::string text;
};

struct Fixture {
    FakeState state;
    FakePlatform platform{state};
    VirtualFileSystem files{platform};
    AssetManager assets{files};
    SceneLoader scenes{files, assets};

    Fixture() {
        scenes.register_component("spin", [](ComponentContext& context) -> core::Result<void> {
            const core::Result<float> speed = context.data.number("speed", 1.0f);
            if (!speed.has_value()) {
                return speed.error();
            }
            context.world.registry().emplace<Spin>(context.entity, speed.value());
            return {};
        });
        scenes.register_component("label", [](ComponentContext& context) -> core::Result<void> {
            core::Result<std::string> text = context.data.text("text");
            if (!text.has_value()) {
                return text.error();
            }
            context.world.registry().emplace<Label>(context.entity, std::move(text).value());
            return {};
        });
    }

    void expect_error(const char* scene, const char* expected) {
        CAPTURE(scene);
        const auto world = scenes.parse(scene);
        REQUIRE_FALSE(world.has_value());
        CAPTURE(world.error().message);
        CHECK(world.error().message.find(expected) != std::string::npos);
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "SceneLoader builds entities with their components") {
    const auto loaded = scenes.parse(R"(
[entities.crate.transform]
position = [1, 2, 3]
scale = [2, 2, 2]

[entities.crate.spin]
speed = 4.5

[entities.lamp.label]
text = "hello"
)");
    REQUIRE(loaded.has_value());
    World& world = *loaded.value();

    const Entity crate = world.find("crate");
    REQUIRE(crate != k_no_entity);
    const Transform& transform = world.registry().get<Transform>(crate);
    CHECK(transform.position.y == Approx(2.0f));
    CHECK(transform.scale.x == Approx(2.0f));
    CHECK(world.registry().get<Spin>(crate).speed == Approx(4.5f));

    const Entity lamp = world.find("lamp");
    REQUIRE(lamp != k_no_entity);
    CHECK(world.registry().get<Label>(lamp).text == "hello");
    CHECK_FALSE(world.registry().all_of<Spin>(lamp));
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader uses defaults for anything left out") {
    const auto loaded = scenes.parse("[entities.a.spin]\n\n[entities.b]\n");
    REQUIRE(loaded.has_value());
    World& world = *loaded.value();
    REQUIRE(world.find("a") != k_no_entity);
    CHECK(world.registry().get<Spin>(world.find("a")).speed == Approx(1.0f));
    CHECK(world.find("b") != k_no_entity);

    const auto with_value = scenes.parse("[entities.a.transform]\nposition = [1, 0, 0]\n");
    REQUIRE(with_value.has_value());
    const Transform& transform =
        with_value.value()->registry().get<Transform>(with_value.value()->find("a"));
    CHECK(transform.scale.x == Approx(1.0f));
    CHECK(transform.rotation.w == Approx(1.0f));
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader reads rotation in degrees") {
    const auto loaded = scenes.parse("[entities.a.transform]\nrotation = [0, 90, 0]\n");
    REQUIRE(loaded.has_value());

    const Transform& transform =
        loaded.value()->registry().get<Transform>(loaded.value()->find("a"));
    const Vec3 turned = core::rotate(transform.rotation, Vec3{1.0f, 0.0f, 0.0f});
    CHECK(turned.z == Approx(-1.0f));
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader links parents, whichever comes first in the file") {
    const auto loaded = scenes.parse(R"(
[entities.a_child]
parent = "z_parent"

[entities.a_child.transform]
position = [1, 0, 0]

[entities.z_parent.transform]
position = [10, 0, 0]
)");
    REQUIRE(loaded.has_value());
    World& world = *loaded.value();

    const Vec3 position = core::transform_point(
        world.registry().get<WorldTransform>(world.find("a_child")).matrix, Vec3{});
    CHECK(position.x == Approx(11.0f));
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader loads a scene through the file system") {
    const std::string_view text = "[entities.a.transform]\nposition = [1, 0, 0]\n";
    const auto view = std::as_bytes(std::span(text));
    state.assets["scenes/one.toml"] = std::vector<std::byte>(view.begin(), view.end());

    const auto loaded = scenes.load("assets:/scenes/one.toml");
    REQUIRE(loaded.has_value());
    CHECK(loaded.value()->find("a") != k_no_entity);
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader names the scene in its errors") {
    const std::string_view text = "[entities.a.nope]\nvalue = 1\n";
    const auto view = std::as_bytes(std::span(text));
    state.assets["bad.toml"] = std::vector<std::byte>(view.begin(), view.end());

    const auto loaded = scenes.load("assets:/bad.toml");
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().message.find("bad.toml") != std::string::npos);

    CHECK_FALSE(scenes.load("assets:/missing.toml").has_value());
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader accepts a scene with no entities") {
    const auto loaded = scenes.parse("title = \"empty\"\n");
    REQUIRE(loaded.has_value());
    CHECK(loaded.value()->registry().view<Transform>().empty());
}

TEST_CASE_FIXTURE(Fixture, "SceneLoader reports every kind of mistake") {
    expect_error("broken =", "Line 1");
    expect_error("[entities.a.typo]\nvalue = 1\n", "unknown component 'typo'");
    expect_error("[entities.a]\ncolour = 1\n", "unknown setting 'colour'");
    expect_error("[entities.a]\nparent = \"nobody\"\n", "no entity named 'nobody'");
    expect_error("[entities.a]\nparent = 3\n", "'parent' must be a string");
    expect_error("[entities.a]\nparent = \"a\"\n", "its own ancestor");
    expect_error("[entities.a]\nparent = \"b\"\n[entities.b]\nparent = \"a\"\n", "its own ancestor");
    expect_error("[entities.a.transform]\nposition = [1, 2]\n", "three numbers");
    expect_error("[entities.a.transform]\nposition = \"here\"\n", "three numbers");
    expect_error("[entities.a.spin]\nspeed = \"fast\"\n", "'speed' must be a number");
    expect_error("[entities.a.label]\nother = 1\n", "'text' must be a string");
}

TEST_CASE_FIXTURE(Fixture, "Components describe their fields for tools") {
    scenes.register_component(
        "glow", [](ComponentContext&) -> core::Result<void> { return {}; },
        {core::FieldInfo{.name = "strength", .kind = core::FieldKind::Number, .fallback = 2.0}});
    const core::ComponentInfo* glow = scenes.component("glow");
    REQUIRE(glow != nullptr);
    REQUIRE(glow->fields.size() == 1);
    CHECK(glow->fields[0].name == "strength");
    // Built in, and described.
    const core::ComponentInfo* transform = scenes.component("transform");
    REQUIRE(transform != nullptr);
    CHECK(transform->fields.size() == 3);
    // Registered without fields.
    REQUIRE(scenes.component("spin") != nullptr);
    CHECK(scenes.component("spin")->fields.empty());
    CHECK(scenes.component("missing") == nullptr);
    CHECK(scenes.components().size() == 4);
}

TEST_CASE_FIXTURE(Fixture, "A scene loader can skip components nobody registered") {
    constexpr const char* k_scene = "[entities.a.unknown_thing]\nx = 1\n[entities.a.spin]\n";
    expect_error(k_scene, "unknown component 'unknown_thing'");
    scenes.set_skip_unknown_components(true);
    const auto world = scenes.parse(k_scene);
    REQUIRE(world.has_value());
    CHECK(world.value()->registry().all_of<Spin>(world.value()->find("a")));
}

TEST_CASE_FIXTURE(Fixture, "Scene files that changed since they loaded are reported once") {
    state.assets["scenes/a.toml"] = std::vector<std::byte>{};
    state.reports_versions = true;
    state.asset_versions["scenes/a.toml"] = 1;
    REQUIRE(scenes.load("assets:/scenes/a.toml").has_value());
    CHECK(scenes.changed_scenes().empty());
    state.asset_versions["scenes/a.toml"] = 2;
    CHECK(scenes.changed_scenes() == std::vector<std::string>{"assets:/scenes/a.toml"});
    CHECK(scenes.changed_scenes().empty());
}

namespace {

struct Picture {
    std::string text;
};

// A component that needs an asset, one that needs another entity whole, and one that counts how
// often its reader ran.
struct Frame {
    AssetRef<Picture> picture;
};
struct Tied {
    Entity to = k_no_entity;
    bool was_whole = false;
};

struct BackgroundFixture : Fixture {
    BackgroundFixture() {
        assets.register_background_loader<Picture>(
            [](AssetPrepareContext& context) -> core::Result<AssetFinisher<Picture>> {
                const auto file = context.files.read(context.path);
                if (!file.has_value()) {
                    return file.error();
                }
                const std::string text(reinterpret_cast<const char*>(file.value().data()),
                                       file.value().size());
                return AssetFinisher<Picture>(
                    [text](AssetLoadContext&) -> core::Result<std::optional<Picture>> {
                        return std::optional<Picture>(Picture{text});
                    });
            });
        scenes.register_component("frame", [](ComponentContext& context) -> core::Result<void> {
            const auto path = context.data.text("picture");
            if (!path.has_value()) {
                return path.error();
            }
            auto picture = context.assets.load<Picture>(path.value());
            if (!picture.has_value()) {
                return picture.error();
            }
            context.world.registry().emplace<Frame>(context.entity, std::move(picture).value());
            return {};
        });
        scenes.register_component("tied", [](ComponentContext& context) -> core::Result<void> {
            const Entity to = context.find(context.data.text("to").value());
            context.world.registry().emplace<Tied>(
                context.entity, to, context.world.registry().all_of<Spin, Label>(to));
            return {};
        });
        add("picture.txt", "a view");
    }

    void add(const char* path, std::string_view text) {
        const auto view = std::as_bytes(std::span(text));
        state.assets[path] = {view.begin(), view.end()};
    }

    // As a game does, frame by frame. Returns how many it took.
    int finish(SceneLoad& load, double seconds = 1.0) {
        int frames = 1;
        while (!load.update(seconds)) {
            assets.finish_background_loads();
            ++frames;
            REQUIRE(frames < 1000);
        }
        return frames;
    }
};

} // namespace

TEST_CASE_FIXTURE(BackgroundFixture, "A scene loads in the background into a world of its own") {
    add("room.toml", R"(
[entities.wall.transform]
position = [1, 2, 3]
[entities.wall.frame]
picture = "assets:/picture.txt"
[entities.lamp]
parent = "wall"
)");
    const auto load = scenes.load_in_background("assets:/room.toml");
    CHECK_FALSE(load->done());
    finish(*load);
    REQUIRE_FALSE(load->error().has_value());
    CHECK(load->entities().size() == 2);
    const std::unique_ptr<World> world = load->take_world();
    REQUIRE(world != nullptr);
    const Entity wall = world->find("wall");
    CHECK(world->registry().get<Frame>(wall).picture->text == "a view");
    // Its place is worked out already.
    const Entity lamp = world->find("lamp");
    CHECK(world->registry().get<WorldTransform>(lamp).matrix.columns[3].y == Approx(2.0f));
}

TEST_CASE_FIXTURE(BackgroundFixture,
                  "A scene joins a world that has others, a few entities a frame") {
    World world;
    const Entity other = world.create_entity("target");
    // It names its own "target", which is whole before what needs it.
    add("room.toml", R"(
[entities.a_first.tied]
to = "target"
[entities.target.label]
text = "own"
[entities.target.spin]
speed = 2.0
)");
    const auto load = scenes.load_in_background("assets:/room.toml", &world);
    CHECK(finish(*load, 0.0) > 3);
    REQUIRE_FALSE(load->error().has_value());
    CHECK(load->take_world() == nullptr);
    CHECK(world.registry().valid(other));
    CHECK(load->entities().size() == 2);
    const Tied& tied = world.registry().get<Tied>(world.find("a_first"));
    CHECK(tied.to != other);
    CHECK(tied.was_whole);
}

TEST_CASE_FIXTURE(BackgroundFixture, "A scene that fails in the background leaves nothing behind") {
    World world;
    const auto fails = [&](std::string_view text, const char* expected) {
        add("bad.toml", text);
        const auto load = scenes.load_in_background("assets:/bad.toml", &world);
        finish(*load);
        REQUIRE(load->error().has_value());
        CAPTURE(load->error()->message);
        CHECK(load->error()->message.starts_with("Scene 'assets:/bad.toml': "));
        CHECK(load->error()->message.find(expected) != std::string::npos);
        CHECK(load->entities().empty());
        CHECK(world.registry().view<Transform>().empty());
    };
    fails("[entities.a.frame]\npicture = \"assets:/none.txt\"\n", "Could not load");
    fails("[entities.a.nothing]\n", "unknown component 'nothing'");
    fails("[entities.a]\nparent = \"b\"\n", "no entity named 'b'");
    fails("[entities.a.spin]\nspeed = \"fast\"\n", "speed");
    fails("not toml", "");

    const auto missing = scenes.load_in_background("assets:/none.toml", &world);
    finish(*missing);
    CHECK(missing->error().has_value());
}

TEST_CASE_FIXTURE(BackgroundFixture, "Letting go of a scene half built takes it away again") {
    World world;
    const Entity stays = world.create_entity("stays");
    std::string text;
    for (int index = 0; index < 20; ++index) {
        text += std::format("[entities.e{}.spin]\nspeed = 1.0\n", index);
    }
    add("room.toml", text);
    {
        const auto load = scenes.load_in_background("assets:/room.toml", &world);
        for (int frame = 0; frame < 1000 && world.registry().view<Spin>().empty(); ++frame) {
            REQUIRE_FALSE(load->update(0.0));
            assets.finish_background_loads();
        }
        CHECK(world.registry().view<Spin>().size() < 20);
    }
    CHECK(world.registry().view<Spin>().empty());
    CHECK(world.registry().view<Transform>().size() == 1);
    CHECK(world.registry().valid(stays));
}

TEST_CASE_FIXTURE(BackgroundFixture, "A scene's world may go while it loads") {
    add("room.toml", "[entities.a.spin]\n");
    auto world = std::make_unique<World>();
    const auto load = scenes.load_in_background("assets:/room.toml", world.get());
    world.reset();
    CHECK(load->update(1.0));
    CHECK(load->error().has_value());
}
