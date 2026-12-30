// Music in layers (ADR 0182): a piece is several sounds of the same length that play at once, each
// as loud as one of the game's values has it. A piece gives way to another on a beat, a bar or its
// end.
//
//     [values]
//     tension = 0.0               # What the game sets, and what it is at first.
//
//     [pieces.explore]
//     tempo = 90.0                # Beats per minute.
//     beats = 4                   # In a bar.
//     bars = 16                   # How long it is. Only needed to change or go on at its end.
//     changes = "bar"             # When another may take its place: "now", "beat", "bar" or "end".
//     fade = 2.0                  # Seconds in which it fades as another begins.
//     loop = true
//     next = "explore"            # What follows once it ends, without a loop.
//
//     [pieces.explore.layers.drums]
//     sound = "assets:/music/explore_drums.flac"
//     volume = 0.8
//     by = "tension"              # Silent while it is at `from`, and full from `to` on.
//     from = 0.3
//     to = 0.7
//     fade = 1.0                  # Seconds in which it follows.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/music/music.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace music;

enum class Changes : std::uint8_t { Now, Beat, Bar, End };

// How long before a change the player is told, in seconds, so that a slow frame isn't too late, and
// the least that it needs.
constexpr double k_ahead = 0.25;
constexpr double k_least = 0.05;

struct LayerRules {
    float volume = 1.0f;
    // Into the values, or empty for a layer that always plays.
    std::string by;
    float from = 0.0f;
    float to = 1.0f;
    float fade = 1.0f;
};

struct Piece {
    std::string name;
    double beat = 0.5;
    double bar = 2.0;
    // Without `bars` it is unknown.
    std::optional<double> length;
    Changes changes = Changes::Bar;
    float fade = 1.0f;
    bool looping = true;
    std::string next;
    // Into Score::layers and Score::rules, which go together.
    std::size_t first = 0;
    std::size_t count = 0;
};

struct Score {
    std::map<std::string, float, std::less<>> values;
    std::vector<Piece> pieces;
    std::vector<Layer> layers;
    std::vector<LayerRules> rules;

    [[nodiscard]] const Piece* find(std::string_view name) const {
        const auto found = std::ranges::find(pieces, name, &Piece::name);
        return found == pieces.end() ? nullptr : &*found;
    }
};

// Reads a score, and keeps the first mistake.
class Reader {
public:
    explicit Reader(const core::Config& config) : m_config(config) {}

    core::Result<Score> read(std::uint32_t& next_id) {
        for (const std::string_view table : m_config.tables_in("")) {
            if (table != "values" && table != "pieces") {
                fail(std::format("there is no table '{}' in a score", table));
            }
        }
        for (const std::string_view name : m_config.keys_in("values")) {
            float value = 0.0f;
            number("values", std::string(name).c_str(), value, -1e6f, 1e6f);
            m_score.values.emplace(name, value);
        }
        for (const std::string_view name : m_config.tables_in("pieces")) {
            read_piece(name, next_id);
        }
        if (m_score.pieces.empty()) {
            fail("a score needs a table such as [pieces.calm]");
        }
        for (const Piece& piece : m_score.pieces) {
            if (!piece.next.empty() && m_score.find(piece.next) == nullptr) {
                fail(std::format("'pieces.{}.next': there is no piece '{}'", piece.name,
                                 piece.next));
            }
        }
        if (m_failed.has_value()) {
            return *m_failed;
        }
        return std::move(m_score);
    }

private:
    void read_piece(std::string_view name, std::uint32_t& next_id) {
        const std::string table = std::format("pieces.{}", name);
        known(table, {"tempo", "beats", "bars", "changes", "fade", "loop", "next"});
        Piece piece{.name = std::string(name), .first = m_score.layers.size()};
        float tempo = 120.0f;
        float beats = 4.0f;
        float bars = 0.0f;
        number(table, "tempo", tempo, 1.0f, 1000.0f);
        number(table, "beats", beats, 1.0f, 64.0f);
        number(table, "bars", bars, 0.0f, 1e5f);
        number(table, "fade", piece.fade, 0.0f, 600.0f);
        flag(table, "loop", piece.looping);
        piece.beat = 60.0 / static_cast<double>(tempo);
        piece.bar = piece.beat * static_cast<double>(beats);
        if (bars > 0.0f) {
            piece.length = piece.bar * static_cast<double>(bars);
        }
        std::string changes = "bar";
        text(table, "changes", changes);
        if (changes == "now") {
            piece.changes = Changes::Now;
        } else if (changes == "beat") {
            piece.changes = Changes::Beat;
        } else if (changes == "end") {
            piece.changes = Changes::End;
        } else if (changes != "bar") {
            fail(std::format("'{}.changes' must be \"now\", \"beat\", \"bar\" or \"end\"", table));
        }
        text(table, "next", piece.next);
        if ((piece.changes == Changes::End || !piece.looping) && !piece.length.has_value()) {
            fail(std::format("'{}' needs 'bars', to know when it ends", table));
        }
        if (piece.looping && !piece.next.empty()) {
            fail(std::format("'{}.next' is for a piece with loop = false", table));
        }
        for (const std::string_view inside : m_config.tables_in(table)) {
            if (inside != "layers") {
                fail(std::format("there is no table '{}' in '{}'", inside, table));
            }
        }
        for (const std::string_view layer : m_config.tables_in(table + ".layers")) {
            read_layer(piece, table, layer, next_id);
        }
        piece.count = m_score.layers.size() - piece.first;
        if (piece.count == 0) {
            fail(std::format("'{}' needs a table such as [{}.layers.base]", table, table));
        }
        m_score.pieces.push_back(std::move(piece));
    }

