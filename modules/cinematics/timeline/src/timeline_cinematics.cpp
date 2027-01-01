// Cinematics as tables of what happens when (ADR 0197). Times are in seconds.
//
//     length = 12.0                # Or else until the last thing in it has happened.
//     return = 1.0                 # The camera goes back to the game's in the last second. 0 cuts.
//
//     [shots.door]                 # What the camera shows, until the next shot.
//     at = 0.0                     # When it begins. 0 by default, here and below.
//     times = [0, 4]               # Moments since then. Without them, one value for all of it.
//     positions = [0, 1.6, 4,      # Three numbers for each moment.
//                  0, 1.6, 2]
//     follow = "hero"              # Positions count from this entity. Optional, as all below.
//     targets = [0, 1, 0]          # What it looks at: one place, or one for each moment.
//     look_at = "guard"            # Targets count from this entity.
//     fov = [45, 30]               # Degrees: one, or one for each moment.
//     roll = [0, 5]
//     blend = 1.5                  # Seconds in which it comes from the last shot. 0 cuts.
//     ease = "smooth"              # Or "linear", or "step".
//
//     [moves.guard_turns]
//     entity = "guard"
//     times = [0, 2]
//     positions = [0, 0, 0,  0, 0, 2]
//     rotations = [0, 180]         # About the up axis, or three numbers for each moment.
//     blend = 0.5                  # Seconds in which it comes from where the entity was.
//
//     [clips.guard_waves]
//     entity = "guard"
//     clip = "wave"
//     fade = 0.3
//     speed = 1.0
//     loop = false
//     stay = false                 # Goes on after the end.
//
//     [faces.guard_smiles]         # Until the cinematic ends.
//     entity = "guard"
//     key = "smile"                # A shape key of its model.
//     times = [0, 0.5, 3, 4]
//     values = [0, 1, 1, 0]        # From 0 for none of it to 1 for all.
//
//     [lights.lamp_on]
//     entity = "lamp"
//     times = [0, 1]
//     intensity = [0, 2.5]
//     colors = [1, 1, 1,  1, 0.6, 0.3]
//
//     [sounds.creak]
//     sound = "assets:/sounds/creak.wav"
//     entity = "door"              # Heard from there.
//     group = "world"
//     volume = 1.0
//     loop = false                 # Until the cinematic ends.
//
//     [talks.who]                  # One for each line, and one more that ends the last.
//     place = "guard"              # Begins a conversation there. Without it, goes on a line.
//     wait = "line"                # Until the player goes past it, or "end" for the last line.
//
//     [events.opens]
//     event = "door_opens"         # For the game. The table's name by default.
//
//     [values.black]               # For the game, by the table's name.
//     times = [0, 1]
//     values = [1, 0]

#include "dream/cinematics/cinematics.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "track.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace cinematics;
using timeline::Ease;
using timeline::sample;
using timeline::Track;

constexpr float k_longest = 1e5f;

// What tables with moments share.
struct Timed {
    std::string name;
    float at = 0.0f;
    std::vector<float> times;
    Ease ease = Ease::Smooth;
    float blend = 0.0f;

    [[nodiscard]] float ends() const {
        return at + std::max(times.back(), blend);
    }
};

struct Shot : Timed {
    Track positions{.width = 3, .values = {}};
    Track targets{.width = 3, .values = {}};
    Track fov;
    Track roll;
    std::string follow;
    std::string look_at;
};

struct Move : Timed {
    std::string entity;
    Track positions{.width = 3, .values = {}};
    Track rotations{.width = 3, .values = {}};
};

struct Shown : Timed {
    std::string entity;
    std::string key;
    Track values;
};

struct Lit : Timed {
    std::string entity;
    Track intensity;
    Track colors{.width = 3, .values = {}};
};

struct Value : Timed {
    Track values;
};

