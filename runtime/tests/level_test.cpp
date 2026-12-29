#include "dream/runtime/level.h"

#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "dream/runtime/world_memory.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using level_streaming::Area;
using level_streaming::AreaWish;
using level_streaming::Wish;

namespace {

// Wishes what the test says.
class FakeStreaming final : public level_streaming::LevelStreaming {
public:
    explicit FakeStreaming(std::vector<AreaWish>& wishes) : m_wishes(wishes) {}

    void set_areas(std::vector<Area> areas) override {
        m_wishes.assign(areas.size(), AreaWish{});
    }
    void update(Vec3 /*viewer*/, float /*seconds*/, std::span<AreaWish> wishes) override {
        std::ranges::copy(m_wishes, wishes.begin());
    }

private:
    std::vector<AreaWish>& m_wishes;
};

constexpr std::string_view k_level = R"(
[areas.cellar]
scene = "assets:/cellar.toml"
min = [20, 0, 0]
max = [30, 3, 10]

[areas.hall]
scene = "assets:/hall.toml"
min = [0, 0, 0]
max = [10, 3, 10]
doors = ["yard"]

[areas.yard]
scene = "assets:/yard.toml"
min = [10, 0, 0]
max = [20, 3, 10]
doors = ["cellar"]
)";

constexpr std::uint32_t k_cellar = 0;
constexpr std::uint32_t k_hall = 1;
constexpr std::uint32_t k_yard = 2;

// A level needs an App with its assets, so each test runs a game.
struct LevelGame final : Game {
    std::vector<AreaWish> wishes;
    World world;
    Level level;
    std::vector<std::string> events;
    std::vector<Subscription> subscriptions;
    std::function<void(App&)> play;

    core::Result<void> on_start(App& app) override {
        REQUIRE(level.initialize(app, std::make_unique<FakeStreaming>(wishes)).has_value());
        subscriptions.push_back(app.events().subscribe<AreaLoaded>(
            [this](const AreaLoaded& event) { events.push_back("+" + event.name); }));
        subscriptions.push_back(
            app.events().subscribe<AreaUnloading>([this](const AreaUnloading& event) {
                // Its entities are still there.
                CHECK(event.world->find(event.name + "_table") != k_no_entity);
                events.push_back("-" + event.name);
            }));
        play(app);
        level.close();
        app.request_quit();
        return {};
    }

    void on_update(App&, const core::FrameTime&) override {}

    void wish(std::uint32_t area, Wish wish, float priority = 0.0f) {
        wishes[area] = AreaWish{wish, priority};
    }
    // Frames, until nothing more happens.
    void settle(App& app) {
        for (int frame = 0; frame < 20; ++frame) {
            app.assets().finish_background_loads();
            app.assets().update(1.0);
            level.update(Vec3{}, 0.1f);
        }
    }
};

void add(FakeState& state, const char* path, std::string_view text) {
    const auto view = std::as_bytes(std::span(text));
    state.assets[path] = {view.begin(), view.end()};
}

void run(FakeState& state, std::function<void(App&, LevelGame&)> play) {
    add(state, "level.toml", k_level);
    add(state, "cellar.toml", "[entities.cellar_table]\n[entities.cellar_lamp]\n");
    add(state, "hall.toml",
        "[entities.hall_table]\n[entities.hall_lamp]\nparent = \"hall_table\"\n");
    add(state, "yard.toml", "[entities.yard_table]\n");
    LevelGame game;
    game.play = [&](App& app) { play(app, game); };
    const core::Config config = core::Config::parse("").value();
    App app(std::make_unique<FakePlatform>(state), config);
    REQUIRE(app.run(game).has_value());
}

} // namespace