    void read_layer(const Piece& piece, const std::string& above, std::string_view name,
                    std::uint32_t& next_id) {
        const std::string table = std::format("{}.layers.{}", above, name);
        known(table, {"sound", "volume", "by", "from", "to", "fade"});
        Layer layer{.id = ++next_id, .piece = piece.name, .name = std::string(name)};
        LayerRules rules;
        text(table, "sound", layer.sound);
        if (layer.sound.empty()) {
            fail(std::format("'{}' needs a 'sound'", table));
        }
        number(table, "volume", rules.volume, 0.0f, 10.0f);
        number(table, "fade", rules.fade, 0.0f, 600.0f);
        number(table, "from", rules.from, -1e6f, 1e6f);
        number(table, "to", rules.to, -1e6f, 1e6f);
        text(table, "by", rules.by);
        if (!rules.by.empty() && !m_score.values.contains(rules.by)) {
            fail(std::format("'{}.by': there is no value '{}' in [values]", table, rules.by));
        }
        if (rules.from == rules.to) {
            fail(std::format("'{}': 'from' and 'to' can't be the same", table));
        }
        m_score.layers.push_back(std::move(layer));
        m_score.rules.push_back(std::move(rules));
    }

    void known(const std::string& table, std::initializer_list<std::string_view> names) {
        for (const std::string_view key : m_config.keys_in(table)) {
            if (std::ranges::find(names, key) == names.end()) {
                fail(std::format("there is no setting '{}.{}'", table, key));
            }
        }
    }
    void number(const std::string& table, const char* name, float& into, float least, float most) {
        const std::string key = std::format("{}.{}", table, name);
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
        const std::string key = std::format("{}.{}", table, name);
        if (m_config.contains(key)) {
            const auto value = m_config.get_bool(key);
            if (!value.has_value()) {
                fail(std::format("'{}' must be true or false", key));
            }
            into = value.value_or(into);
        }
    }
    void text(const std::string& table, const char* name, std::string& into) {
        const std::string key = std::format("{}.{}", table, name);
        if (m_config.contains(key)) {
            const auto value = m_config.get_string(key);
            if (!value.has_value()) {
                fail(std::format("'{}' must be text", key));
            }
            into = std::string(value.value_or(into));
        }
    }
    void fail(std::string message) {
        if (!m_failed.has_value()) {
            m_failed = core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
        }
    }

    const core::Config& m_config;
    Score m_score;
    std::optional<core::Error> m_failed;
};

class LayersMusic final : public Music {
public:
    [[nodiscard]] core::Result<ScoreHandle> create_score(std::string_view text) override {
        const core::Result<core::Config> config = core::Config::parse(text);
        if (!config.has_value()) {
            return config.error();
        }
        core::Result<Score> score = Reader(config.value()).read(m_last_id);
        if (!score.has_value()) {
            return score.error();
        }
        const auto handle =
            m_scores.create(std::make_shared<const Score>(std::move(score).value()));
        return ScoreHandle{.index = handle.index, .generation = handle.generation};
    }

    [[nodiscard]] std::span<const Layer> layers(ScoreHandle score) const override {
        const auto* const found = m_scores.get(pooled(score));
        return found == nullptr ? std::span<const Layer>{} : (*found)->layers;
    }

    void destroy_score(ScoreHandle score) override {
        const auto* const found = m_scores.get(pooled(score));
        if (found == nullptr) {
            return;
        }
        if (m_next.has_value() && m_next->score == *found) {
            m_next.reset();
        }
        if (m_now.has_value() && m_now->score == *found) {
            m_stopping = 0.0f;
        }
        m_scores.destroy(pooled(score));
    }

    [[nodiscard]] bool play(ScoreHandle score, std::string_view piece) override {
        const auto* const found = m_scores.get(pooled(score));
        if (found == nullptr) {
            return false;
        }
        const Piece* const wanted =
            piece.empty() ? &(*found)->pieces.front() : (*found)->find(piece);
        if (wanted == nullptr) {
            return false;
        }
        if (m_now.has_value() && m_now->piece == wanted && !m_stopping.has_value()) {
            m_next.reset(); // Back to it before it has given way.
            return true;
        }
        m_next = Turn{.score = *found, .piece = wanted};
        return true;
    }

    void stop(float fade_seconds) override {
        m_next.reset();
        if (m_now.has_value()) {
            m_stopping = std::max(fade_seconds, 0.0f);
        }
    }

