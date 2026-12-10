// Leaderboards kept in the game's user folder (ADR 0095), for games without a store's, and to try
// a game's leaderboards before it has one. The configuration lists the boards, and can put other
// players' scores on them, to see the player ranked among others:
//
//     [leaderboards.local]
//     player = "You"                       # The player's name on the boards; "Player" if unset.
//
//     [leaderboards.local.boards.distance]
//     order = "highest"                    # Or "lowest", for times; "highest" if unset.
//     others = ["Ana 1200", "Bo 800"]      # A name, a space, a score.
//
// As a store's, a board keeps the player's best score only; it is saved in
// user:/leaderboards_local.txt, one line per board: its name and the score. Results arrive at the
// next poll, as a store's would arrive later. Equal scores rank in the order they got there, so
// the others come before the player.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/leaderboards/leaderboards.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace leaderboards;

constexpr std::string_view k_file = "leaderboards_local.txt";

struct Board {
    bool lowest_first = false;
    // Other players' entries, without ranks.
    std::vector<Entry> others;
};

std::optional<std::int64_t> parse_score(std::string_view text) {
    std::int64_t score = 0;
    const auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), score);
    if (error != std::errc{} || last != text.data() + text.size()) {
        return std::nullopt;
    }
    return score;
}

class LocalLeaderboards final : public LeaderboardService {
public:
    LocalLeaderboards(std::string player, std::map<std::string, Board, std::less<>> boards)
        : m_player(std::move(player)), m_boards(std::move(boards)) {}

    bool available() const override {
        return true;
    }

    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        core::Result<std::string> text = m_files.read(k_file);
        if (!text.has_value()) {
            if (text.error().code == core::ErrorCode::NotFound) {
                return {};
            }
            return text.error();
        }
        // A line that doesn't read, or names a board no longer listed, is left out.
        std::string_view rest = text.value();
        while (!rest.empty()) {
            const std::size_t end = std::min(rest.find('\n'), rest.size());
            const std::string_view line = rest.substr(0, end);
            rest.remove_prefix(std::min(end + 1, rest.size()));
            const std::size_t space = line.find(' ');
            if (space == std::string_view::npos) {
                continue;
            }
            const std::string_view board = line.substr(0, space);
            const std::optional<std::int64_t> score = parse_score(line.substr(space + 1));
            if (score.has_value() && m_boards.contains(board)) {
                m_best[std::string(board)] = *score;
            }
        }
        return {};
    }

    void submit(std::string_view board, std::int64_t score) override {
        const auto found = m_boards.find(board);
        if (found == m_boards.end()) {
            fail(board);
            return;
        }
        const auto best = m_best.find(board);
        const bool better =
            best == m_best.end() ||
            (found->second.lowest_first ? score < best->second : score > best->second);
        if (better) {
            const std::optional<std::int64_t> before =
                best != m_best.end() ? std::optional(best->second) : std::nullopt;
            m_best[std::string(board)] = score;
            if (const core::Result<void> saved = save(); !saved.has_value()) {
                if (before.has_value()) {
                    m_best[std::string(board)] = *before;
                } else {
                    m_best.erase(m_best.find(board));
                }
                m_events.push_back(Event{.kind = EventKind::Failed,
                                         .board = std::string(board),
                                         .message = saved.error().message});
                return;
            }
        }
        Event event{.kind = EventKind::Submitted, .board = std::string(board)};
        for (const Entry& entry : ranked(found->second, board)) {
            if (entry.is_player) {
                event.player = entry;
            }
        }
        m_events.push_back(std::move(event));
    }

    void request_scores(std::string_view board, Range range, std::size_t count) override {
        const auto found = m_boards.find(board);
        if (found == m_boards.end()) {
            fail(board);
            return;
        }
        const std::vector<Entry> entries = ranked(found->second, board);
        Event event{.kind = EventKind::Scores, .board = std::string(board)};
        const auto player = std::ranges::find_if(entries, &Entry::is_player);
        if (player != entries.end()) {
            event.player = *player;
        }
        // Around the player, the window is centred on them, and slides to stay within the board;
        // without a score of theirs, it is the top.
        std::size_t first = 0;
        if (range == Range::AroundPlayer && player != entries.end() && count > 0) {
            const auto index = static_cast<std::size_t>(player - entries.begin());
            first = index - std::min(index, (count - 1) / 2);
            first = std::min(first, entries.size() - std::min(entries.size(), count));
        }
        const std::size_t last = std::min(entries.size(), first + count);
        event.entries.assign(entries.begin() + static_cast<std::ptrdiff_t>(first),
                             entries.begin() + static_cast<std::ptrdiff_t>(last));
        m_events.push_back(std::move(event));
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    void fail(std::string_view board) {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .board = std::string(board),
                                 .message = std::format("There is no leaderboard '{}'", board)});
    }

    // Every entry of the board, best first, ranked.
    [[nodiscard]] std::vector<Entry> ranked(const Board& board, std::string_view name) const {
        std::vector<Entry> entries = board.others;
        if (const auto best = m_best.find(name); best != m_best.end()) {
            entries.push_back(Entry{.player = m_player, .score = best->second, .is_player = true});
        }
        std::ranges::stable_sort(entries, [&board](const Entry& left, const Entry& right) {
            return board.lowest_first ? left.score < right.score : left.score > right.score;
        });
        for (std::size_t index = 0; index < entries.size(); ++index) {
            entries[index].rank = static_cast<std::int64_t>(index) + 1;
        }
        return entries;
    }

    [[nodiscard]] core::Result<void> save() const {
        if (!m_files.write) {
            return core::Error{core::ErrorCode::IoError, "Leaderboards were not started"};
        }
        std::string text;
        for (const auto& [board, score] : m_best) {
            text += std::format("{} {}\n", board, score);
        }
        return m_files.write(k_file, text);
    }

    std::string m_player;
    std::map<std::string, Board, std::less<>> m_boards;
    std::map<std::string, std::int64_t, std::less<>> m_best;
    core::UserFiles m_files;
    std::vector<Event> m_events;
};

