#include "dream/runtime/skies.h"

#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_device.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <utility>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

struct Counts {
    std::atomic<int> looks{0};
    int airs = 0;
    sky::Air air;
};

// As bright as the sun is high, twice that toward -Z, and a sunlight of a color of its own.
class PlainSky final : public sky::Sky {
public:
    explicit PlainSky(Counts& counts) : m_counts(counts) {}
    void look(Vec3 to_sun, std::span<const Vec3> directions, std::span<Vec3> light) const override {
        // A sky is looked at in parts, from several threads. Only the first begins straight up.
        if (directions.front().y > 0.9999f) {
            ++m_counts.looks;
        }
        for (std::size_t index = 0; index < light.size(); ++index) {
            const float much = directions[index].z < 0.0f ? 2.0f : 1.0f;
            light[index] = Vec3{1.0f, 1.0f, 1.0f} * (std::max(to_sun.y, 0.0f) * much);
        }
    }
    [[nodiscard]] Vec3 sunlight(Vec3 /*to_sun*/) const override {
        return {1.0f, 0.5f, 0.25f};
    }

private:
    Counts& m_counts;
};

class PlainSkies final : public sky::Skies {
public:
    explicit PlainSkies(Counts& counts) : m_counts(counts) {}
    core::Result<std::unique_ptr<sky::Sky>> create(const sky::Air& air) override {
        ++m_counts.airs;
        m_counts.air = air;
        return std::unique_ptr<sky::Sky>{std::make_unique<PlainSky>(m_counts)};
    }

private:
    Counts& m_counts;
};

struct Fixture {
    FakeState state;
    FakeDeviceState device_state;
    core::Config config;
    Counts counts;
    App app{std::make_unique<FakePlatform>(state), config,
            std::make_unique<FakeDevice>(device_state)};
    Skies skies;
    World world;
    Entity sky = world.registry().create();
    Entity sun = world.registry().create();

    Fixture() {
        REQUIRE(skies.initialize(app, std::make_unique<PlainSkies>(counts)).has_value());
        world.registry().emplace<Sky>(sky);
        world.registry().emplace<DirectionalLight>(sun).direction = Vec3{0.0f, -1.0f, 0.0f};
        light().intensity = 2.0f;
    }

