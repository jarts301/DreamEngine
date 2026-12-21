#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/net_transport/net_transport.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

// [network.connections]'s settings (ADR 0130): what a host takes from players who are still
// connecting, before they have said who they are. A connection over a limit is dropped before the
// game, or the layers above, hear of it.
struct ConnectionLimits {
    // New connections each address may open in a minute, with a minute's worth at once; 0 for no
    // limit. Many phones can share one address behind a carrier's NAT, so a relay takes more.
    double attempts_per_minute = 60.0;
    // Connections still agreeing keys or saying hello, at once; 0 for no limit.
    std::uint32_t handshakes = 64;
    // A connection that hasn't finished its handshake in this long is dropped; 0 never.
    double handshake_seconds = 15.0;

    [[nodiscard]] static core::Result<ConnectionLimits> read(const core::Config& config);
};

// Wraps a host's transport, under everything else, and keeps players who are still connecting
// within ConnectionLimits. A peer that connects to this host counts as handshaking until admit()
// says its handshake finished; Network admits a peer when it connects, as its layers report it,
// unless the game admits peers itself, as the relay does once one says hello. Connections this end
// opens with connect() are never limited.
//
// A peer turned away is disconnected at once, and nothing of it reaches the layers above. One
// whose handshake took too long is disconnected, and the layers above hear Disconnected.
class ConnectionGate final : public net_transport::TransportBackend {
public:
    // Seconds from any start; the steady clock when empty.
    using Clock = std::function<double()>;

    ConnectionGate(std::unique_ptr<net_transport::TransportBackend> inner, ConnectionLimits limits,
                   Clock clock = {});
    ~ConnectionGate() override;

    [[nodiscard]] bool available() const override;
    [[nodiscard]] core::Result<void> host(const net_transport::HostDesc& desc) override;
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect(const net_transport::ConnectDesc& desc) override;
    [[nodiscard]] core::Result<void> search(const net_transport::SearchDesc& desc) override;
    [[nodiscard]] core::Result<void> send(net_transport::PeerId peer, std::uint8_t channel,
                                          net_transport::Delivery delivery,
                                          std::span<const std::byte> data) override;
    void disconnect(net_transport::PeerId peer) override;
    void poll(std::vector<net_transport::Event>& events) override;
    [[nodiscard]] net_transport::PeerStats stats(net_transport::PeerId peer) const override;
    [[nodiscard]] std::uint16_t port() const override;
    [[nodiscard]] core::Result<void> punch(const std::string& address, std::uint16_t port) override;
    void close() override;

    // `peer`, which connected to this host, finished its handshake: it no longer counts against
    // the limits. Unknown peers are ignored.
    void admit(net_transport::PeerId peer);

    [[nodiscard]] const ConnectionLimits& limits() const {
        return m_limits;
    }
    // Connections still handshaking.
    [[nodiscard]] std::size_t handshaking() const {
        return m_handshaking.size();
    }
    // Connections turned away so far: too many from one address, or too many handshaking.
    [[nodiscard]] std::uint64_t turned_away() const {
        return m_turned_away;
    }
    // Connections dropped so far because their handshake took too long.
    [[nodiscard]] std::uint64_t timed_out() const {
        return m_timed_out;
    }

private:
    struct Bucket {
        double attempts = 0.0;
        double updated = 0.0;
    };

    [[nodiscard]] double now() const;
    // Whether `address` may open another connection now, taking one attempt if so.
    [[nodiscard]] bool attempt(const std::string& address, double time);
    void forget_full_buckets(double time);
    void drop(net_transport::PeerId peer, double time);

    std::unique_ptr<net_transport::TransportBackend> m_inner;
    ConnectionLimits m_limits;
    Clock m_clock;
    // Peers this end connected to.
    std::set<net_transport::PeerId> m_own;
    // Peers that connected to this host and haven't finished their handshake, and since when.
    std::map<net_transport::PeerId, double> m_handshaking;
    // Peers dropped by this gate, whose events are no one's business now, and since when.
    std::map<net_transport::PeerId, double> m_dropped;
    std::map<std::string, Bucket> m_buckets;
    double m_buckets_checked = 0.0;
    std::vector<net_transport::Event> m_raw;
    std::uint64_t m_turned_away = 0;
    std::uint64_t m_timed_out = 0;
};

} // namespace dream::runtime
