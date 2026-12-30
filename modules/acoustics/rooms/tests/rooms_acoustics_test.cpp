#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/acoustics/acoustics.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <array>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_acoustics_rooms(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::acoustics;
using core::Vec3;

core::Result<core::CreatedModule<Acoustics>> create(std::string_view settings = "") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_acoustics_rooms(registry).has_value());
    const std::vector<std::string> preference{"rooms"};
    return registry.create<Acoustics>(preference, core::Config::parse(settings).value());
}

struct Open final : Walls {
    bool open = true;
    bool clear(Vec3, Vec3) override {
        return open;
    }
};

// Three rooms of 10 m along X, with a door in the middle of each wall between them. The third
// echoes for long.
struct House {
    std::unique_ptr<Acoustics> acoustics = std::move(create().value().instance);
    std::vector<Room> rooms{
        {.bounds = {{0.0f, 0.0f, 0.0f}, {10.0f, 3.0f, 10.0f}}, .echo = 0.2f, .seconds = 0.5f},
        {.bounds = {{10.0f, 0.0f, 0.0f}, {20.0f, 3.0f, 10.0f}}, .echo = 0.2f, .seconds = 0.5f},
        {.bounds = {{20.0f, 0.0f, 0.0f}, {30.0f, 3.0f, 10.0f}}, .echo = 0.8f, .seconds = 4.0f}};
    std::vector<Opening> openings{
        {.from = 0, .to = 1, .bounds = {{9.9f, 0.0f, 4.5f}, {10.1f, 2.0f, 5.5f}}},
        {.from = 1, .to = 2, .bounds = {{19.9f, 0.0f, 4.5f}, {20.1f, 2.0f, 5.5f}}}};
    Open walls;
    Echo echo;

    Heard hear(Vec3 listener, Vec3 source, float seconds = 0.0f, std::uint64_t id = 0) {
        static std::uint64_t next = 1000;
        acoustics->set_rooms(rooms, openings);
        const std::array<Source, 1> sources{
            Source{.id = id != 0 ? id : ++next, .position = source}};
        std::array<Heard, 1> heard;
        echo = acoustics->update(seconds, listener, sources, heard, walls);
        return heard[0];
    }
};

} // namespace

TEST_CASE("A sound in the same room is heard as it is, with the room's echo") {
    House house;
    const Heard heard = house.hear({22.0f, 1.5f, 5.0f}, {28.0f, 1.5f, 5.0f});
    CHECK(heard.position == Vec3{28.0f, 1.5f, 5.0f});
    CHECK(heard.volume == 1.0f);
    CHECK(heard.low_pass == 0.0f);
    CHECK(heard.echo > 0.4f);
    CHECK(house.echo.seconds == 4.0f);
    // More of it the farther it is.
    CHECK(house.hear({22.0f, 1.5f, 5.0f}, {23.0f, 1.5f, 5.0f}).echo < heard.echo);

    house.walls.open = false;
    const Heard behind = house.hear({22.0f, 1.5f, 5.0f}, {28.0f, 1.5f, 5.0f});
    CHECK(behind.volume < 1.0f);
    CHECK(behind.low_pass > 1000.0f);
}

TEST_CASE("Outside is a place without an echo") {
    House house;
    const Heard heard = house.hear({-5.0f, 1.5f, 5.0f}, {-9.0f, 1.5f, 5.0f});
    CHECK(heard.volume == 1.0f);
    CHECK(heard.echo == 0.0f);
}

TEST_CASE("A sound from another room comes through the door, as far as its way") {
    House house;
    const Vec3 ear{5.0f, 1.5f, 1.0f};
    const Vec3 radio{15.0f, 1.5f, 1.0f};
    const Heard heard = house.hear(ear, radio);
    // Toward the door, rather than the radio straight behind the wall.
    const Vec3 way = heard.position - ear;
    CHECK(way.z > 2.0f);
    CHECK(core::length(way) > 11.5f);
    CHECK(core::length(way) < 13.5f);
    CHECK(heard.volume > 0.5f);
    CHECK(heard.volume < 1.0f);
    CHECK(heard.low_pass > 1000.0f);

    // Straight through an open door, it is nearly as if there were no wall.
    const Heard straight = house.hear({7.0f, 1.5f, 5.0f}, {13.0f, 1.5f, 5.0f});
    CHECK(core::length(straight.position - Vec3{13.0f, 1.5f, 5.0f}) < 0.1f);
    CHECK(straight.volume > 0.95f);
    CHECK((straight.low_pass == 0.0f || straight.low_pass > 12000.0f));
}

