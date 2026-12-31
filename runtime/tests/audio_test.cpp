#include "dream/runtime/audio.h"

#include "dream/runtime/app.h"
#include "fake_audio.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <format>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

const core::Config k_config = core::Config::parse("[audio]\nmusic_volume = 0.4").value();

struct AudioFixture {
    FakeState platform;
    FakeAudioState state;
    App app{std::make_unique<FakePlatform>(platform), k_config};
    Audio audio;

    AudioFixture() {
        platform.assets["sounds/beep.wav"] = std::vector<std::byte>(100);
        platform.assets["sounds/song.wav"] = std::vector<std::byte>(300 * 1024);
        REQUIRE(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value());
    }
};

} // namespace

TEST_CASE_FIXTURE(AudioFixture, "Audio reads bus volumes and streams only large files") {
    CHECK(state.music_volume == doctest::Approx(0.4f));
    audio.set_bus_volume(audio::Bus::Music, 0.7f);
    CHECK(audio.bus_volume(audio::Bus::Music) == doctest::Approx(0.7f));

    const auto beep = app.assets().load<SoundAsset>("assets:/sounds/beep.wav");
    const auto song = app.assets().load<SoundAsset>("assets:/sounds/song.wav");
    REQUIRE(beep.has_value());
    REQUIRE(song.has_value());
    CHECK_FALSE(state.sounds.at(beep.value()->get().index));
    CHECK(state.sounds.at(song.value()->get().index));
}

TEST_CASE("Muted audio plays every bus at 0, but keeps the game's volumes") {
    FakeState platform;
    FakeAudioState state;
    // App keeps a reference to its configuration, so it must outlive the app.
    const core::Config config =
        core::Config::parse("[audio]\nmusic_volume = 0.4\nmuted = true").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    Audio audio;
    REQUIRE(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value());

    CHECK(audio.muted());
    CHECK(state.music_volume == 0.0f);
    CHECK(audio.bus_volume(audio::Bus::Music) == doctest::Approx(0.4f));

    // A game restoring its player's volume stays silent, and reads back what it set.
    audio.set_bus_volume(audio::Bus::Music, 0.6f);
    CHECK(state.music_volume == 0.0f);
    CHECK(audio.bus_volume(audio::Bus::Music) == doctest::Approx(0.6f));
}

TEST_CASE("Audio refuses a muted setting that isn't true or false") {
    FakeState platform;
    FakeAudioState state;
    const core::Config config = core::Config::parse("[audio]\nmuted = 1").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    Audio audio;
    CHECK_FALSE(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value());
}

TEST_CASE_FIXTURE(AudioFixture, "Audio plays one-off sounds, positioned or not") {
    const auto beep = app.assets().load<SoundAsset>("assets:/sounds/beep.wav").value();
    const audio::VoiceHandle plain = audio.play(beep, audio::PlayDesc{.volume = 0.5f});
    const audio::VoiceHandle placed = audio.play_at(beep, core::Vec3{1.0f, 2.0f, 3.0f});
    REQUIRE(plain.is_valid());
    CHECK(state.voices.at(plain.index).volume == doctest::Approx(0.5f));
    CHECK(state.voices.at(placed.index).position->z == doctest::Approx(3.0f));

    audio.stop(plain);
    CHECK_FALSE(state.voices.contains(plain.index));
    CHECK_FALSE(audio.play(nullptr).is_valid());
}

TEST_CASE_FIXTURE(AudioFixture, "Audio starts scene sources once, follows them and stops them") {
    const std::string_view scene = R"(
[entities.ear.transform]
position = [0.0, 1.0, 5.0]
[entities.ear.audio_listener]

[entities.radio.transform]
position = [4.0, 0.0, 0.0]
[entities.radio.audio_source]
sound = "assets:/sounds/song.wav"
bus = "music"
loop = true
spatial = true
volume = 0.8

[entities.quiet.audio_source]
sound = "assets:/sounds/beep.wav"
autoplay = false
)";
    core::Result<std::unique_ptr<World>> loaded = app.scenes().parse(scene);
    REQUIRE(loaded.has_value());
    World& world = *loaded.value();

    audio.update(&world);
    CHECK(state.listener.z == doctest::Approx(5.0f));
    REQUIRE(state.voices.size() == 1);
    const audio::VoiceHandle voice = audio.source_voice(world.find("radio"));
    const audio::PlayDesc& desc = state.voices.at(voice.index);
    CHECK(desc.bus == audio::Bus::Music);
    CHECK(desc.looping);
    CHECK(desc.volume == doctest::Approx(0.8f));
    CHECK(desc.position->x == doctest::Approx(4.0f));
    CHECK_FALSE(audio.source_voice(world.find("quiet")).is_valid());

    // It follows its entity, and isn't started twice.
    world.registry().get<Transform>(world.find("radio")).position.x = 6.0f;
    world.update_transforms();
    audio.update(&world);
    CHECK(state.voices.size() == 1);
    CHECK(state.positions.back().x == doctest::Approx(6.0f));

    world.destroy_entity(world.find("radio"));
    audio.update(&world);
    CHECK(state.voices.empty());
    CHECK(state.updates == 3);

    // Another world stops the first one's sources.
    REQUIRE(state.voices.empty());
    audio.update(nullptr);
    CHECK(state.updates == 4);
}