// What happens at one moment.
struct Cue {
    enum class Kind : std::uint8_t { Clip, Sound, Talk, Event };
    float at = 0.0f;
    Kind kind = Kind::Event;
    // Whose, or what: a clip's entity, a sound, a place in a story or an event.
    std::string what;
    std::string clip;
    std::string entity;
    std::string group;
    float fade = 0.3f;
    float speed = 1.0f;
    float volume = 1.0f;
    bool loop = false;
    bool stays = false;
    std::optional<Until> until;
};

struct Cinematic {
    float length = 0.0f;
    float back = 0.0f;
    // Each by when it begins.
    std::vector<Shot> shots;
    std::vector<Move> moves;
    std::vector<Shown> faces;
    std::vector<Lit> lights;
    std::vector<Value> values;
    std::vector<Cue> cues;
    std::vector<std::string> sounds;
};

core::Vec3 vector(const std::array<float, 3>& numbers) {
    return {numbers[0], numbers[1], numbers[2]};
}

// Reads a cinematic, and keeps the first mistake.
class Reader {
public:
    explicit Reader(const core::Config& config) : m_config(config) {}

    core::Result<Cinematic> read() {
        constexpr std::array<std::string_view, 9> tables{
            "shots", "moves", "clips", "faces", "lights", "sounds", "talks", "events", "values"};
        for (const std::string_view table : m_config.tables_in("")) {
            if (std::ranges::find(tables, table) == tables.end()) {
                fail(std::format("there is no table '{}' in a cinematic", table));
            }
        }
        for (const std::string_view key : m_config.keys_in("")) {
            if (key != "length" && key != "return") {
                fail(std::format("there is no setting '{}'", key));
            }
        }
        each("shots",
             [this](const std::string& table, std::string_view name) { read_shot(table, name); });
        each("moves",
             [this](const std::string& table, std::string_view name) { read_move(table, name); });
        each("faces", [this](const std::string& table, std::string_view name) {
            known(table, {"at", "times", "ease", "entity", "key", "values"});
            Shown face;
            timed(table, name, face);
            needed(table, "entity", face.entity);
            needed(table, "key", face.key);
            track(table, "values", face, face.values, true);
            m_made.faces.push_back(std::move(face));
        });
        each("lights",
             [this](const std::string& table, std::string_view name) { read_light(table, name); });
        each("values", [this](const std::string& table, std::string_view name) {
            known(table, {"at", "times", "ease", "values"});
            Value value;
            timed(table, name, value);
            track(table, "values", value, value.values, true);
            m_made.values.push_back(std::move(value));
        });
        each("clips",
             [this](const std::string& table, std::string_view /*name*/) { read_clip(table); });
        each("sounds",
             [this](const std::string& table, std::string_view /*name*/) { read_sound(table); });
        each("talks",
             [this](const std::string& table, std::string_view /*name*/) { read_talk(table); });
        each("events", [this](const std::string& table, std::string_view name) {
            known(table, {"at", "event"});
            Cue cue{.kind = Cue::Kind::Event, .what = std::string(name)};
            number(table, "at", cue.at, 0.0f, k_longest);
            text(table, "event", cue.what);
            m_made.cues.push_back(std::move(cue));
        });
        finish();
        if (m_failed.has_value()) {
            return *m_failed;
        }
        return std::move(m_made);
    }

private:
    template <typename Read> void each(const std::string& kind, Read&& read) {
        for (const std::string_view key : m_config.keys_in(kind)) {
            fail(std::format("'{}.{}' must be a table, such as [{}.{}]", kind, key, kind, key));
        }
        for (const std::string_view name : m_config.tables_in(kind)) {
            const std::string table = std::format("{}.{}", kind, name);
            for (const std::string_view inside : m_config.tables_in(table)) {
                fail(std::format("there is no table '{}' in '{}'", inside, table));
            }
            read(table, name);
        }
    }