TEST_CASE("Level loads and unloads the areas its module asks for") {
    FakeState state;
    run(state, [](App& app, LevelGame& game) {
        Level& level = game.level;
        const Entity hero = game.world.create_entity("hero");
        REQUIRE(level.open("assets:/level.toml", game.world).has_value());
        CHECK(level.areas().size() == 3);
        CHECK(level.area_at(Vec3{15.0f, 1.0f, 1.0f}) == k_yard);
        CHECK(level.state("hall") == AreaState::Unloaded);

        game.wish(k_hall, Wish::Load, 1.0f);
        game.wish(k_yard, Wish::Load, 2.0f);
        level.update(Vec3{}, 0.1f);
        // One at a time, the highest first.
        CHECK(level.state("yard") == AreaState::Loading);
        CHECK(level.state("hall") == AreaState::Unloaded);
        game.settle(app);
        CHECK(level.is_ready("yard"));
        CHECK(level.is_ready("hall"));
        CHECK(level.state("cellar") == AreaState::Unloaded);
        CHECK(game.events == std::vector<std::string>{"+yard", "+hall"});
        const Entity lamp = game.world.find("hall_lamp");
        CHECK(game.world.registry().get<InArea>(lamp).area == k_hall);
        CHECK_FALSE(game.world.registry().all_of<InArea>(hero));

        // Keeping leaves it as it is, loaded or not.
        game.wish(k_hall, Wish::Keep);
        game.wish(k_cellar, Wish::Keep);
        game.settle(app);
        CHECK(level.is_ready("hall"));
        CHECK(level.state("cellar") == AreaState::Unloaded);

        // What the player carries out of the area stays.
        const Entity table = game.world.find("hall_table");
        const Entity taken = game.world.create_entity("key");
        game.world.registry().emplace<InArea>(taken, k_hall);
        game.world.registry().remove<InArea>(taken);
        game.wish(k_hall, Wish::Unload);
        game.settle(app);
        CHECK(level.state("hall") == AreaState::Unloaded);
        CHECK_FALSE(game.world.registry().valid(table));
        CHECK_FALSE(game.world.registry().valid(lamp));
        CHECK(game.world.registry().valid(taken));
        CHECK(game.world.registry().valid(hero));
        CHECK(game.events.back() == "-hall");

        level.close();
        CHECK(level.areas().empty());
        CHECK(game.world.find("yard_table") == k_no_entity);
        CHECK(game.world.registry().valid(hero));
    });
}

TEST_CASE("Level finishes loading at once behind a black screen") {
    FakeState state;
    run(state, [](App&, LevelGame& game) {
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        game.wish(k_hall, Wish::Load);
        game.wish(k_cellar, Wish::Load);
        game.level.update(Vec3{}, 0.0f);
        game.level.finish_loading();
        CHECK(game.level.is_ready("hall"));
        CHECK(game.level.is_ready("cellar"));
        CHECK_FALSE(game.level.is_ready("yard"));
    });
}

TEST_CASE("Level calls a load off when the player turns back") {
    FakeState state;
    run(state, [](App& app, LevelGame& game) {
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        game.wish(k_hall, Wish::Load);
        game.level.update(Vec3{}, 0.0f);
        CHECK(game.level.state("hall") == AreaState::Loading);
        game.wish(k_hall, Wish::Unload);
        game.level.update(Vec3{}, 0.0f);
        CHECK(game.level.state("hall") == AreaState::Unloaded);
        game.settle(app);
        CHECK(game.world.registry().view<Transform>().empty());
        CHECK(game.events.empty());
    });
}

TEST_CASE("Level keeps an area the game asks it to keep") {
    FakeState state;
    run(state, [](App& app, LevelGame& game) {
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        game.level.keep("cellar");
        game.settle(app);
        CHECK(game.level.is_ready("cellar"));
        game.level.keep("cellar", false);
        game.settle(app);
        CHECK(game.level.state("cellar") == AreaState::Unloaded);
        game.level.keep("nowhere");
        CHECK(game.level.state("nowhere") == AreaState::Unloaded);
    });
}

TEST_CASE("Level tries an area that failed again after the player has been away") {
    FakeState state;
    run(state, [&](App& app, LevelGame& game) {
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        add(state, "hall.toml", "[entities.hall_table.nothing]\n");
        game.wish(k_hall, Wish::Load);
        game.settle(app);
        CHECK(game.level.state("hall") == AreaState::Failed);
        // It doesn't wait for one that can't come.
        game.level.finish_loading();

        add(state, "hall.toml", "[entities.hall_table]\n");
        game.wish(k_hall, Wish::Unload);
        game.settle(app);
        game.wish(k_hall, Wish::Load);
        game.settle(app);
        CHECK(game.level.is_ready("hall"));
    });
}

TEST_CASE("Level loads an area again when its scene changes") {
    FakeState state;
    run(state, [&](App& app, LevelGame& game) {
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        game.wish(k_hall, Wish::Load);
        game.settle(app);
        add(state, "hall.toml", "[entities.hall_table]\n[entities.new_chair]\n");
        app.events().publish(ScenesChanged{{"assets:/hall.toml"}});
        game.settle(app);
        CHECK(game.level.is_ready("hall"));
        CHECK(game.world.find("new_chair") != k_no_entity);
        CHECK(game.world.find("hall_lamp") == k_no_entity);
    });
}