    DirectionalLight& light() {
        return world.registry().get<DirectionalLight>(sun);
    }
    EnvironmentLight& environment() {
        return world.registry().get<EnvironmentLight>(sky);
    }
    // Updates until so many skies were made.
    void until(int made) {
        for (int turn = 0; turn < 2000 && skies.made() < made; ++turn) {
            skies.update(world);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(skies.made() == made);
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "A sky lights the scene, and gives the sun its color and its disc") {
    skies.update(world);
    CHECK(skies.made() == 1);
    CHECK(environment().map);
    CHECK(environment().intensity == Approx(2.0f));
    CHECK(environment().sun.toward.y == Approx(1.0f));
    CHECK(environment().sun.radius == Approx(0.00463f).epsilon(0.01));
    CHECK(environment().sun.light.x > 100.0f);
    CHECK(light().color.y == Approx(0.5f));
    CHECK(light().intensity == Approx(2.0f));

    // The strength and the disc follow at once, with no new sky.
    world.registry().get<Sky>(sky).brightness = 0.5f;
    light().intensity = 1.0f;
    skies.update(world);
    CHECK(environment().intensity == Approx(0.5f));
    CHECK(counts.looks == 1);
}

TEST_CASE_FIXTURE(Fixture, "A sky is made again when the sun moves, while the old one shows") {
    skies.update(world);
    const AssetRef<EnvironmentAsset> before = environment().map;
    light().direction = Vec3{0.0005f, -1.0f, 0.0f};
    skies.update(world);
    CHECK(counts.looks == 1);

    light().direction = Vec3{1.0f, -1.0f, 0.0f};
    skies.update(world);
    CHECK(environment().map == before);
    CHECK(environment().sun.toward.y == Approx(0.7071f));
    until(2);
    CHECK_FALSE(environment().map == before);
    CHECK(counts.airs == 1);

    // Other air is another sky.
    world.registry().get<Sky>(sky).haze = 4.0f;
    until(3);
    CHECK(counts.airs == 2);
    CHECK(counts.air.haze == Approx(4.0f));
}

TEST_CASE_FIXTURE(Fixture, "Another world's sky is there at once") {
    skies.update(world);
    World other;
    const Entity there = other.registry().create();
    other.registry().emplace<Sky>(there).sun_direction = Vec3{0.0f, -1.0f, 1.0f};
    skies.update(other);
    CHECK(skies.made() == 2);
    CHECK(other.registry().get<EnvironmentLight>(there).map);
    // Without a light, the sky is as bright as with one of 1.
    CHECK(other.registry().get<EnvironmentLight>(there).intensity == Approx(1.0f));
}

TEST_CASE_FIXTURE(Fixture, "A sun of the sky's own leaves the light alone") {
    world.registry().get<Sky>(sky).sun_direction = Vec3{0.0f, 1.0f, 0.0f};
    light().color = Vec3{0.1f, 0.2f, 0.3f};
    skies.update(world);
    CHECK(light().color.y == Approx(0.2f));
    CHECK(environment().sun.toward.y == Approx(-1.0f));
}

TEST_CASE_FIXTURE(Fixture, "A sky can give the fog the horizon's colors") {
    const Entity mist = world.registry().create();
    world.registry().emplace<Fog>(mist).color = Vec3{0.0f, 0.0f, 0.0f};
    light().direction = Vec3{0.0f, -1.0f, 1.0f}; // The sun is toward -Z, the bright half.
    skies.update(world);
    CHECK(world.registry().get<Fog>(mist).color.x == 0.0f);

    world.registry().get<Sky>(sky).tints_fog = true;
    skies.update(world);
    // Half the horizon at the sun's height, and half at twice that, by the light's 2.
    const Fog& fog = world.registry().get<Fog>(mist);
    CHECK(fog.color.x == Approx(0.7071f * 1.5f * 2.0f).epsilon(0.01));
    CHECK(fog.sun_color.x == Approx(0.7071f * 0.5f * 2.0f).epsilon(0.01));
}

TEST_CASE_FIXTURE(Fixture, "Scene files write a sky, and its mistakes are told") {
    auto made = app.scenes().parse(R"(
[entities.above.sky]
haze = 3.0
ground = [0.1, 0.2, 0.3]
altitude = 500.0
brightness = 0.8
night = [0.0, 0.01, 0.02]
sun_size = 1.0
sun_direction = [0.0, -1.0, -1.0]
tints_fog = true
)");
    REQUIRE(made.has_value());
    const World& scene = *made.value();
    const Sky& read = scene.registry().get<const Sky>(scene.find("above"));
    CHECK(read.haze == Approx(3.0f));
    CHECK(read.ground.y == Approx(0.2f));
    CHECK(read.altitude == Approx(500.0f));
    CHECK(read.brightness == Approx(0.8f));
    CHECK(read.night.z == Approx(0.02f));
    CHECK(read.sun_size == Approx(1.0f));
    REQUIRE(read.sun_direction.has_value());
    CHECK(read.tints_fog);

    for (const char* mistake : {"haze = -1.0", "ground = [2.0, 0.0, 0.0]", "brightness = -1.0",
                                "night = [-1.0, 0.0, 0.0]", "sun_size = 100.0",
                                "sun_direction = [0.0, 0.0, 0.0]", "clouds = true"}) {
        CAPTURE(mistake);
        CHECK_FALSE(
            app.scenes().parse(std::string("[entities.above.sky]\n") + mistake + "\n").has_value());
    }
}

TEST_CASE("Skies needs a module") {
    FakeState state;
    FakeDeviceState device_state;
    const core::Config config;
    App app(std::make_unique<FakePlatform>(state), config,
            std::make_unique<FakeDevice>(device_state));
    Skies skies;
    CHECK_FALSE(skies.initialize(app, nullptr).has_value());
    World world;
    skies.update(world);
    CHECK(skies.made() == 0);
}
