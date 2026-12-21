#pragma once

#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/core/user_files.h"
#include "dream/net_crypto/net_crypto.h"
#include "dream/net_transport/net_transport.h"
#include "dream/runtime/connection_gate.h"
#include "dream/runtime/encrypted_transport.h"
#include "dream/runtime/reconnecting_transport.h"
#include "dream/runtime/relay.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

class App;

// A worse network than the real one, for testing (ADR 0114).
struct NetworkConditions {
    // Added to each round trip, half each way.
    double latency_ms = 0.0;
    // Up to this much more or less, each way.
    double jitter_ms = 0.0;
    // The share of unreliable messages lost each way. A lost reliable one arrives a round trip
    // later instead, as a resend would.
    double loss = 0.0;

    [[nodiscard]] bool any() const {
        return latency_ms > 0.0 || jitter_ms > 0.0 || loss > 0.0;
    }
};

// Wraps a transport, and holds back or drops what it sends and what it hears as `conditions` say.
// Reliable messages keep their order on their channel, and nothing from a peer comes before its
// Connected or after its Disconnected. Network makes one from [network.simulate].
class SimulatedTransport final : public net_transport::TransportBackend {
public:
    // Milliseconds from any start; the steady clock when empty.
    using Clock = std::function<double()>;

    SimulatedTransport(std::unique_ptr<net_transport::TransportBackend> inner,
                       NetworkConditions conditions, std::uint64_t seed = 1, Clock clock = {});
    ~SimulatedTransport() override;

    [[nodiscard]] bool available() const override;
    [[nodiscard]] core::Result<void> host(const net_transport::HostDesc& desc) override;
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect(const net_transport::ConnectDesc& desc) override;
    [[nodiscard]] core::Result<void> search(const net_transport::SearchDesc& desc) override;
    // Fails only for a peer that isn't connected; any other failure of the transport's own comes
    // when the message is let through, and is logged.
    [[nodiscard]] core::Result<void> send(net_transport::PeerId peer, std::uint8_t channel,
                                          net_transport::Delivery delivery,
                                          std::span<const std::byte> data) override;
    void disconnect(net_transport::PeerId peer) override;
    void poll(std::vector<net_transport::Event>& events) override;
    // The transport's own, with the latency added and the loss at least the simulated one.
    [[nodiscard]] net_transport::PeerStats stats(net_transport::PeerId peer) const override;
    [[nodiscard]] std::uint16_t port() const override;
    void close() override;

    [[nodiscard]] const NetworkConditions& conditions() const {
        return m_conditions;
    }
    // Unreliable messages dropped, both ways, so far.
    [[nodiscard]] std::uint64_t dropped() const {
        return m_dropped;
    }

private:
    struct Outgoing {
        double due = 0.0;
        net_transport::PeerId peer = 0;
        std::uint8_t channel = 0;
        net_transport::Delivery delivery = net_transport::Delivery::Reliable;
        std::vector<std::byte> data;
    };
    struct Incoming {
        double due = 0.0;
        std::uint64_t order = 0;
        net_transport::Event event;
    };

    [[nodiscard]] double now() const;
    [[nodiscard]] double one_way();
    [[nodiscard]] bool lost();
    // When a message sent now arrives, resent until it isn't lost when reliable.
    [[nodiscard]] double arrival(bool reliable);
    void release_outgoing(double until, net_transport::PeerId only = 0);

    std::unique_ptr<net_transport::TransportBackend> m_inner;
    NetworkConditions m_conditions;
    Clock m_clock;
    std::mt19937_64 m_random;
    std::vector<Outgoing> m_outgoing;
    std::vector<Incoming> m_incoming;
    // The latest each reliable channel's messages are due, so none overtakes another.
    std::map<std::pair<net_transport::PeerId, std::uint8_t>, double> m_last_out;
    std::map<std::pair<net_transport::PeerId, std::uint8_t>, double> m_last_in;
    // Nothing from a peer comes before its Connected, nor after its Disconnected.
    std::map<net_transport::PeerId, double> m_connected_due;
    std::map<net_transport::PeerId, double> m_latest_in;
    std::set<net_transport::PeerId> m_peers;
    std::uint64_t m_order = 0;
    std::uint64_t m_dropped = 0;
};