TEST_CASE("Level says what is wrong with its file") {
    FakeState state;
    run(state, [&](App&, LevelGame& game) {
        const auto refuses = [&](std::string_view text, const char* expected) {
            add(state, "bad.toml", text);
            const auto opened = game.level.open("assets:/bad.toml", game.world);
            REQUIRE_FALSE(opened.has_value());
            CAPTURE(opened.error().message);
            CHECK(opened.error().message.find(expected) != std::string::npos);
        };
        refuses("", "it has no areas");
        refuses("[areas.a]\nmin = [0, 0, 0]\nmax = [1, 1, 1]\n", "'scene' must be");
        refuses("[areas.a]\nscene = \"s\"\nmin = [0, 0, 0]\nmax = [1, 0, 1]\n", "min below max");
        refuses("[areas.a]\nscene = \"s\"\nmin = [0, 0]\nmax = [1, 1, 1]\n", "three numbers");
        refuses("[areas.a]\nscene = \"s\"\nmin = [0, 0, 0]\nmax = [1, 1, 1]\ndoors = [\"b\"]\n",
                "has a door to 'b'");
        refuses("[areas.a]\nscene = \"s\"\nmin = [0, 0, 0]\nmax = [1, 1, 1]\nfloor = 1\n",
                "unknown setting 'floor'");
        CHECK_FALSE(game.level.open("assets:/none.toml", game.world).has_value());
    });
}

namespace {

// Keeps values as the saved module does, without its text.
class FakeWorldState final : public world_state::WorldState {
public:
    void set(std::string_view key, world_state::Value value) override {
        m_values.insert_or_assign(std::string(key), std::move(value));
    }
    std::optional<world_state::Value> get(std::string_view key) const override {
        const auto found = m_values.find(std::string(key));
        return found == m_values.end() ? std::nullopt : std::optional(found->second);
    }
    void erase(std::string_view key) override {
        m_values.erase(std::string(key));
    }
    void clear() override {
        m_values.clear();
    }
    std::string write() const override {
        return std::to_string(m_values.size());
    }
    core::Result<void> read(std::string_view) override {
        return {};
    }

private:
    std::map<std::string, world_state::Value> m_values;
};

constexpr std::string_view k_store = R"(
[entities.yard_table]
[entities.crate.transform]
position = [1, 0, 0]
[entities.crate.remembered]
[entities.clock.transform]
position = [2, 0, 0]
[entities.clock.remembered]
place = false
[entities.key.remembered]
[entities.key_ring]
parent = "key"
[entities.string.tied]
to = "key"
[entities.string.remembered]
)";

struct Tied {
    Entity to = k_no_entity;
};

} // namespace

