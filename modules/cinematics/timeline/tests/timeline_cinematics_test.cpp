#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/cinematics/cinematics.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <format>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_cinematics_timeline(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::cinematics;
using core::Vec3;
using doctest::Approx;

std::unique_ptr<Cinematics> create() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_cinematics_timeline(registry).has_value());
    const std::vector<std::string> preference{"timeline"};
    return std::move(registry.create<Cinematics>(preference, core::Config{}).value().instance);
}

// Writes down what happens once, and keeps the last of what goes on.
class Notes final : public Stage {
public:
    void frame(const Framing& framing) override {
        shown = framing;
        ++frames;
    }
    void place(std::string_view entity, const Placement& placement) override {
        places[std::string(entity)] = placement;
        order += "p";
        begun += placement.begins ? 1 : 0;
    }
    void clip(const Clip& clip, float since) override {
        said.push_back(std::format("{} {} {:.1f}{}", clip.entity, clip.clip, since,
                                   clip.stays ? " stays" : ""));
    }
    void light(std::string_view entity, const Light& light) override {
        lights[std::string(entity)] = light;
    }
    void face(std::string_view entity, std::string_view key, float weight) override {
        faces[std::format("{} {}", entity, key)] = weight;
    }
    void sound(const Sound& sound) override {
        said.push_back(std::format("sound {} {}", sound.sound, sound.entity));
    }
    void event(std::string_view name) override {
        said.push_back(std::format("event {}", name));
    }
    void value(std::string_view name, float value) override {
        values[std::string(name)] = value;
    }
    bool talk(std::string_view place) override {
        if (must_answer) {
            return false;
        }
        said.push_back(place.empty() ? "talk on" : std::format("talk {}", place));
        return true;
    }
    bool is_waiting(Until until) override {
        asked = until;
        return waits;
    }

    std::vector<std::string> take() {
        return std::exchange(said, {});
    }

    Framing shown;
    int frames = 0;
    int begun = 0;
    std::string order;
    std::map<std::string, Placement> places;
    std::map<std::string, Light> lights;
    std::map<std::string, float> values;
    std::map<std::string, float> faces;
    std::vector<std::string> said;
    bool must_answer = false;
    bool waits = false;
    Until asked = Until::Line;
};

struct Fixture {
    std::unique_ptr<Cinematics> module = create();
    Notes stage;

    CinematicHandle play(std::string_view text) {
        const auto made = module->create_cinematic(text);
        REQUIRE_MESSAGE(made.has_value(), made.error().message);
        module->play(made.value());
        return made.value();
    }
    void update(float seconds) {
        module->update(seconds, stage);
    }
    std::string mistake(std::string_view text) {
        const auto made = module->create_cinematic(text);
        return made.has_value() ? "none" : made.error().message;
    }
};

using Texts = std::vector<std::string>;

void check(Vec3 value, Vec3 expected) {
    CHECK(value.x == Approx(expected.x));
    CHECK(value.y == Approx(expected.y));
    CHECK(value.z == Approx(expected.z));
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "The camera moves through its shots, by a cut or a blend") {
    const auto cinematic = play(R"(
length = 10.0
return = 2.0
[shots.b]
at = 0.0
blend = 1.0
times = [0, 2, 4]
positions = [0, 1, 0,  2, 1, 0,  6, 1, 0]
targets = [0, 0, 0]
ease = "linear"
fov = [40, 40, 20]
[shots.a]
at = 4.0
positions = [0, 2, 0]
follow = "car"
look_at = "driver"
roll = 5
[shots.c]
at = 6.0
blend = 2.0
positions = [1, 1, 1]
targets = [0, 1, 0]
)");
    CHECK(module->length(cinematic) == 10.0f);
    update(0.0f);
    CHECK(stage.shown.share == 0.0f); // The game's camera, still.
    update(0.5f);
    CHECK(stage.shown.share == Approx(0.5f));
    update(2.5f); // 3.
    CHECK(stage.shown.share == 1.0f);
    CHECK_FALSE(stage.shown.before.has_value());
    check(stage.shown.view.position, {4.0f, 1.0f, 0.0f});
    check(stage.shown.view.target, {});
    CHECK(stage.shown.view.vertical_fov_degrees == Approx(30.0f));
    update(2.0f); // 5.
    CHECK(stage.shown.view.follow == "car");
    CHECK(stage.shown.view.look_at == "driver");
    CHECK(stage.shown.view.roll_degrees == 5.0f);
    CHECK_FALSE(stage.shown.before.has_value());
    update(2.0f); // 7.
    REQUIRE(stage.shown.before.has_value());
    CHECK(stage.shown.before->follow == "car");
    CHECK(stage.shown.weight == Approx(0.5f));
    update(2.0f); // 9, on the way back.
    CHECK_FALSE(stage.shown.before.has_value());
    CHECK(stage.shown.share == Approx(0.5f));
    update(5.0f);
    CHECK(stage.shown.share == 0.0f);
    CHECK_FALSE(module->is_playing());
    const int frames = stage.frames;
    update(1.0f);
    CHECK(stage.frames == frames);
}