    void read_shot(const std::string& table, std::string_view name) {
        known(table, {"at", "times", "ease", "blend", "positions", "targets", "fov", "roll",
                      "follow", "look_at"});
        Shot shot;
        timed(table, name, shot);
        text(table, "follow", shot.follow);
        text(table, "look_at", shot.look_at);
        track(table, "positions", shot, shot.positions, true);
        track(table, "targets", shot, shot.targets, shot.look_at.empty());
        track(table, "fov", shot, shot.fov, false);
        track(table, "roll", shot, shot.roll, false);
        for (const float fov : shot.fov.values) {
            if (fov < 1.0f || fov > 170.0f) {
                fail(std::format("'{}.fov' must be from 1 to 170 degrees", table));
            }
        }
        m_made.shots.push_back(std::move(shot));
    }

    void read_move(const std::string& table, std::string_view name) {
        known(table, {"at", "times", "ease", "blend", "entity", "positions", "rotations"});
        Move move;
        timed(table, name, move);
        needed(table, "entity", move.entity);
        track(table, "positions", move, move.positions, false);
        // One number for each moment turns it about the up axis.
        const std::size_t turns = numbers(table, "rotations").size();
        if (turns == 1 || turns == move.times.size()) {
            Track about;
            track(table, "rotations", move, about, false);
            for (const float degrees : about.values) {
                move.rotations.values.insert(move.rotations.values.end(), {0.0f, degrees, 0.0f});
            }
        } else {
            track(table, "rotations", move, move.rotations, false);
        }
        if (move.positions.empty() && move.rotations.empty()) {
            fail(std::format("'{}' needs 'positions' or 'rotations'", table));
        }
        m_made.moves.push_back(std::move(move));
    }

    void read_light(const std::string& table, std::string_view name) {
        known(table, {"at", "times", "ease", "entity", "intensity", "colors"});
        Lit light;
        timed(table, name, light);
        needed(table, "entity", light.entity);
        track(table, "intensity", light, light.intensity, false);
        track(table, "colors", light, light.colors, false);
        if (light.intensity.empty() && light.colors.empty()) {
            fail(std::format("'{}' needs 'intensity' or 'colors'", table));
        }
        m_made.lights.push_back(std::move(light));
    }

    void read_clip(const std::string& table) {
        known(table, {"at", "entity", "clip", "fade", "speed", "loop", "stay"});
        Cue cue{.kind = Cue::Kind::Clip};
        number(table, "at", cue.at, 0.0f, k_longest);
        needed(table, "entity", cue.what);
        needed(table, "clip", cue.clip);
        number(table, "fade", cue.fade, 0.0f, 60.0f);
        number(table, "speed", cue.speed, -100.0f, 100.0f);
        flag(table, "loop", cue.loop);
        flag(table, "stay", cue.stays);
        m_made.cues.push_back(std::move(cue));
    }

    void read_sound(const std::string& table) {
        known(table, {"at", "sound", "entity", "group", "volume", "loop"});
        Cue cue{.kind = Cue::Kind::Sound};
        number(table, "at", cue.at, 0.0f, k_longest);
        needed(table, "sound", cue.what);
        text(table, "entity", cue.entity);
        text(table, "group", cue.group);
        number(table, "volume", cue.volume, 0.0f, 10.0f);
        flag(table, "loop", cue.loop);
        if (std::ranges::find(m_made.sounds, cue.what) == m_made.sounds.end()) {
            m_made.sounds.push_back(cue.what);
        }
        m_made.cues.push_back(std::move(cue));
    }

    void read_talk(const std::string& table) {
        known(table, {"at", "place", "wait"});
        Cue cue{.kind = Cue::Kind::Talk};
        number(table, "at", cue.at, 0.0f, k_longest);
        text(table, "place", cue.what);
        std::string wait;
        text(table, "wait", wait);
        if (wait == "line") {
            cue.until = Until::Line;
        } else if (wait == "end") {
            cue.until = Until::End;
        } else if (!wait.empty()) {
            fail(std::format("'{}.wait' must be \"line\" or \"end\"", table));
        }
        m_made.cues.push_back(std::move(cue));
    }