// [network.encryption]'s settings (ADR 0118).
struct EncryptionSettings {
    // A user file keeping this end's identity between runs, such as "network_key.txt"; a new
    // identity each run without one. A dedicated server keeps one, so its players can check it.
    std::string key_file;
    // The identity a host must have, as 64 hexadecimal digits: connections to any other fail.
    std::optional<net_crypto::Key> server_key;
};

// [network.limits]'s settings (ADR 0121): what a host takes from each player who connected to it.
// A message over a limit is dropped and reported. A player trusts the host they chose, so a guest
// takes all of its host's.
struct NetworkLimits {
    // Messages a second, with a second's worth at once; 0 for no limit.
    double messages_per_second = 300.0;
    // Bytes a second, with a second's worth at once; 0 for no limit.
    double bytes_per_second = 256.0 * 1024.0;
    // The largest message; 0 for no limit.
    std::size_t largest_message = 64 * 1024;
};

// The project's network transport (ADR 0114), encrypted (ADR 0118):
//
//     [modules.windows]
//     net_transport = ["enet", "null"]    # Or "loopback", within one program.
//     net_crypto = ["sodium", "null"]     # Encrypts every message; "null" sends them as they are.
//
//     [network.simulate]                  # Optional: see NetworkConditions.
//     latency_ms = 150
//     jitter_ms = 20
//     loss = 0.05
//
//     [network.encryption]                # Optional: see EncryptionSettings.
//     key_file = "network_key.txt"
//     server_key = "3f9c...e1"
//
//     [network.limits]                    # Optional: see NetworkLimits.
//     messages_per_second = 300
//
//     [network.connections]               # Optional: see ConnectionLimits.
//     attempts_per_minute = 60
//
//     [network.relay]                     # Optional: see RelaySettings and RelayTransport.
//     address = "relay.example.com"
//     port = 27100
//     direct = true                     # Optional: try connecting players directly (ADR 0134).
//     punch_seconds = 3
//
//     [network.reconnect]                 # Optional: see ReconnectSettings.
//     grace_seconds = 15
//
//     [network]
//     version = "1.4"                     # Optional: the game's version, runtime::game_version().
//
// Players play only with the same version (ADR 0129): searches find only its hosts, a host turns
// away a player of another one, and so does a relay's room, saying why in version_problem() or
// relay_problem().
//
//     m_network.initialize(app);
//     m_network.host({.port = 27015, .game = "arcade"});
//     ...
//     m_network.update();                 // Once a frame.
//     for (const net_transport::Event& event : m_network.events()) { ... }
//
// A project that lists no net_transport module has no network: available() is false, and
// hosting, connecting and searching fail.
class Network {
public:
    Network() = default;
    ~Network();

    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;

    [[nodiscard]] static core::Result<NetworkConditions> read_conditions(const core::Config& config);
    [[nodiscard]] static core::Result<EncryptionSettings>
    read_encryption(const core::Config& config);
    [[nodiscard]] static core::Result<NetworkLimits> read_limits(const core::Config& config);

    // Seconds from any start, for the limits; the steady clock when empty.
    using Clock = std::function<double()>;

    [[nodiscard]] core::Result<void> initialize(App& app);
    // With a backend of the caller's, under the conditions of `config`'s [network.simulate], and
    // encrypted when `crypto` is available, keeping the identity in `files` if it says to.
    [[nodiscard]] core::Result<void>
    initialize(const core::Config& config,
               std::unique_ptr<net_transport::TransportBackend> backend,
               std::unique_ptr<net_crypto::CryptoBackend> crypto = nullptr,
               const core::UserFiles* files = nullptr);