core::Result<std::string_view> read_string(const core::Config& config, const std::string& key,
                                           std::string_view fallback) {
    if (!config.contains(key)) {
        return fallback;
    }
    const std::optional<std::string_view> value = config.get_string(key);
    if (!value.has_value()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting '{}' must be text", key)};
    }
    return *value;
}

core::Result<std::unique_ptr<LeaderboardService>> create(const core::Config& config) {
    const core::Result<std::string_view> player =
        read_string(config, "leaderboards.local.player", "Player");
    if (!player.has_value()) {
        return player.error();
    }
    std::map<std::string, Board, std::less<>> boards;
    for (const std::string_view name : config.tables_in("leaderboards.local.boards")) {
        if (name.find_first_of(" \t\r\n") != std::string_view::npos) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Leaderboard '{}' needs a name without spaces", name)};
        }
        const std::string table = std::format("leaderboards.local.boards.{}", name);
        Board board;
        const core::Result<std::string_view> order =
            read_string(config, table + ".order", "highest");
        if (!order.has_value()) {
            return order.error();
        }
        if (order.value() == "lowest") {
            board.lowest_first = true;
        } else if (order.value() != "highest") {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting '{}.order' must be \"highest\" or \"lowest\"", table)};
        }
        if (config.contains(table + ".others")) {
            const auto others = config.get_string_list(table + ".others");
            if (!others.has_value()) {
                return core::Error{
                    core::ErrorCode::InvalidArgument,
                    std::format("Setting '{}.others' must be a list of text", table)};
            }
            for (const std::string_view other : *others) {
                const std::size_t space = other.rfind(' ');
                const std::optional<std::int64_t> score =
                    space != std::string_view::npos && space > 0
                        ? parse_score(other.substr(space + 1))
                        : std::nullopt;
                if (!score.has_value()) {
                    return core::Error{
                        core::ErrorCode::InvalidArgument,
                        std::format("'{}' in '{}.others' needs a name, a space and a score", other,
                                    table)};
                }
                board.others.push_back(
                    Entry{.player = std::string(other.substr(0, space)), .score = *score});
            }
        }
        boards.emplace(name, std::move(board));
    }
    return std::unique_ptr<LeaderboardService>{
        std::make_unique<LocalLeaderboards>(std::string(player.value()), std::move(boards))};
}

} // namespace

[[nodiscard]] core::Result<void> register_leaderboards_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<LeaderboardService>{.name = "local", .create = &create});
}

} // namespace dream::modules