    void finish() {
        const auto by_start = [](const auto& one, const auto& other) { return one.at < other.at; };
        std::ranges::stable_sort(m_made.shots, by_start);
        std::ranges::stable_sort(m_made.moves, by_start);
        std::ranges::stable_sort(m_made.faces, by_start);
        std::ranges::stable_sort(m_made.lights, by_start);
        std::ranges::stable_sort(m_made.values, by_start);
        std::ranges::stable_sort(m_made.cues, by_start);
        for (std::size_t i = 1; i < m_made.shots.size(); ++i) {
            if (m_made.shots[i].at == m_made.shots[i - 1].at) {
                fail(std::format("'shots.{}' and 'shots.{}' begin at the same time",
                                 m_made.shots[i - 1].name, m_made.shots[i].name));
            }
        }

        float ends = 0.0f;
        const auto count = [&](const auto& all) {
            for (const auto& one : all) {
                ends = std::max(ends, one.ends());
            }
        };
        count(m_made.shots);
        count(m_made.moves);
        count(m_made.faces);
        count(m_made.lights);
        count(m_made.values);
        for (const Cue& cue : m_made.cues) {
            ends = std::max(ends, cue.at);
        }
        m_made.length = ends;
        number("", "length", m_made.length, 0.0f, k_longest);
        if (m_made.length < ends) {
            fail(std::format("'length' is {}, and the last thing in it ends at {}", m_made.length,
                             ends));
        }
        number("", "return", m_made.back, 0.0f, k_longest);
        if (m_made.back > m_made.length) {
            fail("'return' can't be more than 'length'");
        }
        if (m_made.length <= 0.0f) {
            fail("it is over as it begins: give it a 'length'");
        }
    }

    void timed(const std::string& table, std::string_view name, Timed& into) {
        into.name = std::string(name);
        number(table, "at", into.at, 0.0f, k_longest);
        number(table, "blend", into.blend, 0.0f, k_longest);
        std::string ease = "smooth";
        text(table, "ease", ease);
        if (ease == "linear") {
            into.ease = Ease::Linear;
        } else if (ease == "step") {
            into.ease = Ease::Step;
        } else if (ease != "smooth") {
            fail(std::format("'{}.ease' must be \"smooth\", \"linear\" or \"step\"", table));
        }
        into.times = numbers(table, "times");
        if (into.times.empty()) {
            into.times = {0.0f};
        }
        for (std::size_t i = 0; i < into.times.size(); ++i) {
            if (into.times[i] < 0.0f || into.times[i] > k_longest ||
                (i > 0 && into.times[i] <= into.times[i - 1])) {
                fail(std::format("'{}.times' must be from 0 on, each later than the one before",
                                 table));
                return;
            }
        }
    }

    // One value for each of the moments, or one for all of them.
    void track(const std::string& table, const char* name, const Timed& of, Track& into,
               bool needs) {
        into.values = numbers(table, name);
        const std::size_t moments = of.times.size();
        if (into.values.empty()) {
            if (needs) {
                fail(std::format("'{}' needs '{}'", table, name));
            }
            return;
        }
        if (into.values.size() == into.width) {
            const std::vector<float> one = into.values;
            for (std::size_t i = 1; i < moments; ++i) {
                into.values.insert(into.values.end(), one.begin(), one.end());
            }
        } else if (into.values.size() != into.width * moments) {
            fail(std::format("'{}.{}' has {} numbers, and {} for each of the {} 'times' are {}",
                             table, name, into.values.size(), into.width, moments,
                             into.width * moments));
        }
    }

