#include "dream/runtime/acoustics.h"

#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_audio.h"
#include "fake_physics.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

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

namespace {

struct FakeRooms {
    std::vector<acoustics::Room> rooms;
    std::vector<acoustics::Opening> openings;
    std::vector<acoustics::Source> sources;
    Vec3 listener;
    float seconds = 0.0f;
    bool clear = true;
};

// Has everything be heard from 1 m higher, half as loud.
class FakeAcoustics final : public acoustics::Acoustics {
public:
    explicit FakeAcoustics(FakeRooms& state) : m_state(state) {}

    void set_rooms(std::span<const acoustics::Room> rooms,
                   std::span<const acoustics::Opening> openings) override {
        m_state.rooms.assign(rooms.begin(), rooms.end());
        m_state.openings.assign(openings.begin(), openings.end());
    }
    acoustics::Echo update(float seconds, Vec3 listener, std::span<const acoustics::Source> sources,
                           std::span<acoustics::Heard> heard, acoustics::Walls& walls) override {
        m_state.seconds = seconds;
        m_state.listener = listener;
        m_state.sources.assign(sources.begin(), sources.end());
        for (std::size_t i = 0; i < sources.size(); ++i) {
            heard[i] = hear(listener, sources[i].position, walls);
        }
        return {.seconds = 3.0f, .softness = 0.1f};
    }
    acoustics::Heard hear(Vec3 listener, Vec3 source, acoustics::Walls& walls) override {
        m_state.clear = walls.clear(listener, source);
        return {.position = source + Vec3{0.0f, 1.0f, 0.0f},
                .volume = 0.5f,
                .low_pass = 900.0f,
                .echo = 0.4f};
    }

private:
    FakeRooms& m_state;
};

constexpr const char* k_house = R"(
[entities.ear.transform]
position = [1.0, 0.0, 0.0]
[entities.ear.audio_listener]
[entities.radio.transform]
position = [4.0, 0.0, 0.0]
[entities.radio.audio_source]
sound = "assets:/sounds/beep.wav"
loop = true
spatial = true
[entities.song.audio_source]
sound = "assets:/sounds/beep.wav"
bus = "music"
[entities.hall.transform]
position = [5.0, 0.0, 5.0]
[entities.hall.sound_room]
half_extents = [5.0, 2.0, 5.0]
echo = 0.7
seconds = 2.5
softness = 0.2
[entities.closet.transform]
position = [9.0, 0.0, 9.0]
[entities.closet.sound_room]
half_extents = [1.0, 1.0, 1.0]
[entities.front.transform]
position = [0.0, 0.0, 5.0]
rotation = [0.0, 90.0, 0.0]
[entities.front.sound_opening]
half_extents = [0.5, 1.0, 0.1]
open = 0.25
[entities.closet_door.transform]
position = [8.0, 0.0, 9.0]
[entities.closet_door.sound_opening]
half_extents = [0.1, 1.0, 0.5]
)";

struct Fixture {
    FakeState platform;
    FakeAudioState state;
    FakeRooms rooms;
    core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    Audio audio;
    runtime::Acoustics acoustics;
    std::unique_ptr<World> world;

