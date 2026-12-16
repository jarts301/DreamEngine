#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/core/user_files.h"
#include "dream/net_crypto/net_crypto.h"
#include "dream/net_transport/net_transport.h"
#include "dream/runtime/encrypted_transport.h"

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

private:
    [[nodiscard]] core::Result<void> ready() const;

    std::unique_ptr<net_transport::TransportBackend> m_backend;
    EncryptedTransport* m_encryption = nullptr;
    std::vector<net_transport::Event> m_events;
    std::vector<net_transport::PeerId> m_peers;
};

} // namespace dream::runtime
