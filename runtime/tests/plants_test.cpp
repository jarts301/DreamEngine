#include "dream/runtime/plants.h"

#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"
#include "test_models.h"

#include <doctest/doctest.h>

#include <array>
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

struct Asked {
    std::vector<vegetation::Planting> plantings;
    // The boxes to keep free, copied, and what the ground said of the places looked at.
    std::vector<core::Aabb> keep_off;
    std::vector<Vec3> look_at{{0.25f, 0.0f, 0.0f}, {-0.25f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f}};
    std::vector<std::optional<vegetation::Ground::Spot>> spots;
    bool fails = false;
};

// Two plants, always the same.
class TwoPlants final : public vegetation::Vegetation {
public:
    explicit TwoPlants(Asked& asked) : m_asked(asked) {}
    core::Result<vegetation::Grown> grow(const vegetation::Planting& planting,
                                         const vegetation::Ground& ground) override {
        m_asked.plantings.push_back(planting);
        m_asked.keep_off.assign(planting.keep_off.begin(), planting.keep_off.end());
        m_asked.spots.clear();
        for (const Vec3 place : m_asked.look_at) {
            m_asked.spots.push_back(ground.at(place.x, place.z));
        }
        if (m_asked.fails) {
            return core::Error{core::ErrorCode::InvalidArgument, "nothing grows here"};
        }
        vegetation::Grown grown;
        grown.plants = {{.position = {0.0f, 0.0f, 0.0f}, .scale = 2.0f, .shade = 0.5f},
                        {.position = {1.0f, 0.0f, 0.0f}, .scale = 1.0f}};
        grown.cells = {{.first = 0,
                        .count = 2,
                        .around = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
                        .smallest = 1.0f,
                        .largest = 2.0f}};
        return grown;
    }

private:
    Asked& m_asked;
};

struct Fixture {
    FakeState state;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;
    core::Config config;
    App app{std::make_unique<FakePlatform>(state), config,
            std::make_unique<FakeDevice>(device_state)};
    Renderer renderer;
    Asked asked;
    runtime::Vegetation vegetation;
    std::unique_ptr<World> world = std::make_unique<World>();

    Fixture() {
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        state.assets["models/triangle.glb"] =
            make_glb(model_json(R"({"mesh":0})", k_attributes), triangle_binary());
        REQUIRE(
            renderer.initialize(app, std::make_unique<FakeRenderer>(renderer_state)).has_value());
        REQUIRE(vegetation.initialize(app, std::make_unique<TwoPlants>(asked)).has_value());
    }

    void load(std::string_view scene) {
        auto loaded = app.scenes().parse(scene);
        REQUIRE_MESSAGE(loaded.has_value(), loaded.error().message);
        world = std::move(loaded).value();
        world->update_transforms();
    }
    bool refuses(std::string_view settings) {
        const std::string scene =
            "[entities.grass.plants]\nmodel = \"assets:/models/triangle.glb\"\n" +
            std::string(settings);
        return !app.scenes().parse(scene).has_value();
    }
    FakeFrame draw() {
        rhi::CommandList* const commands = app.device()->begin_frame().value();
        renderer.render(*world, *commands, {800, 600});
        REQUIRE(app.device()->end_frame().has_value());
        return renderer_state.frames.back();
    }
};

constexpr std::string_view k_camera = "[entities.camera.transform]\nposition = [0.0, 0.0, 5.0]\n"
                                      "[entities.camera.camera]\n";

} // namespace

TEST_CASE("a scene's plants are grown once, with their settings") {
    Fixture game;
    game.load(R"([entities.grass.transform]
position = [3.0, 1.0, 2.0]
rotation = [0.0, 90.0, 0.0]
[entities.grass.plants]
model = "assets:/models/triangle.glb"
size = [8.0, 6.0]
spacing = 0.5
scale = [0.5, 1.5]
steepest = 30.0
bare = 0.25
seed = 9
)");
    game.vegetation.update(*game.world);
    game.vegetation.update(*game.world);
    REQUIRE(game.asked.plantings.size() == 1);
    const vegetation::Planting& planting = game.asked.plantings[0];
    CHECK(planting.middle == Vec3{3.0f, 1.0f, 2.0f});
    CHECK(planting.half_size.x == Approx(4.0f));
    CHECK(planting.half_size.y == Approx(3.0f));
    CHECK(planting.turn == Approx(core::radians(90.0f)));
    CHECK(planting.steepest == Approx(core::radians(30.0f)));
    CHECK(planting.largest == Approx(1.5f));
    CHECK(planting.seed == 9);
    CHECK(game.vegetation.count() == 2);
    // Without ground of its own, it is as high as the entity everywhere.
    REQUIRE(game.asked.spots[2].has_value());
    CHECK(game.asked.spots[2]->height == Approx(1.0f));

    runtime::Vegetation::grow_again(*game.world);
    game.vegetation.update(*game.world);
    CHECK(game.asked.plantings.size() == 2);
}