    void known(const std::string& table, std::initializer_list<std::string_view> names) {
        for (const std::string_view key : m_config.keys_in(table)) {
            if (std::ranges::find(names, key) == names.end()) {
                fail(std::format("there is no setting '{}.{}'", table, key));
            }
        }
    }
    static std::string key_of(const std::string& table, const char* name) {
        return table.empty() ? std::string(name) : std::format("{}.{}", table, name);
    }
    std::vector<float> numbers(const std::string& table, const char* name) {
        const std::string key = key_of(table, name);
        std::vector<float> read;
        if (!m_config.contains(key)) {
            return read;
        }
        if (const auto one = m_config.get_float(key); one.has_value()) {
            read.push_back(static_cast<float>(*one));
        } else if (const auto list = m_config.get_float_list(key); list.has_value()) {
            for (const double value : *list) {
                read.push_back(static_cast<float>(value));
            }
        } else {
            fail(std::format("'{}' must be numbers", key));
        }
        if (!std::ranges::all_of(read, [](float value) { return std::abs(value) <= 1e6f; })) {
            fail(std::format("'{}' must be numbers from -1000000 to 1000000", key));
        }
        return read;
    }
    void number(const std::string& table, const char* name, float& into, float least, float most) {
        const std::string key = key_of(table, name);
        if (!m_config.contains(key)) {
            return;
        }
        const auto value = m_config.get_float(key);
        if (!value.has_value() || !(*value >= least && *value <= most)) {
            fail(std::format("'{}' must be a number from {} to {}", key, least, most));
            return;
        }
        into = static_cast<float>(*value);
    }
    void flag(const std::string& table, const char* name, bool& into) {
        const std::string key = key_of(table, name);
        if (m_config.contains(key)) {
            const auto value = m_config.get_bool(key);
            if (!value.has_value()) {
                fail(std::format("'{}' must be true or false", key));
            }
            into = value.value_or(into);
        }
    }
    void text(const std::string& table, const char* name, std::string& into) {
        const std::string key = key_of(table, name);
        if (m_config.contains(key)) {
            const auto value = m_config.get_string(key);
            if (!value.has_value()) {
                fail(std::format("'{}' must be text", key));
            }
            into = std::string(value.value_or(into));
        }
    }
    void needed(const std::string& table, const char* name, std::string& into) {
        text(table, name, into);
        if (into.empty()) {
            fail(std::format("'{}' needs '{}'", table, name));
        }
    }
    void fail(std::string message) {
        if (!m_failed.has_value()) {
            m_failed = core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
        }
    }

    const core::Config& m_config;
    Cinematic m_made;
    std::optional<core::Error> m_failed;
};

class TimelineCinematics final : public Cinematics {
public:
    [[nodiscard]] core::Result<CinematicHandle> create_cinematic(std::string_view text) override {
        const core::Result<core::Config> config = core::Config::parse(text);
        if (!config.has_value()) {
            return config.error();
        }
        core::Result<Cinematic> made = Reader(config.value()).read();
        if (!made.has_value()) {
            return made.error();
        }
        const auto handle =
            m_cinematics.create(std::make_shared<const Cinematic>(std::move(made).value()));
        return CinematicHandle{.index = handle.index, .generation = handle.generation};
    }

    void destroy_cinematic(CinematicHandle cinematic) override {
        const auto* const found = m_cinematics.get(pooled(cinematic));
        if (found == nullptr) {
            return;
        }
        if (*found == m_now) {
            stop();
        }
        m_cinematics.destroy(pooled(cinematic));
    }

    [[nodiscard]] std::span<const std::string> sounds(CinematicHandle cinematic) const override {
        const auto* const found = m_cinematics.get(pooled(cinematic));
        return found == nullptr ? std::span<const std::string>{} : (*found)->sounds;
    }

    [[nodiscard]] float length(CinematicHandle cinematic) const override {
        const auto* const found = m_cinematics.get(pooled(cinematic));
        return found == nullptr ? 0.0f : (*found)->length;
    }