    Fixture() {
        platform.assets["sounds/beep.wav"] = std::vector<std::byte>(100);
        REQUIRE(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value());
        REQUIRE(
            acoustics.initialize(app, audio, std::make_unique<FakeAcoustics>(rooms)).has_value());
        auto loaded = app.scenes().parse(k_house);
        REQUIRE(loaded.has_value());
        world = std::move(loaded).value();
        world->update_transforms();
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "Acoustics hands on where placed sounds are heard from, and how") {
    audio.update(world.get(), 0.1f);
    CHECK(rooms.seconds == 0.1f);
    CHECK(rooms.listener.x == 1.0f);
    REQUIRE(rooms.sources.size() == 1); // The radio, and not the music.
    CHECK(rooms.sources[0].position.x == 4.0f);
    const auto radio = audio.source_voice(world->find("radio"));
    CHECK(state.places.at(radio.index) == Vec3{4.0f, 1.0f, 0.0f});
    CHECK(state.effects.at(radio.index).volume == 0.5f);
    CHECK(state.effects.at(radio.index).low_pass == 900.0f);
    CHECK(state.effects.at(radio.index).echo == 0.4f);
    CHECK(state.effects.size() == 1);
    CHECK(state.echo.seconds == 3.0f);

    // It follows the sound, not where that is heard from.
    world->registry().get<Transform>(world->find("radio")).position.x = 6.0f;
    world->update_transforms();
    audio.update(world.get(), 0.1f);
    CHECK(state.places.at(radio.index) == Vec3{6.0f, 1.0f, 0.0f});

    // One that starts now is right from its first moment.
    const auto beep = app.assets().load<SoundAsset>("assets:/sounds/beep.wav").value();
    const auto voice = audio.play_at(beep, {2.0f, 0.0f, 0.0f});
    CHECK(state.voices.at(voice.index).position->y == 1.0f);
    REQUIRE(state.voices.at(voice.index).effect.has_value());
    CHECK(state.voices.at(voice.index).effect->volume == 0.5f);
    audio.move(voice, {3.0f, 0.0f, 0.0f});
    audio.update(world.get(), 0.1f);
    CHECK(state.places.at(voice.index) == Vec3{3.0f, 1.0f, 0.0f});
    audio.stop(voice);
    audio.update(world.get(), 0.1f);
    CHECK(rooms.sources.size() == 1);

    // With nobody to hear, sounds are where they are.
    audio.update(nullptr, 0.1f);
    CHECK(rooms.sources.size() == 1);
}

TEST_CASE_FIXTURE(Fixture, "Acoustics finds the rooms at both sides of an opening") {
    audio.update(world.get(), 0.1f);
    REQUIRE(rooms.rooms.size() == 2);
    const bool hall_first = rooms.rooms[0].seconds == 2.5f;
    const std::uint32_t hall = hall_first ? 0 : 1;
    const std::uint32_t closet = hall_first ? 1 : 0;
    CHECK(rooms.rooms[hall].bounds.max.x == doctest::Approx(10.0f));
    CHECK(rooms.rooms[hall].echo == 0.7f);
    CHECK(rooms.rooms[hall].softness == 0.2f);
    REQUIRE(rooms.openings.size() == 2);
    const acoustics::Opening& front = rooms.openings[rooms.openings[0].open == 0.25f ? 0 : 1];
    const acoustics::Opening& inner = rooms.openings[rooms.openings[0].open == 0.25f ? 1 : 0];
    const auto joins = [](const acoustics::Opening& opening, std::uint32_t a, std::uint32_t b) {
        return (opening.from == a && opening.to == b) || (opening.from == b && opening.to == a);
    };
    CHECK(joins(front, hall, acoustics::k_outside));
    CHECK(joins(inner, hall, closet));
    CHECK(front.bounds.max.z == doctest::Approx(5.5f));
}

TEST_CASE_FIXTURE(Fixture, "Acoustics looks for walls in the layers it is given") {
    FakePhysics3DState physics_state;
    Physics3D physics;
    REQUIRE(physics.initialize(app, std::make_unique<FakePhysics3D>(physics_state)).has_value());
    const Entity wall = world->create_entity();
    world->registry().emplace_or_replace<Transform>(wall);
    world->registry().emplace<RigidBody3D>(wall);
    physics.attach(world.get());
    physics.step(0.01f);
    world->update_transforms();
    physics_state.ray_hit =
        physics3d::RayHit{.body = world->registry().get<RigidBody3D>(wall).body, .distance = 1.0f};
    audio.update(world.get(), 0.1f);
    CHECK(rooms.clear);
    acoustics.stop_at_walls(&physics, 4);
    audio.update(world.get(), 0.1f);
    CHECK_FALSE(rooms.clear);
    CHECK(physics_state.filter.layers == 4);
    acoustics.stop_at_walls(nullptr);
    physics.attach(nullptr);
}

TEST_CASE_FIXTURE(Fixture, "Audio goes on as before once Acoustics is gone") {
    {
        runtime::Acoustics other;
        REQUIRE(other.initialize(app, audio, std::make_unique<FakeAcoustics>(rooms)).has_value());
    }
    audio.update(world.get(), 0.1f);
    CHECK(rooms.sources.empty());
    world->registry().get<Transform>(world->find("radio")).position.x = 6.0f;
    world->update_transforms();
    audio.update(world.get(), 0.1f);
    CHECK(state.positions.back() == Vec3{6.0f, 0.0f, 0.0f});
}

TEST_CASE_FIXTURE(Fixture, "Acoustics says what is wrong in a scene") {
    for (const char* const wrong :
         {"sound_room]\necho = 0.5", "sound_room]\nhalf_extents = [1.0, 0.0, 1.0]",
          "sound_room]\nhalf_extents = [1.0, 1.0, 1.0]\necho = 2.0",
          "sound_room]\nhalf_extents = [1.0, 1.0, 1.0]\nseconds = 0.0",
          "sound_opening]\nopen = 1.5", "sound_opening]\nwidth = 1.0"}) {
        CAPTURE(std::string(wrong));
        CHECK_FALSE(app.scenes().parse(std::string("[entities.a.") + wrong).has_value());
    }
}