TEST_CASE_FIXTURE(Fixture, "Smooth values rest at their ends and pass nothing they are given") {
    (void)play(R"(
[values.v]
times = [0, 1, 2, 4]
values = [0, 1, 1, 3]
[values.s]
times = [0, 1]
values = [5, 6]
ease = "step"
[values.later]
at = 3
times = [0, 1]
values = [7, 8]
)");
    float last = 0.0f;
    update(0.01f);
    CHECK(stage.values["v"] < 0.01f); // At rest as it begins.
    CHECK(stage.values["later"] == 7.0f);
    for (int i = 1; i < 400; ++i) {
        const float value = stage.values["v"];
        CHECK(value >= last - 1e-5f);
        CHECK(value <= 3.0f);
        if (i > 101 && i < 200) {
            CHECK(value == Approx(1.0f));
        }
        last = value;
        if (i == 50) {
            CHECK(stage.values["s"] == 5.0f);
        }
        update(0.01f);
    }
    CHECK(stage.values["s"] == 6.0f);
    CHECK(last > 2.99f);
}

TEST_CASE_FIXTURE(Fixture, "Faces show what they are told from when it begins") {
    (void)play(R"(
length = 10
[faces.smiles]
entity = "guard"
key = "smile"
at = 1
times = [0, 2]
values = [0, 1]
ease = "linear"
[faces.stops]
entity = "guard"
key = "smile"
at = 5
values = [0.25]
[faces.frowns]
entity = "hero"
key = "frown"
at = 6
values = [1]
)");
    update(0.5f);
    CHECK(stage.faces.empty());
    update(1.5f); // 2.
    CHECK(stage.faces["guard smile"] == Approx(0.5f));
    update(2.0f); // 4.
    CHECK(stage.faces["guard smile"] == 1.0f);
    update(1.5f); // 5.5.
    CHECK(stage.faces["guard smile"] == 0.25f);
    CHECK(stage.faces.size() == 1);
    module->skip(stage);
    CHECK(stage.faces["hero frown"] == 1.0f);
    CHECK(mistake("[faces.a]\nentity = \"guard\"\nvalues = [1]").find("needs 'key'") !=
          std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "People and lights are moved until each is where it goes") {
    (void)play(R"(
length = 10
[moves.first]
entity = "guard"
at = 1
times = [0, 2]
blend = 1
positions = [0, 0, 0,  0, 0, 4]
rotations = [0, 90]
[moves.second]
entity = "guard"
at = 5
rotations = [0, 180, 0]
[lights.lamp]
entity = "lamp"
at = 1
times = [0, 1]
intensity = [0, 2]
colors = [1, 0.5, 0]
)");
    update(0.5f);
    CHECK(stage.places.empty());
    CHECK(stage.lights.empty());
    update(0.5f); // 1.
    CHECK(stage.places["guard"].begins);
    CHECK(stage.places["guard"].weight == 0.0f);
    update(1.0f); // 2.
    CHECK_FALSE(stage.places["guard"].begins);
    CHECK(stage.places["guard"].weight == 1.0f);
    check(*stage.places["guard"].position, {0.0f, 0.0f, 2.0f});
    check(*stage.places["guard"].rotation_degrees, {0.0f, 45.0f, 0.0f});
    CHECK(stage.lights["lamp"].intensity == 2.0f);
    check(*stage.lights["lamp"].color, {1.0f, 0.5f, 0.0f});
    update(2.0f); // 4: there.
    check(*stage.places["guard"].position, {0.0f, 0.0f, 4.0f});
    stage.places.clear();
    stage.lights.clear();
    update(0.5f); // Left alone.
    CHECK(stage.places.empty());
    CHECK(stage.lights.empty());
    update(1.0f); // 5.5.
    CHECK_FALSE(stage.places["guard"].position.has_value());
    check(*stage.places["guard"].rotation_degrees, {0.0f, 180.0f, 0.0f});
    CHECK(stage.begun == 2);
}

constexpr std::string_view k_scene = R"(
length = 8
[clips.wave]
entity = "guard"
clip = "wave"
at = 1
[clips.fall]
entity = "guard"
clip = "fall"
at = 5
stay = true
[sounds.creak]
sound = "assets:/creak.wav"
entity = "door"
at = 2
[sounds.again]
sound = "assets:/creak.wav"
at = 3
[talks.hello]
place = "guard"
at = 1
[talks.more]
at = 4
wait = "line"
[events.opens]
at = 6
event = "door"
[events.named]
at = 7
[moves.guard]
entity = "guard"
at = 2
times = [0, 1]
positions = [0, 0, 0,  1, 0, 0]
[moves.turn]
entity = "guard"
at = 4
rotations = 90
)";