TEST_CASE("Level brings an area back as the player left it") {
    FakeState state;
    run(state, [&](App& app, LevelGame& game) {
        add(state, "yard.toml", k_store);
        WorldMemory memory;
        REQUIRE(memory.initialize(app, std::make_unique<FakeWorldState>()).has_value());
        app.scenes().register_component("tied", [](ComponentContext& context) {
            const Entity to = context.find(context.data.text("to").value());
            if (to == k_no_entity) {
                return core::Result<void>(scene_error("tied to nothing"));
            }
            context.world.registry().emplace<Tied>(context.entity, to);
            return core::Result<void>{};
        });
        game.level.remember_in(&memory);
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        Registry& registry = game.world.registry();
        const auto come_back = [&] {
            game.wish(k_yard, Wish::Unload);
            game.settle(app);
            REQUIRE(game.level.state("yard") == AreaState::Unloaded);
            game.wish(k_yard, Wish::Load);
            game.settle(app);
            REQUIRE(game.level.is_ready("yard"));
        };
        game.wish(k_yard, Wish::Load);
        game.settle(app);
        REQUIRE(game.level.is_ready("yard"));

        const Entity crate = game.world.find("crate");
        registry.get<Transform>(crate).position = Vec3{7.0f, 8.0f, 9.0f};
        registry.get<Transform>(crate).rotation = core::Quat{0.0f, 1.0f, 0.0f, 0.0f};
        registry.get<Transform>(game.world.find("clock")).position = Vec3{7.0f, 8.0f, 9.0f};
        memory.set(game.world, crate, "open", true);
        // Not remembered, so nothing is kept.
        memory.set(game.world, game.world.find("yard_table"), "open", true);
        come_back();
        const Entity again = game.world.find("crate");
        CHECK(again != crate);
        CHECK(registry.get<Transform>(again).position == Vec3{7.0f, 8.0f, 9.0f});
        CHECK(registry.get<Transform>(again).rotation == core::Quat{0.0f, 1.0f, 0.0f, 0.0f});
        CHECK(registry.get<WorldTransform>(again).matrix.columns[3].x == 7.0f);
        CHECK(registry.get<Transform>(game.world.find("clock")).position == Vec3{2.0f, 0.0f, 0.0f});
        CHECK(memory.is_set(game.world, again, "open"));
        CHECK_FALSE(memory.is_set(game.world, again, "locked"));
        CHECK_FALSE(memory.is_set(game.world, game.world.find("yard_table"), "open"));
        CHECK(game.world.find("key_ring") != k_no_entity);
        CHECK(registry.all_of<Tied>(game.world.find("string")));

        // Taken: it is gone with its child, and what was tied to it is there without.
        game.world.destroy_entity(game.world.find("key"));
        come_back();
        CHECK(game.world.find("key") == k_no_entity);
        CHECK(game.world.find("key_ring") == k_no_entity);
        REQUIRE(game.world.find("string") != k_no_entity);
        CHECK_FALSE(registry.all_of<Tied>(game.world.find("string")));

        // Carried away: it stays with the player, and doesn't come back.
        const Entity carried = game.world.find("crate");
        registry.remove<InArea>(carried);
        game.level.note_places();
        come_back();
        CHECK(registry.valid(carried));
        CHECK(game.world.find("crate") == carried);
        game.world.destroy_entity(carried);

        // A new game.
        game.level.close();
        memory.clear();
        REQUIRE(game.level.open("assets:/level.toml", game.world).has_value());
        game.wish(k_yard, Wish::Load);
        game.settle(app);
        CHECK(game.world.find("key") != k_no_entity);
        CHECK(registry.get<Transform>(game.world.find("crate")).position == Vec3{1.0f, 0.0f, 0.0f});
        // The game's own values have no entity.
        memory.set("chapter", std::int64_t{2});
        CHECK((memory.get("chapter") == world_state::Value{std::int64_t{2}}));
        game.level.close();
        game.level.remember_in(nullptr);
    });
}

TEST_CASE("Level forgets the entities of a world that is gone, not what it remembers") {
    FakeState state;
    run(state, [&](App& app, LevelGame& game) {
        add(state, "yard.toml", "[entities.yard_table]\n[entities.yard_table.remembered]\n");
        WorldMemory memory;
        REQUIRE(memory.initialize(app, std::make_unique<FakeWorldState>()).has_value());
        game.level.remember_in(&memory);
        const auto load = [&](World& world) {
            REQUIRE(game.level.open("assets:/level.toml", world).has_value());
            game.wish(k_yard, Wish::Load);
            game.settle(app);
            REQUIRE(game.level.is_ready("yard"));
        };
        auto first = std::make_unique<World>();
        load(*first);
        first.reset();
        load(game.world);
        game.level.note_places();
        game.level.close();
        load(game.world);
        CHECK(game.world.find("yard_table") != k_no_entity);
        game.level.close();
        game.level.remember_in(nullptr);
    });
}

TEST_CASE("Level says what is wrong with its openings") {
    FakeState state;
    run(state, [&](App& app, LevelGame& game) {
        const auto opens = [&](std::string_view opening) {
            add(state, "other.toml", std::string(k_level) + std::string(opening));
            return game.level.open("assets:/other.toml", game.world).has_value();
        };
        CHECK(opens(
            "[openings.a]\nbetween = [\"hall\", \"yard\"]\nmin = [10, 0, 1]\nmax = [10, 2, 2]"));
        CHECK_FALSE(
            opens("[openings.a]\nbetween = [\"hall\"]\nmin = [10, 0, 1]\nmax = [10, 2, 2]"));
        CHECK_FALSE(opens(
            "[openings.a]\nbetween = [\"hall\", \"attic\"]\nmin = [10, 0, 1]\nmax = [10, 2, 2]"));
        CHECK_FALSE(opens(
            "[openings.a]\nbetween = [\"hall\", \"yard\"]\nmin = [10, 3, 1]\nmax = [10, 2, 2]"));
        CHECK_FALSE(opens("[openings.a]\nbetween = [\"hall\", \"yard\"]\nmin = [10, 0, 1]"));
        CHECK_FALSE(opens("[openings.a]\nbetween = [\"hall\", \"yard\"]\nmin = [10, 0, 1]\nmax = "
                          "[10, 2, 2]\nopen = true"));
        app.request_quit();
    });
}
