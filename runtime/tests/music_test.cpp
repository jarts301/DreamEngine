#include "dream/runtime/music.h"

#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "fake_audio.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <format>
#include <functional>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

// Its scores are the path of one sound, and a test tells it what to do.
class FakeMusic final : public music::Music {
public:
    core::Result<music::ScoreHandle> create_score(std::string_view text) override {
        if (text == "bad") {
            return core::Error{core::ErrorCode::InvalidArgument, "it is bad"};
        }
        ++made;
        layer = {
            music::Layer{.id = 6 + made, .piece = "a", .name = "b", .sound = std::string(text)}};
        return music::ScoreHandle{.index = made, .generation = 1};
    }
    std::span<const music::Layer> layers(music::ScoreHandle) const override {
        return layer;
    }
    void destroy_score(music::ScoreHandle score) override {
        destroyed += score.is_valid() ? 1 : 0;
    }
    bool play(music::ScoreHandle score, std::string_view piece) override {
        played.push_back(std::format("{} {}", score.index, piece));
        return piece != "none";
    }
    void stop(float) override {}
    bool set(std::string_view, float) override {
        return true;
    }
    void update(double now, music::Player& player) override {
        time = now;
        if (next) {
            std::exchange(next, nullptr)(player);
        }
    }
    std::string describe() const override {
        return "a";
    }

    std::uint32_t made = 0;
    int destroyed = 0;
    std::vector<music::Layer> layer;
    std::vector<std::string> played;
    double time = -1.0;
    std::function<void(music::Player&)> next;
};

struct Fixture {
    FakeState platform;
    FakeAudioState state;
    core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    Audio audio;
    runtime::Music music;
    FakeMusic* module = nullptr;

    void start(bool timing) {
        state.features.timing = timing;
        const auto put = [&](const char* path, std::string_view text) {
            const auto bytes = std::as_bytes(std::span(text));
            platform.assets[path] = std::vector<std::byte>(bytes.begin(), bytes.end());
        };
        put("base.wav", "some sound");
        put("house.music.toml", "assets:/base.wav");
        put("bad.music.toml", "bad");
        put("empty.music.toml", "assets:/missing.wav");
        REQUIRE(audio.initialize(app, std::make_unique<FakeAudio>(state)).has_value());
        auto made = std::make_unique<FakeMusic>();
        module = made.get();
        REQUIRE(music.initialize(app, audio, std::move(made)).has_value());
        REQUIRE(music.play("assets:/house.music.toml", "a"));
    }
    void tell(std::function<void(music::Player&)> what, float seconds = 0.1f) {
        module->next = std::move(what);
        music.update(seconds);
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "Music plays layers by the output's clock where there is one") {
    start(true);
    state.time = 5.0;
    tell([&](music::Player& player) { player.start(module->layer[0], 5.5, true, 0.25f); });
    CHECK(module->time == 5.0);
    REQUIRE(state.voices.size() == 1);
    const auto& [voice, desc] = *state.voices.begin();
    CHECK(desc.bus == audio::Bus::Music);
    CHECK(desc.looping);
    CHECK(desc.start_at == 5.5);
    CHECK(desc.level == 0.25f);
    CHECK_FALSE(desc.position.has_value());

    const std::uint32_t first = voice;
    tell([&](music::Player& player) {
        player.fade(module->layer[0].id, 1.0f, 2.0f);
        player.stop(module->layer[0].id, 8.0, 1.0f);
        player.fade(module->layer[0].id, 0.5f, 2.0f); // It is gone.
        player.stop(99, 8.0, 1.0f);
    });
    CHECK(state.notes == std::vector<std::string>{std::format("fade {} 1.00 2.0", first),
                                                  std::format("stop {} 8.00 1.0", first)});
}

TEST_CASE_FIXTURE(Fixture, "Without a clock, Music starts and stops layers when they are due") {
    start(false);
    const std::uint32_t id = module->layer[0].id;
    tell([&](music::Player& player) {
        player.start(module->layer[0], 0.35, true, 0.25f);
        player.fade(id, 0.5f, 1.0f);
    });
    CHECK(module->time == doctest::Approx(0.1));
    CHECK(state.voices.empty());
    tell(nullptr);
    CHECK(state.voices.empty());
    tell(nullptr, 0.2f);
    REQUIRE(state.voices.size() == 1);
    CHECK_FALSE(state.voices.begin()->second.start_at.has_value());
    CHECK(state.voices.begin()->second.volume == 0.5f);

    tell([&](music::Player& player) { player.stop(id, 2.0, 1.0f); });
    CHECK(state.voices.size() == 1);
    tell(nullptr, 1.0f);
    CHECK(state.voices.empty());

    // One that is stopped before its time never starts.
    tell([&](music::Player& player) {
        player.start(module->layer[0], 5.0, true, 1.0f);
        player.stop(id, 1.0, 0.0f);
    });
    tell(nullptr, 20.0f);
    CHECK(state.voices.empty());
}

TEST_CASE_FIXTURE(Fixture, "Music reads a score once, and says once what it can't play") {
    start(true);
    CHECK(music.play("assets:/house.music.toml", "b"));
    CHECK(module->made == 1);
    CHECK(module->played.back() == "1 b");
    CHECK_FALSE(music.play("assets:/house.music.toml", "none"));
    CHECK(music.load("assets:/house.music.toml").has_value());

    CHECK_FALSE(music.load("assets:/bad.music.toml").has_value());
    CHECK_FALSE(music.play("assets:/bad.music.toml"));
    CHECK_FALSE(music.load("assets:/none.music.toml").has_value());
    // Its sound is missing, so the score goes too.
    CHECK_FALSE(music.load("assets:/empty.music.toml").has_value());
    CHECK(module->destroyed == 1);
    CHECK(music.describe() == "a");
}