    void play(CinematicHandle cinematic) override {
        stop();
        const auto* const found = m_cinematics.get(pooled(cinematic));
        if (found == nullptr) {
            return;
        }
        m_now = *found;
        m_moved.assign(m_now->moves.size(), Progress::Waits);
        m_lit.assign(m_now->lights.size(), Progress::Waits);
    }

    void stop() override {
        m_now.reset();
        m_time = 0.0f;
        m_next = 0;
        m_until.reset();
    }

    void update(float seconds, Stage& stage) override {
        if (m_now != nullptr) {
            go_to(m_time + std::max(seconds, 0.0f), false, stage);
        }
    }

    void skip(Stage& stage) override {
        if (m_now != nullptr) {
            go_to(m_now->length, true, stage);
        }
    }

    [[nodiscard]] bool is_playing() const override {
        return m_now != nullptr;
    }

    [[nodiscard]] float time() const override {
        return m_time;
    }

private:
    enum class Progress : std::uint8_t { Waits, Plays, Over };
    using Pool = core::HandlePool<std::shared_ptr<const Cinematic>>;

    static core::Handle<std::shared_ptr<const Cinematic>> pooled(CinematicHandle cinematic) {
        return {.index = cinematic.index, .generation = cinematic.generation};
    }

    // Time goes on to `to`, or only until the player has to do something.
    void go_to(float to, bool skips, Stage& stage) {
        const Cinematic& now = *m_now;
        to = std::min(to, now.length);
        bool held = m_until.has_value() && stage.is_waiting(*m_until);
        if (held) {
            to = m_time;
        } else {
            m_until.reset();
        }

        // By entity, those of the clips that are still to be seen after a skip.
        std::map<std::string_view, const Cue*> clips;
        while (!held && m_next < now.cues.size() && now.cues[m_next].at <= to) {
            const Cue& cue = now.cues[m_next];
            if (cue.kind == Cue::Kind::Talk) {
                if (!stage.talk(cue.what)) {
                    to = cue.at;
                    break;
                }
                if (cue.until.has_value() && stage.is_waiting(*cue.until)) {
                    m_until = cue.until;
                    to = cue.at;
                    held = true;
                }
            } else if (cue.kind == Cue::Kind::Event) {
                stage.event(cue.what);
            } else if (cue.kind == Cue::Kind::Sound) {
                if (!skips) {
                    stage.sound(Sound{.sound = cue.what,
                                      .entity = cue.entity,
                                      .group = cue.group,
                                      .volume = cue.volume,
                                      .loop = cue.loop});
                }
            } else {
                clips.insert_or_assign(cue.what, &cue);
            }
            ++m_next;
        }
        // Not back, for a cue that had to wait past its time.
        m_time = std::max(to, m_time);
        for (const auto& [entity, cue] : clips) {
            stage.clip(Clip{.entity = entity,
                            .clip = cue->clip,
                            .fade_seconds = skips ? 0.0f : cue->fade,
                            .speed = cue->speed,
                            .loop = cue->loop,
                            .stays = cue->stays},
                       m_time - cue->at);
        }
        show(stage);
        if (!held && m_time >= now.length && m_next == now.cues.size()) {
            stop();
        }
    }