TEST_CASE_FIXTURE(AudioFixture, "Audio tells worlds apart, even one made where the last one was") {
    const std::string_view scene = "[entities.radio.audio_source]\n"
                                   "sound = \"assets:/sounds/song.wav\"\nloop = true\n";
    std::optional<World> place;
    const auto start_over = [&] {
        // At the same address, with the same entity numbers.
        place.emplace();
        const Entity radio = place->create_entity("radio");
        place->registry().emplace<AudioSource>(
            radio,
            AudioSource{.sound = app.assets().load<SoundAsset>("assets:/sounds/song.wav").value(),
                        .desc = {.looping = true}});
        place->update_transforms();
        audio.update(&*place);
        REQUIRE(state.voices.size() == 1);
        return state.voices.begin()->first;
    };
    const std::uint32_t first = start_over();
    CHECK(start_over() != first);
}

TEST_CASE_FIXTURE(AudioFixture, "Audio goes quiet in the background") {
    app.events().publish(platform::AppPaused{});
    app.events().publish(platform::AppResumed{});
    CHECK(state.suspends == 1);
    CHECK(state.resumes == 1);
}

TEST_CASE_FIXTURE(AudioFixture, "Audio reports mistakes in scene files") {
    for (const char* scene : {
             "[entities.a.audio_source]\nbus = \"music\"",
             "[entities.a.audio_source]\nsound = \"assets:/sounds/beep.wav\"\nbus = \"voice\"",
             "[entities.a.audio_source]\nsound = \"assets:/sounds/missing.wav\"",
             "[entities.a.audio_source]\nsound = \"assets:/sounds/beep.wav\"\nlooping = true",
             "[entities.a.audio_listener]\nvolume = 1.0",
         }) {
        CAPTURE(scene);
        CHECK_FALSE(app.scenes().parse(scene).has_value());
    }
}

TEST_CASE("Audio makes the project's groups, and sources play in them") {
    FakeState platform;
    platform.assets["sounds/beep.wav"] = std::vector<std::byte>(100);
    FakeAudioState state;
    state.features.groups = true;
    const core::Config config = core::Config::parse(R"(
[audio.groups.world]
volume = 0.5
[audio.groups.radio]
bus = "music"
)")
                                    .value();
    App app{std::make_unique<FakePlatform>(platform), config};
    Audio audio;
    REQUIRE(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value());
    const audio::GroupHandle world = audio.group("world");
    CHECK(world.is_valid());
    CHECK_FALSE(audio.group("moon").is_valid());

    auto loaded = app.scenes().parse(R"(
[entities.a.audio_source]
sound = "assets:/sounds/beep.wav"
group = "radio"
)");
    REQUIRE(loaded.has_value());
    const auto& source = loaded.value()->registry().get<AudioSource>(loaded.value()->find("a"));
    CHECK(source.desc.group == audio.group("radio"));
    CHECK(source.desc.bus == audio::Bus::Music);
    CHECK_FALSE(app.scenes()
                    .parse("[entities.a.audio_source]\nsound = \"assets:/sounds/beep.wav\"\n"
                           "group = \"moon\"")
                    .has_value());

    state.notes.clear();
    audio.fade_group(world, 0.5f, 2.0f);
    audio.pause_group(world, true);
    CHECK(state.notes == std::vector<std::string>{std::format("group {} 0.25 2.0", world.index),
                                                  std::format("pause {}", world.index)});
}

TEST_CASE("Audio goes on without groups, but not with a mistake in them") {
    for (const auto& [text, good] :
         {std::pair{"volume = 0.5", true}, std::pair{"volume = -1", false},
          std::pair{"bus = \"road\"", false}, std::pair{"size = 1", false}}) {
        CAPTURE(text);
        FakeState platform;
        FakeAudioState state;
        const core::Config config =
            core::Config::parse(std::string("[audio.groups.world]\n") + text).value();
        App app{std::make_unique<FakePlatform>(platform), config};
        Audio audio;
        CHECK(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value() == good);
        if (good) {
            CHECK_FALSE(audio.group("world").is_valid());
        }
    }
}
