#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/music/music.h"

#include <doctest/doctest.h>

#include <format>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_music_layers(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::music;

std::unique_ptr<Music> create() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_music_layers(registry).has_value());
    const std::vector<std::string> preference{"layers"};
    return std::move(registry.create<Music>(preference, core::Config{}).value().instance);
}

// A beat is half a second, and a bar two seconds.
constexpr std::string_view k_score = R"(
[values]
tension = 0.0

[pieces.calm]
tempo = 120.0
beats = 4
fade = 1.0
[pieces.calm.layers.base]
sound = "calm_base"
volume = 0.5
[pieces.calm.layers.drums]
sound = "calm_drums"
by = "tension"
from = 0.2
to = 0.6
fade = 0.7

[pieces.fight]
tempo = 120.0
bars = 4
changes = "end"
[pieces.fight.layers.all]
sound = "fight"

[pieces.sting]
tempo = 120.0
bars = 1
loop = false
next = "calm"
[pieces.sting.layers.all]
sound = "sting"
)";

struct Notes final : Player {
    std::vector<std::string> notes;
    std::vector<std::string> names; // By id.

    std::string name(std::uint32_t id) {
        return id < names.size() ? names[id] : "?";
    }
    void start(const Layer& layer, double when, bool looping, float level) override {
        names.resize(std::max<std::size_t>(names.size(), layer.id + 1));
        names[layer.id] = layer.sound;
        notes.push_back(std::format("start {} {:.2f} {:.2f}{}", layer.sound, when, level,
                                    looping ? "" : " once"));
    }
    void fade(std::uint32_t layer, float level, float seconds) override {
        notes.push_back(std::format("fade {} {:.2f} {:.1f}", name(layer), level, seconds));
    }
    void stop(std::uint32_t layer, double when, float fade) override {
        notes.push_back(std::format("stop {} {:.2f} {:.1f}", name(layer), when, fade));
    }
};

struct Fixture {
    std::unique_ptr<Music> music = create();
    ScoreHandle score = music->create_score(k_score).value();
    Notes player;
    double now = 0.0;

    // To `until`, at 60 frames a second, and gives back what it was told.
    std::vector<std::string> go(double until) {
        while (now < until) {
            music->update(now, player);
            now += 1.0 / 60.0;
        }
        return std::exchange(player.notes, {});
    }
};

using List = std::vector<std::string>;

} // namespace

TEST_CASE_FIXTURE(Fixture, "A piece's layers start together, and follow the game's values") {
    const auto layers = music->layers(score);
    REQUIRE(layers.size() == 4);
    CHECK(layers[0].piece == "calm");
    CHECK(layers[0].name == "base");
    CHECK(go(1.0).empty());

    now = 0.0;
    REQUIRE(music->play(score, "calm"));
    CHECK(go(1.0) == List{"start calm_base 0.05 0.50", "start calm_drums 0.05 0.00"});
    CHECK(music->describe() == "calm");
    // Again changes nothing.
    REQUIRE(music->play(score, "calm"));
    CHECK(go(2.0).empty());

    CHECK(music->set("tension", 0.3f));
    CHECK(go(2.2) == List{"fade calm_drums 0.50 0.7"});
    CHECK(music->set("tension", 0.9f));
    CHECK(go(2.4) == List{"fade calm_drums 1.00 0.7"});
    CHECK(music->set("tension", 5.0f));
    CHECK(go(2.6).empty());
    CHECK(music->set("tension", 0.0f));
    CHECK(go(2.8) == List{"fade calm_drums 0.00 0.7"});
    CHECK_FALSE(music->set("joy", 1.0f));
}