    [[nodiscard]] bool available() const {
        return m_backend != nullptr && m_backend->available();
    }

    [[nodiscard]] core::Result<void> host(const net_transport::HostDesc& desc);
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect(const net_transport::ConnectDesc& desc);
    [[nodiscard]] core::Result<void> search(const net_transport::SearchDesc& desc);
    [[nodiscard]] core::Result<void> send(net_transport::PeerId peer, std::uint8_t channel,
                                          net_transport::Delivery delivery,
                                          std::span<const std::byte> data);
    // To every connected peer.
    void send_to_all(std::uint8_t channel, net_transport::Delivery delivery,
                     std::span<const std::byte> data);
    void disconnect(net_transport::PeerId peer);
    void close();

    // Takes what happened since the last call.
    void update();

    [[nodiscard]] std::span<const net_transport::Event> events() const {
        return m_events;
    }
    [[nodiscard]] std::span<const net_transport::PeerId> peers() const {
        return m_peers;
    }
    [[nodiscard]] net_transport::PeerStats stats(net_transport::PeerId peer) const;
    [[nodiscard]] std::uint16_t port() const;

    // Null before initialize, or without a module.
    [[nodiscard]] net_transport::TransportBackend* backend() {
        return m_backend.get();
    }

    // The relay (ADR 0123), part of backend(): hosting with the address "relay", and connecting to
    // "relay:<code>", go through it. Null before initialize.
    [[nodiscard]] RelayTransport* relay() {
        return m_relay;
    }
    // Whether [network.relay] says where the game's relay is.
    [[nodiscard]] bool has_relay() const {
        return m_relay != nullptr && !m_relay->settings().address.empty();
    }
    // The ticket the relay asks for, from online services' request_relay_ticket.
    void set_relay_ticket(std::string ticket);
    // Uses the relay at `address` and `port` from the next host or join, instead of
    // [network.relay]'s: the one online services handed out with the ticket (ADR 0130).
    void use_relay(std::string address, std::uint16_t port);
    // While hosting through the relay, the room's code, once the relay gave it; empty until then.
    [[nodiscard]] std::string relay_room() const;
    // Why the relay turned this player away or was lost, the last time.
    [[nodiscard]] std::string relay_problem() const;
    // The version this end plays: [network] version, or else the game's.
    [[nodiscard]] const std::string& version() const {
        return m_version;
    }
    // For checks, as two builds of a game would be: plays `version` from now on.
    void set_version(std::string version);
    // Why the last host this player connected to turned it away for its version; empty when none
    // did. The connection then ends with Disconnected.
    [[nodiscard]] std::string version_problem() const;
    // `game`, as this end tells hosts, searches and relays: the game and its version.
    [[nodiscard]] std::string versioned(std::string_view game) const;

    // The relay's peer under `peer`: whether it came through the relay.
    [[nodiscard]] bool relayed(net_transport::PeerId peer) const;
    // Whether `peer` came through the relay and then connected directly (ADR 0134).
    [[nodiscard]] bool direct(net_transport::PeerId peer) const;

    // Connections that survive a drop (ADR 0128), part of backend(); null when
    // [network.reconnect] enabled = false.
    [[nodiscard]] ReconnectingTransport* reconnecting() {
        return m_reconnecting;
    }
    using Change = ReconnectingTransport::Change;
    // Peers that dropped or came back during the last update. A peer that dropped stays in peers():
    // reliable messages to it wait for it, and unreliable ones are lost.
    [[nodiscard]] std::span<const Change> changes() const {
        return m_changes;
    }
    // Whether `peer` dropped and hasn't come back yet.
    [[nodiscard]] bool waiting(net_transport::PeerId peer) const;
    // While it waits, the seconds before it is let go; otherwise 0.
    [[nodiscard]] double seconds_left(net_transport::PeerId peer) const;
    // For checks: as if this device lost its network for `seconds`.
    void interrupt(double seconds);
    // How long this device was stopped before the last update, as a phone stops a game in the
    // background, or 0 when it wasn't. What waited for it then arrives at once, through no
    // player's fault: the limits start again, and Replication drops the inputs that piled up.
    [[nodiscard]] double stalled_seconds() const {
        return m_stalled_seconds;
    }
    static constexpr double k_stall_seconds = 1.0;