TEST_CASE("A door that closes muffles what is behind it") {
    House house;
    const Vec3 ear{7.0f, 1.5f, 5.0f};
    const Vec3 radio{13.0f, 1.5f, 5.0f};
    float volume = 1.1f;
    float tone = 20000.0f;
    for (const float open : {1.0f, 0.6f, 0.3f, 0.0f}) {
        house.openings[0].open = open;
        const Heard heard = house.hear(ear, radio);
        CHECK(heard.volume < volume);
        volume = heard.volume;
        const float now = heard.low_pass == 0.0f ? 19000.0f : heard.low_pass;
        CHECK(now < tone);
        tone = now;
    }
    CHECK(tone < 500.0f);
    CHECK(volume > 0.1f);
}

TEST_CASE("Sounds go through several rooms, around whatever is shorter") {
    House house;
    const Vec3 ear{5.0f, 1.5f, 5.0f};
    const Vec3 far_radio{25.0f, 1.5f, 5.0f};
    const Heard two = house.hear(ear, far_radio);
    CHECK(two.volume > 0.9f);
    CHECK(core::length(two.position - far_radio) < 0.3f);
    // It brings the echo of where it is.
    CHECK(two.echo == doctest::Approx(0.8f));

    // A corridor around the back of the closed one.
    house.openings[0].open = 0.0f;
    house.rooms.push_back({.bounds = {{0.0f, 0.0f, 10.0f}, {20.0f, 3.0f, 12.0f}}});
    house.openings.push_back(
        {.from = 0, .to = 3, .bounds = {{4.5f, 0.0f, 9.9f}, {5.5f, 2.0f, 10.1f}}});
    house.openings.push_back(
        {.from = 3, .to = 1, .bounds = {{14.5f, 0.0f, 9.9f}, {15.5f, 2.0f, 10.1f}}});
    const Heard around = house.hear(ear, {15.0f, 1.5f, 5.0f});
    CHECK(around.position.z > 10.0f);
    CHECK(around.volume > 0.25f);
}

TEST_CASE("Without a way, or with a very long one, a sound comes through the wall") {
    House house;
    house.openings.clear();
    const Vec3 radio{11.0f, 1.5f, 1.0f};
    const Heard heard = house.hear({9.0f, 1.5f, 1.0f}, radio);
    CHECK(heard.position == radio);
    CHECK(heard.volume == doctest::Approx(0.12f));
    CHECK(heard.low_pass == doctest::Approx(450.0f));

    House other;
    other.openings[0].bounds = {{9.9f, 0.0f, 400.0f}, {10.1f, 2.0f, 401.0f}};
    CHECK(other.hear({9.0f, 1.5f, 1.0f}, radio).position == radio);
}

TEST_CASE("The smallest room counts, and openings of unknown rooms don't") {
    House house;
    house.rooms.push_back(
        {.bounds = {{1.0f, 0.0f, 1.0f}, {2.0f, 3.0f, 2.0f}}, .echo = 0.0f, .seconds = 0.2f});
    house.openings.push_back({.from = 0, .to = 77, .bounds = {}});
    house.hear({1.5f, 1.5f, 1.5f}, {1.6f, 1.5f, 1.5f});
    CHECK(house.echo.seconds == 0.2f);
    CHECK(house.hear({1.5f, 1.5f, 1.5f}, {5.0f, 1.5f, 5.0f}).volume < 0.2f);
}

TEST_CASE("What changes does so over a moment, and a new sound starts where it is") {
    House house;
    const Vec3 ear{7.0f, 1.5f, 5.0f};
    const Vec3 radio{13.0f, 1.5f, 5.0f};
    const float open = house.hear(ear, radio, 0.016f, 1).volume;
    house.openings[0].open = 0.0f;
    const float closed = house.hear(ear, radio, 0.016f, 2).volume;
    const float first = house.hear(ear, radio, 0.016f, 2).volume;
    CHECK(first == doctest::Approx(closed));
    const Heard peek = house.acoustics->hear(ear, radio, house.walls);
    CHECK(peek.volume == doctest::Approx(closed));
    // The first one was gone for two updates, so it is new again.
    CHECK(house.hear(ear, radio, 0.016f, 1).volume == doctest::Approx(closed));

    house.openings[0].open = 1.0f;
    float last = closed;
    for (int i = 0; i < 60; ++i) {
        const Heard now = house.hear(ear, radio, 0.016f, 1);
        CHECK(now.volume >= last);
        CHECK(now.volume - last < 0.15f);
        last = now.volume;
    }
    CHECK(last == doctest::Approx(open).epsilon(0.01));
}

TEST_CASE("Acoustics refuses settings that make no sense") {
    CHECK(create("[acoustics.rooms]\nwall = 0.0\nmuffled = 800").has_value());
    for (const char* const wrong :
         {"wall = 2.0", "door = -1.0", "muffled = 0.5", "behind = \"x\""}) {
        CHECK_FALSE(create(std::string("[acoustics.rooms]\n") + wrong).has_value());
    }
}