TEST_CASE("plants stand on the models of the entities they name") {
    Fixture game;
    // The triangle stands on its lower side, so laid on its back it faces up.
    game.load(R"([entities.hill.transform]
position = [0.0, 2.0, 0.0]
rotation = [-90.0, 0.0, 0.0]
scale = [4.0, 4.0, 4.0]
[entities.hill.mesh]
model = "assets:/models/triangle.glb"
[entities.house.transform]
position = [7.0, 0.0, 0.0]
[entities.house.mesh]
model = "assets:/models/triangle.glb"
[entities.grass.plants]
model = "assets:/models/triangle.glb"
ground = ["hill", "nothing"]
keep_off = ["house"]
)");
    game.asked.look_at = {{0.5f, 0.0f, -0.5f}, {50.0f, 0.0f, 0.0f}};
    game.vegetation.update(*game.world);
    REQUIRE(game.asked.spots[0].has_value());
    CHECK(game.asked.spots[0]->height == Approx(2.0f));
    CHECK(game.asked.spots[0]->normal.y == Approx(1.0f));
    CHECK_FALSE(game.asked.spots[1].has_value());
    REQUIRE(game.asked.keep_off.size() == 1);
    CHECK(game.asked.keep_off[0].min.x >= 6.0f);
}

TEST_CASE("plants that can't grow leave the scene as it is") {
    Fixture game;
    game.asked.fails = true;
    game.load("[entities.grass.plants]\nmodel = \"assets:/models/triangle.glb\"\n");
    game.vegetation.update(*game.world);
    game.vegetation.update(*game.world);
    CHECK(game.asked.plantings.size() == 1);
    CHECK(game.vegetation.count() == 0);
}

TEST_CASE("a renderer that draws crowds is given plants as one, in memory of the device") {
    Fixture game;
    game.renderer_state.draws_crowds = true;
    game.device_state.computes = true;
    game.load(std::string(k_camera) +
              "[entities.grass.plants]\nmodel = \"assets:/models/triangle.glb\"\n"
              "tint = [0.5, 1.0, 1.0]\nreach = 30.0\nshadow_reach = 0.0\n");
    game.vegetation.update(*game.world);
    CHECK(game.device_state.storage_buffers == 1);
    const FakeFrame frame = game.draw();
    CHECK(frame.meshes.empty());
    REQUIRE(frame.crowds.size() == 1);
    const renderer::Crowd& crowd = frame.crowds[0].crowd;
    CHECK(crowd.reach == Approx(30.0f));
    CHECK_FALSE(crowd.mesh.casts_shadows);
    CHECK(crowd.mesh.index_count == 3);
    CHECK(crowd.mesh.material.base_color.x == Approx(0.25f));
    REQUIRE(frame.crowds[0].cells.size() == 1);
    const renderer::CrowdCell& cell = frame.crowds[0].cells[0];
    CHECK(cell.count == 2);
    // Room for the model at its largest.
    CHECK(cell.bounds.max.x > 1.9f);
    CHECK(cell.bounds.min.y < -0.9f);
}

TEST_CASE("another renderer draws the plants in reach one by one, darker where they are shaded") {
    Fixture game;
    game.load(std::string(k_camera) +
              "[entities.grass.plants]\nmodel = \"assets:/models/triangle.glb\"\n");
    game.vegetation.update(*game.world);
    const FakeFrame frame = game.draw();
    CHECK(frame.crowds.empty());
    REQUIRE(frame.meshes.size() == 2);
    CHECK(frame.meshes[0].model.columns[0].x == Approx(2.0f));
    CHECK(frame.meshes[0].material.base_color.x == Approx(0.25f));
    CHECK(frame.meshes[1].model.columns[3].x == Approx(1.0f));
    CHECK(game.renderer.last_plant_count() == 2);

    for (const auto [entity, plants] : game.world->registry().view<Plants>().each()) {
        plants.reach = 3.0f;
    }
    CHECK(game.draw().meshes.empty());
}

TEST_CASE("plants' mistakes in a scene fail its loading") {
    Fixture game;
    CHECK(game.refuses("spacing = 0.0\n"));
    CHECK(game.refuses("scale = [2.0, 1.0]\n"));
    CHECK(game.refuses("tilt = 2.0\n"));
    CHECK(game.refuses("steepest = 120.0\n"));
    CHECK(game.refuses("reach = 0.0\n"));
    CHECK(game.refuses("height = 1.0\n"));
    CHECK(game.refuses("ground = \"hill\"\n"));
    CHECK_FALSE(game.refuses("bare = 1.0\n"));
}
