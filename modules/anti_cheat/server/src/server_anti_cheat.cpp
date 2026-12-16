// Cheat detection on a host or dedicated server (ADR 0121). Each report adds its kind's weight to
// the player's score, and the score falls by `forgive_per_second`, so the odd refusal an honest
// player's bad network causes never adds up. Crossing `warn_at` warns once, until the score falls
// back below half of it; reaching `kick_at` kicks.
//
//     [anti_cheat]
//     warn_at = 50
//     kick_at = 100
//     forgive_per_second = 2
//     ban_minutes = 0               # A kicked player's account is banned this long (ADR 0122).
//
//     [anti_cheat.weights]          # Optional: any of the kinds, 0 to only log them.
//     invalid_input = 10
//     desync = 0

#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <memory>
#include <string>

namespace dream::modules {
namespace {

using namespace anti_cheat;

struct Settings {
    double warn_at = 50.0;
    double kick_at = 100.0;
    double forgive_per_second = 2.0;
    double ban_minutes = 0.0;
    // By Kind. A desync can't say which player is at fault, so it is only logged.
    std::array<double, k_kinds> weights{10.0, 10.0, 25.0, 10.0, 10.0, 0.0};
};

core::Error setting_error(std::string_view key, std::string_view rule) {
    return core::Error{core::ErrorCode::InvalidArgument,
                       std::format("Setting 'anti_cheat.{}' {}", key, rule)};
}

core::Result<Settings> read_settings(const core::Config& config) {
    Settings settings;
    for (const auto& [key, field] : {std::pair{std::string_view("warn_at"), &settings.warn_at},
                                     std::pair{std::string_view("kick_at"), &settings.kick_at},
                                     std::pair{std::string_view("forgive_per_second"),
                                               &settings.forgive_per_second},
                                     std::pair{std::string_view("ban_minutes"),
                                               &settings.ban_minutes}}) {
        const std::string full = std::format("anti_cheat.{}", key);
        if (!config.contains(full)) {
            continue;
        }
        const std::optional<double> value = config.get_float(full);
        if (!value.has_value() || *value < 0.0 || *value > 1'000'000.0) {
            return setting_error(key, "must be a number from 0 to 1000000");
        }
        *field = *value;
    }
    if (settings.kick_at <= 0.0) {
        return setting_error("kick_at", "must be above 0");
    }
    for (const std::string_view key : config.keys_in("anti_cheat.weights")) {
        std::size_t kind = 0;
        while (kind < k_kinds && name(static_cast<Kind>(kind)) != key) {
            ++kind;
        }
        if (kind == k_kinds) {
            return setting_error(std::format("weights.{}", key), "isn't a kind of report");
        }
        const std::optional<double> value =
            config.get_float(std::format("anti_cheat.weights.{}", key));
        if (!value.has_value() || *value < 0.0 || *value > 1'000'000.0) {
            return setting_error(std::format("weights.{}", key),
                                 "must be a number from 0 to 1000000");
        }
        settings.weights[kind] = *value;
    }
    return settings;
}

class ServerAntiCheat final : public AntiCheatBackend {
public:
    explicit ServerAntiCheat(Settings settings) : m_settings(settings) {}

    bool available() const override {
        return true;
    }

    void report(const Report& report, double now_seconds) override {
        ++m_stats.reports;
        Player& player = m_players[report.player];
        if (player.kicked) {
            return;
        }
        forgive(player, now_seconds);
        player.score += m_settings.weights[static_cast<std::size_t>(report.kind)];
        player.last_kind = report.kind;
        player.last_detail = report.detail;
    }

    void poll(double now_seconds, std::vector<Verdict>& verdicts) override {
        for (auto& [id, player] : m_players) {
            if (player.kicked) {
                continue;
            }
            forgive(player, now_seconds);
            if (player.score >= m_settings.kick_at) {
                player.kicked = true;
                ++m_stats.kicks;
                verdicts.push_back(Verdict{.player = id,
                                           .action = Verdict::Action::Kick,
                                           .reason = reason(player, "Disconnected"),
                                           .ban_minutes = m_settings.ban_minutes});
            } else if (m_settings.warn_at > 0.0 && player.score >= m_settings.warn_at &&
                       !player.warned) {
                player.warned = true;
                ++m_stats.warnings;
                verdicts.push_back(Verdict{.player = id,
                                           .action = Verdict::Action::Warn,
                                           .reason = reason(player, "Warning")});
            } else if (player.warned && player.score < m_settings.warn_at * 0.5) {
                player.warned = false;
            }
        }
    }

    void forget(PlayerId player) override {
        m_players.erase(player);
    }

    std::optional<double> score(PlayerId player) const override {
        const auto found = m_players.find(player);
        if (found == m_players.end()) {
            return std::nullopt;
        }
        return found->second.score;
    }

    Stats stats() const override {
        return m_stats;
    }

private:
    struct Player {
        double score = 0.0;
        double updated = 0.0;
        bool started = false;
        bool warned = false;
        bool kicked = false;
        Kind last_kind = Kind::InvalidInput;
        std::string last_detail;
    };

    void forgive(Player& player, double now_seconds) const {
        if (player.started && now_seconds > player.updated) {
            player.score = std::max(
                0.0, player.score - (now_seconds - player.updated) * m_settings.forgive_per_second);
        }
        player.started = true;
        player.updated = std::max(player.updated, now_seconds);
    }

    static std::string reason(const Player& player, std::string_view what) {
        std::string_view why = "invalid actions";
        switch (player.last_kind) {
        case Kind::TooManyMessages:
        case Kind::TooManyBytes:
        case Kind::MessageTooLarge:
            why = "sending too much";
            break;
        case Kind::TooManyInputs:
            why = "playing faster than the game";
            break;
        case Kind::InvalidInput:
            why = "invalid actions";
            break;
        case Kind::Desync:
            why = "a game that differs from the host's";
            break;
        }
        return std::format("{}: {}", what, why);
    }

    Settings m_settings;
    std::map<PlayerId, Player> m_players;
    Stats m_stats;
};

core::Result<std::unique_ptr<AntiCheatBackend>> create(const core::Config& config) {
    core::Result<Settings> settings = read_settings(config);
    if (!settings.has_value()) {
        return settings.error();
    }
    return std::unique_ptr<AntiCheatBackend>{
        std::make_unique<ServerAntiCheat>(settings.value())};
}

} // namespace

[[nodiscard]] core::Result<void> register_anti_cheat_server(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AntiCheatBackend>{.name = "server", .create = &create});
}

} // namespace dream::modules