    // Whether every message is encrypted.
    [[nodiscard]] bool encrypted() const {
        return m_encryption != nullptr;
    }
    // The encryption, part of backend(); null when messages aren't encrypted.
    [[nodiscard]] EncryptedTransport* encryption() {
        return m_encryption;
    }
    // This end's identity as 64 hexadecimal digits, which players check a server by; empty when
    // messages aren't encrypted.
    [[nodiscard]] std::string key() const;
    // Refuses, from the next connection, every host whose key isn't `key`, as a server's key
    // given by matchmaking (ADR 0119). Empty leaves it as it is.
    [[nodiscard]] core::Result<void> set_server_key(std::string_view key);

    [[nodiscard]] const NetworkLimits& limits() const {
        return m_limits;
    }
    // Messages dropped by the limits so far.
    [[nodiscard]] std::uint64_t refused() const {
        return m_refused;
    }

    // [network.connections]'s limits on players still connecting to this host (ADR 0130).
    [[nodiscard]] ConnectionLimits connection_limits() const {
        return m_gate != nullptr ? m_gate->limits() : ConnectionLimits{};
    }
    // The gate keeping them, part of backend(); null before initialize.
    [[nodiscard]] ConnectionGate* gate() {
        return m_gate;
    }
    // Who decides a player who connected to this host has finished connecting.
    enum class Admission : std::uint8_t {
        // The network, when the player connects as the layers above the transport report it.
        OnConnected,
        // The game, with admit(), as the relay does once a player asked to host or join.
        ByGame,
    };
    void set_admission(Admission admission) {
        m_admission = admission;
    }
    // With Admission::ByGame: `peer` finished connecting, and no longer counts against
    // [network.connections]. A peer the game never admits is dropped after handshake_seconds.
    void admit(net_transport::PeerId peer);
    // For tests: the clock the limits count seconds by.
    void set_clock(Clock clock) {
        m_clock = std::move(clock);
    }

    // A player broke a limit, at most about once a second for each kind (ADR 0121). The runtime's
    // AntiCheat listens.
    std::function<void(const anti_cheat::Report& report)> on_report;

private:
    // What a player who connected to this host may still send, refilled with time.
    struct Allowance {
        double messages = 0.0;
        double bytes = 0.0;
        double updated = 0.0;
        // Refused since the last report, by kind, and when each was last reported.
        std::array<std::uint32_t, anti_cheat::k_kinds> unreported{};
        std::array<double, anti_cheat::k_kinds> reported{};
    };

    [[nodiscard]] double now() const;
    // Whether a message from a player who connected to this host is within the limits.
    [[nodiscard]] bool allowed(net_transport::PeerId peer, std::size_t size);
    void refuse(net_transport::PeerId peer, Allowance& allowance, anti_cheat::Kind kind,
                double time, std::size_t size);

    [[nodiscard]] core::Result<void> ready() const;

    std::unique_ptr<net_transport::TransportBackend> m_backend;
    EncryptedTransport* m_encryption = nullptr;
    RelayTransport* m_relay = nullptr;
    ReconnectingTransport* m_reconnecting = nullptr;
    ConnectionGate* m_gate = nullptr;
    Admission m_admission = Admission::OnConnected;
    std::vector<net_transport::Event> m_events;
    std::vector<Change> m_changes;
    std::vector<net_transport::PeerId> m_peers;
    NetworkLimits m_limits;
    Clock m_clock;
    bool m_hosting = false;
    std::map<net_transport::PeerId, Allowance> m_allowances;
    std::uint64_t m_refused = 0;
    std::optional<double> m_last_update;
    std::string m_version;
    double m_stalled_seconds = 0.0;
};

} // namespace dream::runtime