    // What the camera, the people, the lights and the values are at this moment.
    void show(Stage& stage) {
        const Cinematic& now = *m_now;
        for_each_begun(now.moves, m_moved, [&](const Move& move, float time, bool begins) {
            const float since = time - move.at;
            Placement placement{.weight = weight_of(move.blend, since), .begins = begins};
            if (!move.positions.empty()) {
                placement.position = vector(sample(move.positions, move.times, move.ease, since));
            }
            if (!move.rotations.empty()) {
                placement.rotation_degrees =
                    vector(sample(move.rotations, move.times, move.ease, since));
            }
            stage.place(move.entity, placement);
        });
        for_each_begun(now.lights, m_lit, [&](const Lit& light, float time, bool /*begins*/) {
            const float since = time - light.at;
            Light shines;
            if (!light.intensity.empty()) {
                shines.intensity = sample(light.intensity, light.times, light.ease, since)[0];
            }
            if (!light.colors.empty()) {
                shines.color = vector(sample(light.colors, light.times, light.ease, since));
            }
            stage.light(light.entity, shines);
        });
        // One that begins later goes over an earlier one of the same key.
        for (const Shown& face : now.faces) {
            if (face.at <= m_time) {
                stage.face(face.entity, face.key,
                           sample(face.values, face.times, face.ease, m_time - face.at)[0]);
            }
        }
        for (const Value& value : now.values) {
            stage.value(value.name,
                        sample(value.values, value.times, value.ease, m_time - value.at)[0]);
        }

        const auto later = std::ranges::upper_bound(now.shots, m_time, {}, &Shot::at);
        if (later == now.shots.begin()) {
            return; // None has begun.
        }
        const auto shot = later - 1;
        Framing framing{.view = view_of(*shot), .before = {}};
        const float weight = weight_of(shot->blend, m_time - shot->at);
        if (shot == now.shots.begin()) {
            framing.share = weight;
        } else if (weight < 1.0f) {
            framing.before = view_of(*(shot - 1));
            framing.weight = weight;
        }
        if (now.back > 0.0f) {
            framing.share *= 1.0f - weight_of(now.back, m_time - (now.length - now.back));
        }
        stage.frame(framing);
    }

    // Those that go on now, and each once more as it ends. An entity has one at a time: the one
    // that began last.
    template <typename Item, typename Show> void for_each_begun(const std::vector<Item>& items,
                                                                std::vector<Progress>& progress,
                                                                Show&& show_item) {
        for (std::size_t i = 0; i < items.size() && items[i].at <= m_time; ++i) {
            if (progress[i] == Progress::Over) {
                continue;
            }
            const auto next =
                std::find_if(items.begin() + static_cast<std::ptrdiff_t>(i) + 1, items.end(),
                             [&](const Item& other) { return other.entity == items[i].entity; });
            const bool replaced = next != items.end() && next->at <= m_time;
            // It leaves the entity as it was when the next began, which may change less of it.
            show_item(items[i], replaced ? next->at : m_time, progress[i] == Progress::Waits);
            progress[i] = replaced || m_time >= items[i].ends() ? Progress::Over : Progress::Plays;
        }
    }

    [[nodiscard]] static float weight_of(float blend, float since) {
        if (since >= blend) {
            return 1.0f;
        }
        const float t = std::max(since / blend, 0.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    [[nodiscard]] View view_of(const Shot& shot) const {
        const float since = m_time - shot.at;
        const auto at = [&](const Track& track) {
            return sample(track, shot.times, shot.ease, since);
        };
        View view{.position = vector(at(shot.positions)),
                  .follow = shot.follow,
                  .target = {},
                  .look_at = shot.look_at};
        if (!shot.targets.empty()) {
            view.target = vector(at(shot.targets));
        }
        if (!shot.fov.empty()) {
            view.vertical_fov_degrees = at(shot.fov)[0];
        }
        if (!shot.roll.empty()) {
            view.roll_degrees = at(shot.roll)[0];
        }
        return view;
    }

    Pool m_cinematics;
    // Kept, as it may be destroyed while it plays.
    std::shared_ptr<const Cinematic> m_now;
    float m_time = 0.0f;
    // Into its cues: the first that hasn't come.
    std::size_t m_next = 0;
    std::optional<Until> m_until;
    std::vector<Progress> m_moved;
    std::vector<Progress> m_lit;
};

core::Result<std::unique_ptr<Cinematics>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Cinematics>{std::make_unique<TimelineCinematics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_cinematics_timeline(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Cinematics>{.name = "timeline", .create = &create});
}

} // namespace dream::modules
