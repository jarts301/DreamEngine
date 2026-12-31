#include "editor_scene.h"

#include "fake_platform.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using dream::editor::EditorScene;
using dream::runtime::tests::FakePlatform;
using dream::runtime::tests::FakeState;
using doctest::Approx;

namespace {

struct Spin {
    float speed = 0.0f;
};

constexpr std::string_view k_scene = R"(# The test scene.

[entities.crate.transform]
position = [1.0, 2.0, 3.0]

[entities.crate.spin]
speed = 2.0

[entities.lid]
parent = "crate"

[entities.lid.wobble]
amount = 1
)";

struct Fixture {
    FakeState state;
    FakePlatform platform{state};
    VirtualFileSystem files{platform};
    AssetManager assets{files};
    SceneLoader loader{files, assets};
    EditorScene scene{loader};
    std::filesystem::path folder =
        std::filesystem::temp_directory_path() / "dream_editor_scene_test";
    std::filesystem::path file = folder / "main.toml";

    Fixture() {
        loader.register_component(
            "spin",
            [](ComponentContext& context) -> core::Result<void> {
                const core::Result<float> speed = context.data.number("speed", 1.0f);
                if (!speed.has_value()) {
                    return speed.error();
                }
                if (speed.value() < 0.0f) {
                    return core::Error{core::ErrorCode::InvalidArgument, "speed below 0"};
                }
                context.world.registry().emplace<Spin>(context.entity, speed.value());
                return {};
            },
            {core::FieldInfo{.name = "speed", .kind = core::FieldKind::Number, .fallback = 1.0}});
        // As the editor does: "wobble" is a game's own, which it can't build.
        loader.set_skip_unknown_components(true);
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder);
        write(k_scene);
        REQUIRE(scene.open(file).has_value());
    }
    ~Fixture() {
        std::filesystem::remove_all(folder);
    }

    void write(std::string_view text) const {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
    }
    [[nodiscard]] std::string on_disk() const {
        std::ifstream in(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
    [[nodiscard]] float speed() {
        return scene.world()->registry().get<Spin>(scene.entity_in_world("crate")).speed;
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "The editor's scene builds a world, keeping a game's own components") {
    CHECK(scene.entities() == std::vector<std::string>{"crate", "lid"});
    CHECK(scene.parent("lid") == "crate");
    CHECK(scene.components("lid") == std::vector<std::string>{"wobble"});
    CHECK(scene.setting("lid", "wobble", "amount") == core::ConfigValue{std::int64_t{1}});
    REQUIRE(scene.world() != nullptr);
    CHECK(speed() == Approx(2.0f));
    CHECK(scene.problem().empty());
    CHECK_FALSE(scene.unsaved());
    CHECK(scene.component_type("spin") != nullptr);
    CHECK(scene.component_type("wobble") == nullptr);
}

TEST_CASE_FIXTURE(Fixture, "Changes build the world again, and a refused one keeps the last world") {
    const std::uint64_t version = scene.world_version();
    scene.set_setting("crate", "spin", "speed", 5.0);
    CHECK(scene.world_version() > version);
    CHECK(speed() == Approx(5.0f));
    CHECK(scene.unsaved());

    const std::uint64_t built = scene.world_version();
    scene.set_setting("crate", "spin", "speed", -1.0);
    CHECK(scene.problem().find("speed below 0") != std::string::npos);
    CHECK(scene.world_version() == built);
    CHECK(speed() == Approx(5.0f));
    // The change is kept, so the next one can fix it.
    CHECK(scene.setting("crate", "spin", "speed") == core::ConfigValue{-1.0});
    scene.set_setting("crate", "spin", "speed", 3.0);
    CHECK(scene.problem().empty());
    CHECK(speed() == Approx(3.0f));
}

TEST_CASE_FIXTURE(Fixture, "Changes in a moment undo as one, and redo") {
    scene.set_setting("crate", "spin", "speed", 3.0);
    scene.set_setting("crate", "spin", "speed", 4.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    scene.add_component("lid", "transform");
    CHECK(scene.components("lid").size() == 2);

    scene.undo();
    CHECK(scene.components("lid").size() == 1);
    CHECK(speed() == Approx(4.0f));
    scene.undo();
    CHECK(speed() == Approx(2.0f));
    CHECK_FALSE(scene.can_undo());
    scene.redo();
    CHECK(speed() == Approx(4.0f));
    CHECK(scene.can_redo());
    // A new change ends the redos.
    scene.set_setting("crate", "spin", "speed", 9.0);
    CHECK_FALSE(scene.can_redo());
}

TEST_CASE_FIXTURE(Fixture, "Entities are added, renamed, reparented and removed in the editor's scene") {
    const std::string added = scene.add_entity("crate");
    CHECK(added == "crate_2");
    CHECK(scene.selected() == "crate_2");
    REQUIRE(scene.rename_entity("crate", "box").has_value());
    CHECK(scene.parent("lid") == "box");
    CHECK(scene.entity_in_world("box") != k_no_entity);
    CHECK_FALSE(scene.rename_entity("box", "crate_2").has_value());
    REQUIRE(scene.set_parent("crate_2", "lid").has_value());
    CHECK_FALSE(scene.set_parent("box", "crate_2").has_value());
    scene.select("lid");
    scene.remove_entity("lid");
    CHECK(scene.selected().empty());
    CHECK(scene.parent("crate_2") == "box");
    scene.select("nobody");
    CHECK(scene.selected().empty());

    // Settings in tables inside a component, by dotted names.
    scene.add_component("box", "anim");
    scene.set_setting("box", "anim", "clips.walk.fps", 8.0);
    CHECK(scene.settings("box", "anim") == std::vector<std::string>{"clips.walk.fps"});
    CHECK(scene.setting("box", "anim", "clips.walk.fps") == core::ConfigValue{8.0});
    scene.remove_setting("box", "anim", "clips.walk.fps");
    CHECK(scene.settings("box", "anim").empty());
}

TEST_CASE_FIXTURE(Fixture, "The editor's scene saves, and notices changes on disk") {
    scene.set_setting("crate", "spin", "speed", 7.0);
    REQUIRE(scene.save().has_value());
    CHECK_FALSE(scene.unsaved());
    const std::string saved = on_disk();
    CHECK(saved.starts_with("# The test scene.\n"));
    CHECK(saved.find("speed = 7.0") != std::string::npos);
    CHECK(saved.find("[entities.lid.wobble]\namount = 1") != std::string::npos);
    CHECK_FALSE(scene.changed_on_disk());

    // File times can be coarse, so the change waits a moment.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    write("[entities.only.transform]\n");
    CHECK(scene.changed_on_disk());
    REQUIRE(scene.reload().has_value());
    CHECK(scene.entities() == std::vector<std::string>{"only"});
    CHECK_FALSE(scene.changed_on_disk());

    EditorScene missing(loader);
    CHECK_FALSE(missing.open(folder / "missing.toml").has_value());
    write("[broken");
    CHECK_FALSE(missing.open(file).has_value());
}

namespace {

struct PrefabFixture : Fixture {
    PrefabFixture() {
        loader.register_component("tied",
                                  [](ComponentContext& context) -> core::Result<void> {
                                      const std::string to = context.data.text("to", "").value();
                                      if (!to.empty() && context.find(to) == k_no_entity) {
                                          return core::Error{core::ErrorCode::NotFound,
                                                             "nothing is named " + to};
                                      }
                                      return {};
                                  },
                                  {});
        files.add_asset_folder(folder);
        scene.set_asset_folders({folder});
        std::filesystem::create_directories(folder / "prefabs");
        std::ofstream(folder / "prefabs/lamp.toml", std::ios::binary) << R"(
[entities.pole.transform]
position = [0.0, 1.0, 0.0]

[entities.bulb]
parent = "pole"

[entities.bulb.spin]
speed = 4.0
)";
    }
    [[nodiscard]] Transform place_of(std::string_view name) {
        return scene.world()->registry().get<Transform>(scene.entity_in_world(name));
    }
    void select_all(const std::vector<std::string>& names) {
        scene.set_select_adds(false);
        scene.select("");
        scene.set_select_adds(true);
        for (const std::string& name : names) {
            scene.select(name);
        }
        scene.set_select_adds(false);
    }
};

} // namespace

TEST_CASE_FIXTURE(PrefabFixture,
                  "Several entities are selected, and one more click leaves one out") {
    select_all({"crate", "lid"});
    CHECK(scene.selection() == std::vector<std::string>{"crate", "lid"});
    CHECK(scene.selected() == "lid");
    // The lid moves with the crate.
    CHECK(scene.selected_roots() == std::vector<std::string>{"crate"});
    scene.set_select_adds(true);
    scene.select("lid");
    CHECK(scene.selection() == std::vector<std::string>{"crate"});
    scene.set_select_adds(false);
    scene.select("lid");
    CHECK(scene.selection() == std::vector<std::string>{"lid"});
    select_all({"crate", "lid"});
    scene.remove_selected();
    CHECK(scene.entities().empty());
    CHECK(scene.selection().empty());
    scene.undo();
    CHECK(scene.entities().size() == 2);
}

TEST_CASE_FIXTURE(PrefabFixture, "Moving entities changes the world in place, as one step") {
    const std::uint64_t version = scene.world_version();
    scene.begin_step();
    std::vector<std::pair<std::string, Transform>> places{{"crate", place_of("crate")}};
    for (int step = 1; step <= 3; ++step) {
        places[0].second.position = {1.0f, 2.0f + static_cast<float>(step), 3.0f};
        scene.place(places);
        // Longer than changes in a row may be apart.
        std::this_thread::sleep_for(std::chrono::milliseconds(step == 2 ? 600 : 0));
    }
    scene.end_step();
    CHECK(scene.world_version() == version);
    CHECK(place_of("crate").position.y == Approx(5.0f));
    CHECK(scene.setting("crate", "transform", "position") ==
          core::ConfigValue{std::vector<double>{1.0, 5.0, 3.0}});
    // What stayed the same isn't written.
    CHECK_FALSE(scene.setting("crate", "transform", "rotation").has_value());
    CHECK_FALSE(scene.setting("crate", "transform", "scale").has_value());

    // An entity without a place gets one.
    places = {{"lid", place_of("lid")}};
    places[0].second.rotation = quat_from_euler_degrees({0.0f, 45.0f, 0.0f});
    places[0].second.scale = {2.0f, 2.0f, 2.0f};
    scene.place(places);
    CHECK(scene.setting("lid", "transform", "rotation") ==
          core::ConfigValue{std::vector<double>{0.0, 45.0, 0.0}});
    CHECK_FALSE(scene.setting("lid", "transform", "position").has_value());

    scene.undo();
    CHECK(scene.components("lid").size() == 1);
    scene.undo();
    CHECK(place_of("crate").position.y == Approx(2.0f));
    CHECK_FALSE(scene.can_undo());
    // Placing something where it is changes nothing.
    places = {{"crate", place_of("crate")}};
    scene.place(places);
    CHECK_FALSE(scene.can_undo());
}

TEST_CASE_FIXTURE(PrefabFixture, "Copies name each other, not the ones they were made from") {
    scene.add_component("lid", "tied");
    scene.set_setting("lid", "tied", "to", std::string("crate"));
    scene.set_setting("lid", "tied", "note", std::string("lid"));
    scene.select("crate");
    scene.duplicate_selected();
    CHECK(scene.entities() == std::vector<std::string>{"crate", "lid", "crate_2", "lid_2"});
    CHECK(scene.selection() == std::vector<std::string>{"crate_2"});
    CHECK(scene.parent("lid_2") == "crate_2");
    CHECK(scene.setting("lid_2", "tied", "to") == core::ConfigValue{std::string("crate_2")});
    // The same word where it names nothing stays.
    CHECK(scene.setting("lid_2", "tied", "note") == core::ConfigValue{std::string("lid")});
    scene.duplicate_selected();
    CHECK(scene.selected() == "crate_3");

    // Alone, a copy keeps what it was inside of and what it was tied to.
    scene.select("lid");
    scene.copy_selected();
    scene.paste();
    CHECK(scene.selected() == "lid_4");
    CHECK(scene.parent("lid_4") == "crate");
    CHECK(scene.setting("lid_4", "tied", "to") == core::ConfigValue{std::string("crate")});

    // In another scene, without what it was inside of.
    scene.remove_component("lid", "tied");
    scene.copy_selected();
    scene.select("lid");
    scene.copy_selected();
    write("[entities.other]\n");
    REQUIRE(scene.open(file).has_value());
    scene.paste();
    CHECK(scene.selected() == "lid");
    CHECK(scene.parent("lid").empty());
    CHECK(scene.problem().empty());
}

TEST_CASE_FIXTURE(PrefabFixture, "Renaming an entity renames it where others name it") {
    REQUIRE(scene.add_prefab("assets:/prefabs/lamp.toml").has_value());
    scene.add_component("lid", "tied");
    scene.set_setting("lid", "tied", "to", std::string("crate"));
    scene.set_setting("lid", "tied", "note", std::string("lid"));
    scene.add_component("crate", "tied");
    scene.set_setting("crate", "tied", "to", std::string("lamp/bulb"));
    // A part of a copy, tied to an entity outside it by a change in the copy.
    scene.add_component("lamp/pole", "tied");
    scene.set_setting("lamp/pole", "tied", "to", std::string("crate"));
    REQUIRE(scene.problem().empty());

    REQUIRE(scene.rename_entity("crate", "box").has_value());
    CHECK(scene.problem().empty());
    CHECK(scene.setting("lid", "tied", "to") == core::ConfigValue{std::string("box")});
    CHECK(scene.setting("lamp/pole", "tied", "to") == core::ConfigValue{std::string("box")});
    REQUIRE(scene.rename_entity("lid", "cover").has_value());
    // The same word where it names nothing stays.
    CHECK(scene.setting("cover", "tied", "note") == core::ConfigValue{std::string("lid")});

    // A copy's new name is part of its parts' names.
    scene.select("lamp/bulb");
    REQUIRE(scene.rename_entity("lamp", "light").has_value());
    CHECK(scene.problem().empty());
    CHECK(scene.selected() == "light/bulb");
    CHECK(scene.setting("box", "tied", "to") == core::ConfigValue{std::string("light/bulb")});
    CHECK(scene.setting("light/pole", "tied", "to") == core::ConfigValue{std::string("box")});

    // While the world can't be built, twice.
    scene.add_component("cover", "spin");
    scene.set_setting("cover", "spin", "speed", std::string("fast"));
    REQUIRE_FALSE(scene.problem().empty());
    REQUIRE(scene.rename_entity("box", "chest").has_value());
    REQUIRE(scene.rename_entity("chest", "crate").has_value());
    CHECK(scene.setting("cover", "tied", "to") == core::ConfigValue{std::string("crate")});
    scene.remove_component("cover", "spin");
    CHECK(scene.problem().empty());
}

TEST_CASE_FIXTURE(PrefabFixture, "Copies of a prefab and what is tied to its parts stay together") {
    REQUIRE(scene.add_prefab("assets:/prefabs/lamp.toml").has_value());
    scene.add_component("crate", "tied");
    scene.set_setting("crate", "tied", "to", std::string("lamp/bulb"));
    scene.add_component("lamp/pole", "tied");
    scene.set_setting("lamp/pole", "tied", "to", std::string("crate"));
    REQUIRE(scene.problem().empty());
    select_all({"crate", "lamp"});
    scene.duplicate_selected();
    CHECK(scene.problem().empty());
    CHECK(scene.setting("crate_2", "tied", "to") == core::ConfigValue{std::string("lamp_2/bulb")});
    CHECK(scene.setting("lamp_2/pole", "tied", "to") == core::ConfigValue{std::string("crate_2")});
    CHECK(scene.setting("crate", "tied", "to") == core::ConfigValue{std::string("lamp/bulb")});
}

TEST_CASE_FIXTURE(PrefabFixture, "A prefab's copies are edited apart from it") {
    CHECK(scene.prefabs() == std::vector<std::string>{"assets:/prefabs/lamp.toml"});
    scene.set_place_for_new({4.0f, 0.0f, 1.0f});
    REQUIRE(scene.add_prefab("assets:/prefabs/lamp.toml").has_value());
    REQUIRE(scene.add_prefab("assets:/prefabs/lamp.toml").has_value());
    CHECK(scene.selected() == "lamp_2");
    CHECK(scene.prefab("lamp") == "assets:/prefabs/lamp.toml");
    CHECK(scene.entities() == std::vector<std::string>{"crate", "lid", "lamp", "lamp/bulb",
                                                       "lamp/pole", "lamp_2", "lamp_2/bulb",
                                                       "lamp_2/pole"});
    CHECK(scene.parent("lamp/bulb") == "lamp/pole");
    CHECK(scene.parent("lamp/pole") == "lamp");
    CHECK(scene.setting("lamp/bulb", "spin", "speed") == core::ConfigValue{4.0});
    CHECK(scene.settings("lamp/bulb", "spin") == std::vector<std::string>{"speed"});
    CHECK_FALSE(scene.overridden("lamp/bulb", "spin", "speed"));

    const auto turning = [&](std::string_view name) {
        return scene.world()->registry().get<Spin>(scene.entity_in_world(name)).speed;
    };
    scene.set_setting("lamp/bulb", "spin", "speed", 6.0);
    CHECK(scene.overridden("lamp/bulb", "spin", "speed"));
    CHECK(turning("lamp/bulb") == Approx(6.0f));
    CHECK(turning("lamp_2/bulb") == Approx(4.0f));
    CHECK(scene.components("lamp") == std::vector<std::string>{"transform"});
    // Moving a part is a change of the copy too, without building the world again.
    const std::uint64_t version = scene.world_version();
    const std::vector<std::pair<std::string, Transform>> places{
        {"lamp/pole", Transform{.position = {0.0f, 3.0f, 0.0f}, .rotation = {}}}};
    scene.place(places);
    CHECK(scene.world_version() == version);
    CHECK(place_of("lamp/pole").position.y == Approx(3.0f));
    CHECK(place_of("lamp_2/pole").position.y == Approx(1.0f));

    REQUIRE(scene.save().has_value());
    CHECK(on_disk().find("[entities.lamp.overrides.bulb.spin]\nspeed = 6.0") != std::string::npos);
    REQUIRE(scene.reload().has_value());
    CHECK(turning("lamp/bulb") == Approx(6.0f));
    scene.remove_setting("lamp/bulb", "spin", "speed");
    CHECK(turning("lamp/bulb") == Approx(4.0f));
    scene.remove_component("lamp/pole", "transform");
    CHECK(place_of("lamp/pole").position.y == Approx(1.0f));

    // A part can't be removed, renamed or copied alone, and goes with its copy.
    scene.select("lamp/bulb");
    CHECK(scene.selected() == "lamp/bulb");
    scene.remove_selected();
    scene.duplicate_selected();
    CHECK_FALSE(scene.rename_entity("lamp/bulb", "light").has_value());
    CHECK(scene.entities().size() == 8);
    scene.remove_entity("lamp");
    CHECK(scene.entities().size() == 5);
    CHECK(scene.selection().empty());
}

TEST_CASE_FIXTURE(PrefabFixture, "Entities become a prefab, and it is edited in place") {
    REQUIRE(scene.rename_entity("crate", "box").has_value());
    scene.set_setting("box", "transform", "rotation", std::vector<double>{0.0, 30.0, 0.0});
    CHECK_FALSE(scene.make_prefab("box").has_value());
    scene.select("box");
    CHECK_FALSE(scene.make_prefab("two words").has_value());
    CHECK_FALSE(scene.make_prefab("lamp").has_value());
    REQUIRE(scene.make_prefab("box").has_value());
    CHECK(scene.selected() == "box");
    CHECK(scene.entities() == std::vector<std::string>{"box", "box/box", "box/lid"});
    CHECK(scene.problem().empty());
    // It is where it was, and the prefab is straight, around the middle.
    CHECK(place_of("box").position.x == Approx(1.0f));
    CHECK(scene.setting("box", "transform", "rotation") ==
          core::ConfigValue{std::vector<double>{0.0, 30.0, 0.0}});
    CHECK(place_of("box/box").position.x == Approx(0.0f));
    // A game's own components go along.
    CHECK(scene.setting("box/lid", "wobble", "amount") == core::ConfigValue{std::int64_t{1}});

    // Opening it asks to save first.
    CHECK_FALSE(scene.edit_prefab("assets:/prefabs/box.toml").has_value());
    REQUIRE(scene.save().has_value());
    REQUIRE(scene.edit_prefab("assets:/prefabs/box.toml").has_value());
    CHECK(scene.can_go_back());
    CHECK(scene.entities() == std::vector<std::string>{"box", "lid"});
    // It can't hold itself.
    CHECK_FALSE(scene.add_prefab("assets:/prefabs/box.toml").has_value());
    scene.set_setting("box", "spin", "speed", 8.0);
    CHECK_FALSE(scene.go_back().has_value());
    REQUIRE(scene.save().has_value());
    REQUIRE(scene.go_back().has_value());
    CHECK_FALSE(scene.can_go_back());
    CHECK(scene.world()->registry().get<Spin>(scene.entity_in_world("box/box")).speed ==
          Approx(8.0f));
    CHECK_FALSE(scene.edit_prefab("assets:/prefabs/none.toml").has_value());
}

TEST_CASE_FIXTURE(PrefabFixture,
                  "Several entities become a prefab together, unless one is tied outside") {
    write(R"([entities.a.transform]
position = [2.0, 0.0, 0.0]
[entities.b.transform]
position = [5.0, 1.0, 0.0]
[entities.b.tied]
to = "a"
[entities.c.tied]
to = "b"
)");
    REQUIRE(scene.open(file).has_value());
    select_all({"a", "b"});
    const auto refused = scene.make_prefab("pair");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.find("The tied of 'c' names 'b'") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(folder / "prefabs/pair.toml"));
    scene.remove_component("c", "tied");
    REQUIRE(scene.make_prefab("pair").has_value());
    CHECK(scene.problem().empty());
    CHECK(place_of("pair").position.x == Approx(5.0f));
    CHECK(place_of("pair/a").position.x == Approx(-3.0f));
    CHECK(place_of("pair/a").position.y == Approx(-1.0f));
    CHECK(place_of("pair/b").position.x == Approx(0.0f));
}