    bool set(std::string_view value, float to) override {
        if (const auto found = m_values.find(value); found != m_values.end()) {
            found->second = to;
        } else {
            m_values.emplace(std::string(value), to);
        }
        bool used = false;
        m_scores.for_each([&](auto, const std::shared_ptr<const Score>& score) {
            used = used || score->values.contains(value);
        });
        return used;
    }

    void update(double now, Player& player) override {
        if (m_stopping.has_value() && m_now.has_value()) {
            quiet(*m_now, now + static_cast<double>(*m_stopping), *m_stopping, player);
            m_now.reset();
        }
        m_stopping.reset();

        // One that ends by itself.
        if (m_now.has_value() && !m_now->piece->looping && !m_next.has_value()) {
            const double ends = m_now->began + *m_now->piece->length;
            if (!m_now->piece->next.empty()) {
                m_next =
                    Turn{.score = m_now->score, .piece = m_now->score->find(m_now->piece->next)};
            } else if (now >= ends) {
                m_now.reset();
            }
        }

        if (m_next.has_value()) {
            const double at = change_at(now);
            if (at <= now + k_ahead) {
                change(at, player);
            }
        }
        if (m_now.has_value()) {
            follow(*m_now, player);
        }
    }

    [[nodiscard]] std::string describe() const override {
        std::string text = m_now.has_value() ? m_now->piece->name : std::string();
        if (m_next.has_value()) {
            text += " > " + m_next->piece->name;
        }
        return text;
    }

private:
    using Scores = core::HandlePool<std::shared_ptr<const Score>>;

    struct Turn {
        // Kept, as the score may be destroyed while it plays.
        std::shared_ptr<const Score> score;
        const Piece* piece = nullptr;
        double began = 0.0;
        // What each layer was last told.
        std::vector<float> levels;
    };

    static core::Handle<std::shared_ptr<const Score>> pooled(ScoreHandle score) {
        return {.index = score.index, .generation = score.generation};
    }

    [[nodiscard]] float level_of(const Score& score, const LayerRules& rules) const {
        if (rules.by.empty()) {
            return rules.volume;
        }
        const auto set = m_values.find(rules.by);
        const float value =
            set != m_values.end() ? set->second : score.values.find(rules.by)->second;
        const float part = std::clamp((value - rules.from) / (rules.to - rules.from), 0.0f, 1.0f);
        // Two that take turns stay as loud together as each is.
        return rules.volume * std::sqrt(part);
    }

    [[nodiscard]] double change_at(double now) const {
        const double soonest = now + k_least;
        if (!m_now.has_value()) {
            return soonest;
        }
        const Piece& piece = *m_now->piece;
        if (!piece.looping) {
            // Not past its end, whatever else.
            const double ends = m_now->began + *piece.length;
            if (piece.changes == Changes::End || ends <= soonest) {
                return std::max(ends, soonest);
            }
        }
        const double unit = piece.changes == Changes::Now    ? 0.0
                            : piece.changes == Changes::Beat ? piece.beat
                            : piece.changes == Changes::Bar  ? piece.bar
                                                             : *piece.length;
        if (unit == 0.0) {
            return soonest;
        }
        const double gone = std::max(soonest - m_now->began, 0.0);
        // Not before it has begun, and with a little slack for one that is right on time.
        const double at = m_now->began + std::max(std::ceil(gone / unit - 1e-9), 1.0) * unit;
        return piece.looping ? at : std::min(at, m_now->began + *piece.length);
    }

    void change(double at, Player& player) {
        if (m_now.has_value()) {
            quiet(*m_now, at + static_cast<double>(m_now->piece->fade), m_now->piece->fade, player);
        }
        m_now = std::move(m_next);
        m_next.reset();
        m_now->began = at;
        const Piece& piece = *m_now->piece;
        for (std::size_t i = 0; i < piece.count; ++i) {
            const float level = level_of(*m_now->score, m_now->score->rules[piece.first + i]);
            player.start(m_now->score->layers[piece.first + i], at, piece.looping, level);
            m_now->levels.push_back(level);
        }
    }

    static void quiet(const Turn& turn, double when, float fade, Player& player) {
        for (std::size_t i = 0; i < turn.piece->count; ++i) {
            player.stop(turn.score->layers[turn.piece->first + i].id, when, fade);
        }
    }

    void follow(Turn& turn, Player& player) const {
        for (std::size_t i = 0; i < turn.levels.size(); ++i) {
            const LayerRules& rules = turn.score->rules[turn.piece->first + i];
            const float level = level_of(*turn.score, rules);
            if (std::abs(level - turn.levels[i]) > 0.005f ||
                (level == 0.0f && turn.levels[i] != 0.0f)) {
                turn.levels[i] = level;
                player.fade(turn.score->layers[turn.piece->first + i].id, level, rules.fade);
            }
        }
    }

    Scores m_scores;
    std::map<std::string, float, std::less<>> m_values;
    std::optional<Turn> m_now;
    std::optional<Turn> m_next;
    // The seconds to fade in, once told to stop.
    std::optional<float> m_stopping;
    std::uint32_t m_last_id = 0;
};

core::Result<std::unique_ptr<Music>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Music>{std::make_unique<LayersMusic>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_music_layers(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Music>{.name = "layers", .create = &create});
}

} // namespace dream::modules