TEST_CASE_FIXTURE(Fixture, "Each thing happens once, in its turn, and waits for the player") {
    const auto cinematic = play(k_scene);
    CHECK(module->sounds(cinematic).size() == 1);
    update(1.5f);
    CHECK(stage.take() == Texts{"talk guard", "guard wave 0.5"});
    update(2.0f);
    CHECK(stage.take() == Texts{"sound assets:/creak.wav door", "sound assets:/creak.wav "});

    SUBCASE("until a line is gone past") {
        stage.waits = true;
        update(3.0f);
        CHECK(stage.take() == Texts{"talk on"});
        CHECK(module->time() == 4.0f);
        const int frames = stage.frames;
        update(3.0f);
        CHECK(stage.take().empty());
        CHECK(module->time() == 4.0f);
        CHECK(stage.frames == frames); // It has no shots.
        stage.waits = false;
        update(2.0f);
        CHECK(stage.take() == Texts{"event door", "guard fall 1.0 stays"});
    }
    SUBCASE("until there is an answer") {
        stage.must_answer = true;
        update(3.0f);
        CHECK(stage.take().empty());
        CHECK(module->time() == 4.0f);
        stage.must_answer = false;
        update(0.5f);
        CHECK(stage.take() == Texts{"talk on"});
        CHECK(module->time() == 4.5f);
    }
    SUBCASE("or is stopped") {
        module->stop();
        CHECK_FALSE(module->is_playing());
        update(5.0f);
        CHECK(stage.take().empty());
        module->play(cinematic); // From the start.
        update(1.0f);
        CHECK(stage.take() == Texts{"talk guard", "guard wave 0.0"});
    }
    SUBCASE("or destroyed") {
        module->destroy_cinematic(cinematic);
        CHECK_FALSE(module->is_playing());
        CHECK(module->sounds(cinematic).empty());
        module->play(cinematic);
        CHECK_FALSE(module->is_playing());
    }
}

