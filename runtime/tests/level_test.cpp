#include "dream/runtime/level.h"

#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <memory>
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
