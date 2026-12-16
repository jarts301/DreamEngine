#pragma once

#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/net_transport/net_transport.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class Network;
class OnlineServices;
class Replication;
class Rollback;

// Cheat detection on a host or dedicated server (ADR 0121). The network, replication and rollback
// refuse what no honest player sends, and the game refuses what its rules don't allow; AntiCheat
// takes their reports, and the project's anti_cheat module decides who is warned or kicked:
//
//     [modules.server]
//     anti_cheat = ["server", "null"]
//
//     m_anti_cheat.initialize(app, m_network);
//     m_anti_cheat.watch(m_replication);
//     m_anti_cheat.on_kick = [this](net_transport::PeerId peer, std::string_view reason) {
//         tell(peer, reason);                     // Sent reliably, before the disconnect.
//     };
//     ...
//     m_anti_cheat.update();                      // Each frame, after Network::update.
//
// Without a module, or with `null`, reports are only logged and nobody is kicked. AntiCheat must
// outlive the Network and what it watches, or be shut down first.
class AntiCheat {
public:
    struct Stats {
        anti_cheat::Stats backend;
        // Reports taken, from every source.
        std::uint64_t reports = 0;
        // Accounts banned on a kick.
        std::uint64_t bans = 0;
    };

    // Seconds from any start; the steady clock when empty.
    using Clock = std::function<double()>;

    AntiCheat();
    ~AntiCheat();

    AntiCheat(const AntiCheat&) = delete;
    AntiCheat& operator=(const AntiCheat&) = delete;

    // Creates the project's anti_cheat backend, if it lists one, and takes `network`'s reports.
    [[nodiscard]] core::Result<void> initialize(App& app, Network& network);
    // With a backend of the caller's; null only logs.
    void initialize(std::unique_ptr<anti_cheat::AntiCheatBackend> backend, Network& network);
    // Stops taking reports from what it watches.
    void shutdown();

    // Whether reports lead to warnings and kicks.
    [[nodiscard]] bool available() const;

    // Takes the reports of a host's replication, or of a rollback match.
    void watch(Replication& replication);
    void watch(Rollback& rollback);

    // The game's own: `peer` did something its rules don't allow.
    void report(net_transport::PeerId peer, anti_cheat::Kind kind, std::string_view detail);
    void report(const anti_cheat::Report& report);

    // Bans a kicked player's account, when the backend says to and the account is known, through
    // a dedicated server's online services (ADR 0122).
    void use_bans(OnlineServices& online);
    // The account a peer proved it has, from OnlineServices::verify_player.
    void set_account(net_transport::PeerId peer, std::string_view player_id);

    // Each frame, after Network::update: forgets players who left, and acts on what was decided.
    void update();

    // A player is suspected: tell them, if the game wishes.
    std::function<void(net_transport::PeerId peer, std::string_view reason)> on_warn;
    // A player is about to be disconnected: send them `reason` reliably now, and it arrives first.
    std::function<void(net_transport::PeerId peer, std::string_view reason)> on_kick;

    [[nodiscard]] Stats stats() const;

    // For tests.
    void set_clock(Clock clock) {
        m_clock = std::move(clock);
    }

private:
    [[nodiscard]] double now() const;

    std::unique_ptr<anti_cheat::AntiCheatBackend> m_backend;
    Network* m_network = nullptr;
    Replication* m_replication = nullptr;
    Rollback* m_rollback = nullptr;
    Clock m_clock;
    std::vector<anti_cheat::Verdict> m_verdicts;
    std::uint64_t m_reports = 0;
    OnlineServices* m_online = nullptr;
    std::map<net_transport::PeerId, std::string> m_accounts;
    std::uint64_t m_bans = 0;
};

} // namespace dream::runtime