TEST_CASE_FIXTURE(Fixture, "A skipped cinematic leaves all as if it had been played") {
    (void)play(k_scene);
    update(0.5f);
    SUBCASE("to its end") {
        module->skip(stage);
        CHECK(stage.take() ==
              Texts{"talk guard", "talk on", "event door", "event named", "guard fall 3.0 stays"});
        CHECK_FALSE(module->is_playing());
        // The first move's place, and then the second's turn.
        CHECK(stage.order == "pp");
        CHECK_FALSE(stage.places["guard"].position.has_value());
        check(*stage.places["guard"].rotation_degrees, {0.0f, 90.0f, 0.0f});
    }
    SUBCASE("or to where the player answers") {
        stage.waits = true;
        module->skip(stage);
        CHECK(stage.take() == Texts{"talk guard", "talk on", "guard wave 3.0"});
        CHECK(module->time() == 4.0f);
        module->skip(stage);
        CHECK(module->is_playing());
        stage.waits = false;
        module->skip(stage);
        CHECK_FALSE(module->is_playing());
    }
}

TEST_CASE_FIXTURE(Fixture, "The last thing may wait for a conversation's end") {
    (void)play("[talks.all]\nat = 1\nplace = \"x\"\nwait = \"end\"");
    stage.waits = true;
    update(5.0f);
    CHECK(stage.asked == Until::End);
    CHECK(module->is_playing());
    stage.waits = false;
    update(0.1f);
    CHECK_FALSE(module->is_playing());
}

TEST_CASE_FIXTURE(Fixture, "A mistake in a cinematic is said") {
    const std::vector<std::pair<std::string_view, std::string_view>> mistakes{
        {"", "give it a 'length'"},
        {"length = -1", "'length' must be a number"},
        {"lenght = 1", "no setting 'lenght'"},
        {"[shot.a]", "no table 'shot'"},
        {"[shots]\na = 1", "'shots.a' must be a table"},
        {"[shots.a]\npositions = [0, 0, 0]", "'shots.a' needs 'targets'"},
        {"[shots.a]\ntargets = [0, 0, 0]", "'shots.a' needs 'positions'"},
        {"[shots.a]\npositions = [0, 0]\ntargets = [0, 0, 0]", "'shots.a.positions' has 2"},
        {"[shots.a]\npositions = [0, 0, 0]\ntargets = [0, 0, 1]\nfov = 0", "from 1 to 170"},
        {"[shots.a]\npositions = [0, 0, 0]\ntargets = [0, 0, 1]\n"
         "[shots.b]\npositions = [0, 0, 0]\ntargets = [0, 0, 1]",
         "'shots.a' and 'shots.b' begin at the same time"},
        {"[shots.a]\nposition = [0, 0, 0]", "no setting 'shots.a.position'"},
        {"[shots.a.b]", "no table 'b' in 'shots.a'"},
        {"[moves.a]\nentity = \"x\"", "needs 'positions' or 'rotations'"},
        {"[moves.a]\nrotations = 1", "needs 'entity'"},
        {"[values.a]\ntimes = [0, 0]\nvalues = 1", "each later than the one before"},
        {"[values.a]\ntimes = [0, 1]\nvalues = [1, 2, 3]", "for each of the 2 'times' are 2"},
        {"[values.a]\nvalues = \"x\"", "'values.a.values' must be numbers"},
        {"[values.a]\nvalues = inf", "-1000000 to 1000000"},
        {"[values.a]\nvalues = 1\nease = \"x\"", "'values.a.ease'"},
        {"[lights.a]\nentity = \"x\"", "needs 'intensity' or 'colors'"},
        {"[clips.a]\nentity = \"x\"", "'clips.a' needs 'clip'"},
        {"[clips.a]\nentity = \"x\"\nclip = \"y\"\nloop = 1", "must be true or false"},
        {"[sounds.a]\nvolume = 1", "needs 'sound'"},
        {"[talks.a]\nwait = \"x\"", "\"line\" or \"end\""},
        {"length = 1\n[events.a]\nat = 2", "the last thing in it ends at 2"},
        {"length = 1\nreturn = 2", "'return' can't be more"},
        {"length = ", ""},
    };
    for (const auto& [text, expected] : mistakes) {
        const std::string said = mistake(text);
        CAPTURE(text);
        CAPTURE(said);
        CHECK(said != "none");
        CHECK(said.find(expected) != std::string::npos);
    }
}