TEST_CASE_FIXTURE(Fixture, "A piece gives way on its next bar, or at its end") {
    REQUIRE(music->play(score, ""));
    go(3.0);
    REQUIRE(music->play(score, "fight"));
    CHECK(go(3.7).empty());
    CHECK(music->describe() == "calm > fight");
    CHECK(go(4.0) ==
          List{"stop calm_base 5.05 1.0", "stop calm_drums 5.05 1.0", "start fight 4.05 1.00"});

    // Four bars of two seconds later.
    REQUIRE(music->play(score, "calm"));
    CHECK(go(11.7).empty());
    CHECK(go(12.0) == List{"stop fight 13.05 1.0", "start calm_base 12.05 0.50",
                           "start calm_drums 12.05 0.00"});

    // One that is taken back before its turn never plays.
    REQUIRE(music->play(score, "fight"));
    go(12.5);
    REQUIRE(music->play(score, "calm"));
    CHECK(go(16.0).empty());
}

TEST_CASE_FIXTURE(Fixture, "A piece without a loop is followed by the next, once it is over") {
    REQUIRE(music->play(score, "sting"));
    CHECK(go(1.5) == List{"start sting 0.05 1.00 once"});
    CHECK(go(2.1) ==
          List{"stop sting 3.05 1.0", "start calm_base 2.05 0.50", "start calm_drums 2.05 0.00"});
}

TEST_CASE_FIXTURE(Fixture, "A long frame has the change wait for the bar after") {
    REQUIRE(music->play(score, "calm"));
    go(1.0);
    REQUIRE(music->play(score, "fight"));
    now = 2.5;
    CHECK(go(3.7).empty());
    CHECK(go(4.0).back() == "start fight 4.05 1.00");
}

TEST_CASE_FIXTURE(Fixture, "Music stops with a fade, and so does that of a score that goes") {
    REQUIRE(music->play(score, "fight"));
    go(1.0);
    music->stop(0.5f);
    const List told = go(1.1);
    REQUIRE(told.size() == 1);
    CHECK(told[0].starts_with("stop fight 1.5"));
    CHECK(music->describe().empty());
    CHECK(go(20.0).empty());

    REQUIRE(music->play(score, "fight"));
    go(21.0);
    music->destroy_score(score);
    CHECK(music->layers(score).empty());
    CHECK(go(21.1).size() == 1);
    CHECK_FALSE(music->play(score, "fight"));
}

TEST_CASE_FIXTURE(Fixture, "A value set before there is a score counts for it") {
    music->set("tension", 0.6f);
    const ScoreHandle other = music->create_score(k_score).value();
    REQUIRE(music->play(other, "calm"));
    CHECK(go(0.1).back() == "start calm_drums 0.05 1.00");
    CHECK_FALSE(music->play(other, "waltz"));
}

TEST_CASE("A score says where its mistake is") {
    const auto mistake = [](const std::string& text) {
        const auto made = create()->create_score(text);
        return made.has_value() ? std::string("none") : made.error().message;
    };
    const std::string layer = "\n[pieces.a.layers.b]\nsound = \"x\"\n";
    CHECK(mistake("[pieces.a]" + layer) == "none");
    CHECK(mistake("").find("[pieces.calm]") != std::string::npos);
    CHECK(mistake("[pieces.a]\ntempo = 90.0").find("layers") != std::string::npos);
    CHECK(mistake("[pieces.a]\ntempo = 0.0" + layer).find("tempo") != std::string::npos);
    CHECK(mistake("[pieces.a]\nspeed = 1.0" + layer).find("speed") != std::string::npos);
    CHECK(mistake("[pieces.a]\nchanges = \"soon\"" + layer).find("changes") != std::string::npos);
    CHECK(mistake("[pieces.a]\nchanges = \"end\"" + layer).find("bars") != std::string::npos);
    CHECK(mistake("[pieces.a]\nloop = false" + layer).find("bars") != std::string::npos);
    CHECK(mistake("[pieces.a]\nloop = false\nbars = 2\nnext = \"c\"" + layer).find("'c'") !=
          std::string::npos);
    CHECK(mistake("[pieces.a]" + layer + "by = \"fear\"").find("fear") != std::string::npos);
    CHECK(mistake("[pieces.a]" + layer + "from = 1.0").find("same") != std::string::npos);
    CHECK(mistake("[peices.a]" + layer).find("peices") != std::string::npos);
    CHECK(mistake("[pieces.a.layers.b]\nvolume = 1.0").find("sound") != std::string::npos);
}
