#include "dream/runtime/water.h"

#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

// One wave, as high as the weather says.
class OneWave final : public water::Waves {
public:
    explicit OneWave(std::vector<water::Weather>& asked) : m_asked(asked) {}
    core::Result<std::vector<water::Wave>> raise(const water::Weather& weather) override {
        m_asked.push_back(weather);
        return std::vector<water::Wave>{
            {.way = weather.way, .length = weather.longest, .height = weather.height * 0.5f}};
    }

private:
    std::vector<water::Weather>& m_asked;
};

struct Fixture {
    FakeState state;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;
    core::Config config;
    App app{std::make_unique<FakePlatform>(state), config,
            std::make_unique<FakeDevice>(device_state)};
    Renderer renderer;
    std::vector<water::Weather> asked;
    Waters waters;
    std::unique_ptr<World> world;

    Fixture() {
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        REQUIRE(
            renderer.initialize(app, std::make_unique<FakeRenderer>(renderer_state)).has_value());
        REQUIRE(waters.initialize(app, std::make_unique<OneWave>(asked)).has_value());
    }

    void load(std::string_view scene) {
        auto loaded = app.scenes().parse(scene);
        REQUIRE_MESSAGE(loaded.has_value(), loaded.error().message);
        world = std::move(loaded).value();
        world->update_transforms();
    }
    bool refuses(std::string_view scene) {
        return !app.scenes().parse(scene).has_value();
    }
    FakeFrame draw() {
        rhi::CommandList* const commands = app.device()->begin_frame().value();
        renderer.render(*world, *commands, {800, 600});
        REQUIRE(app.device()->end_frame().has_value());
        return renderer_state.frames.back();
    }
};

constexpr std::string_view k_lake = R"([entities.camera.transform]
position = [0.0, 4.0, 5.0]
[entities.camera.camera]
[entities.lake.transform]
position = [10.0, 1.0, 0.0]
rotation = [0.0, 90.0, 0.0]
[entities.lake.water]
size = [40.0, 10.0]
waves = 0.4
wave_length = 8.0
)";

} // namespace

TEST_CASE("the wind raises a water's waves, unless it doesn't follow it") {
    Fixture game;
    game.load(std::string(k_lake) + "[entities.breeze.wind]\ndirection = [0.0, 0.0, 1.0]\n"
                                    "strength = 2.0\n[entities.pond.water]\nwaves = 0.1\n"
                                    "follows_wind = false\ndirection = [-1.0, 0.0, 0.0]\n");
    game.waters.update(*game.world, 0.0);
    REQUIRE(game.asked.size() == 2);
    const bool lake_first = game.asked[0].longest > 7.0f;
    const water::Weather& lake = game.asked[lake_first ? 0 : 1];
    const water::Weather& pond = game.asked[lake_first ? 1 : 0];
    CHECK(lake.way.y == Approx(1.0f));
    CHECK(lake.height == Approx(0.8f));
    CHECK(pond.way.x == Approx(-1.0f));
    CHECK(pond.height == Approx(0.1f));
}

TEST_CASE("the water is found over and under places inside of it") {
    Fixture game;
    game.load(k_lake);
    game.waters.update(*game.world, 0.0);
    // Turned, it is long along Z. At the world's x = 0, 8 and 16 there are crests.
    const auto crest = Waters::at(*game.world, {8.0f, 0.0f, 15.0f});
    REQUIRE(crest.has_value());
    CHECK(crest->height > 1.2f);
    CHECK(crest->normal.y == Approx(1.0f));
    CHECK(crest->depth == Approx(crest->height));
    const auto trough = Waters::at(*game.world, {12.0f, 3.0f, -15.0f});
    REQUIRE(trough.has_value());
    CHECK(trough->height < 0.85f);
    CHECK(trough->depth < 0.0f);
    CHECK_FALSE(Waters::at(*game.world, {25.0f, 0.0f, 0.0f}).has_value());
    CHECK_FALSE(Waters::at(*game.world, {10.0f, 0.0f, 21.0f}).has_value());

    for (const auto [entity, water] : game.world->registry().view<Water>().each()) {
        water.round = true;
    }
    CHECK(Waters::at(*game.world, {10.0f, 0.0f, 19.0f}).has_value());
    CHECK_FALSE(Waters::at(*game.world, {14.0f, 0.0f, 15.0f}).has_value());
}

TEST_CASE("what floats takes the water's height and tilt, and keeps its place and turn") {
    Fixture game;
    game.load(std::string(k_lake) + "[entities.boat.transform]\nposition = [10.0, -7.0, 2.0]\n"
                                    "rotation = [20.0, 60.0, 0.0]\n[entities.boat.floats]\n"
                                    "over = 0.25\nsize = [0.5, 0.5]\n"
                                    "[entities.shore.transform]\nposition = [90.0, 5.0, 0.0]\n"
                                    "[entities.shore.floats]\n");
    const auto& boat = game.world->registry().get<Transform>(game.world->find("boat"));
    game.waters.update(*game.world, 0.0, false);
    CHECK(boat.position.y == -7.0f);
    game.waters.update(*game.world, 0.0);
    const auto spot = Waters::at(*game.world, {10.0f, 0.0f, 2.0f});
    REQUIRE(spot.has_value());
    CHECK(boat.position.x == Approx(10.0f));
    CHECK(boat.position.y == Approx(spot->height + 0.25f).epsilon(0.02));
    const Vec3 up = core::rotate(boat.rotation, Vec3{0.0f, 1.0f, 0.0f});
    CHECK(core::dot(up, spot->normal) > 0.999f);
    CHECK(up.y < 0.999f);
    const Vec3 forward = core::rotate(boat.rotation, Vec3{0.0f, 0.0f, 1.0f});
    CHECK(std::atan2(forward.x, forward.z) == Approx(core::radians(60.0f)).epsilon(0.03));
    // What is over no water stays.
    CHECK(game.world->registry().get<Transform>(game.world->find("shore")).position.y ==
          Approx(5.0f));
}

TEST_CASE("water keeps the same height after days") {
    Fixture game;
    game.load(k_lake);
    game.renderer_state.draws_water = true;
    const double period = water::k_full_turn / water::turn_rate(8.0f);
    game.waters.update(*game.world, 0.0);
    const float first = Waters::at(*game.world, {9.0f, 0.0f, 0.0f})->height;
    game.waters.update(*game.world, period * 100000.0);
    CHECK(Waters::at(*game.world, {9.0f, 0.0f, 0.0f})->height == Approx(first).epsilon(0.02));
}

TEST_CASE("a renderer that draws water is given its waves, and another a flat mesh") {
    Fixture game;
    game.load(k_lake);
    game.waters.update(*game.world, 0.0);
    FakeFrame frame = game.draw();
    CHECK(frame.water.empty());
    REQUIRE(frame.meshes.size() == 1);
    CHECK(frame.meshes[0].index_count == 6);
    CHECK(frame.meshes[0].material.alpha_mode == renderer::AlphaMode::Blend);

    game.renderer_state.draws_water = true;
    frame = game.draw();
    CHECK(frame.meshes.empty());
    REQUIRE(frame.water.size() == 1);
    const renderer::WaterSurface& surface = frame.water[0];
    CHECK(surface.half_size.x == Approx(20.0f));
    CHECK(surface.to_world.columns[3].y == Approx(1.0f));
    CHECK(surface.waves[0].x == Approx(water::k_full_turn / 8.0f));
    CHECK(surface.waves[0].w == Approx(0.2f));
    CHECK(surface.waves[1].w == 0.0f);
    CHECK(surface.ripples > 0.0f);
}

TEST_CASE("water's mistakes in a scene fail its loading") {
    Fixture game;
    CHECK(game.refuses("[entities.lake.water]\nsize = [0.0, 1.0]\n"));
    CHECK(game.refuses("[entities.lake.water]\nclarity = 0.0\n"));
    CHECK(game.refuses("[entities.lake.water]\nwaves = -1.0\n"));
    CHECK(game.refuses("[entities.lake.water]\nroughness = 2.0\n"));
    CHECK(game.refuses("[entities.lake.water]\ndepth = 2.0\n"));
    CHECK(game.refuses("[entities.boat.floats]\nsize = [0.0, 1.0]\n"));
    CHECK_FALSE(game.refuses("[entities.lake.water]\n[entities.boat.floats]\n"));
}
