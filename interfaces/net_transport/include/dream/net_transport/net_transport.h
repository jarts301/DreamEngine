#pragma once

#include "dream/core/result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::net_transport {

// Moving packets between players (ADR 0114). A backend is one player's end of the network: it
// hosts, so others connect to it; connects to hosts; searches the local network for hosts of the
// same game; and sends bytes to its peers. Everything that happens comes from poll, which never
// waits. Games use it through the runtime's Network.

// A peer, numbered by each end on its own. 0 is never a peer.
using PeerId = std::uint32_t;

enum class Delivery : std::uint8_t {
    // Arrives, once, in order with the other reliable messages of its channel.
    Reliable,
    // May be lost or arrive out of order, but never twice. Keep it under about 1,200 bytes, so no
    // network splits it, which would lose all of it with any part. The transport splits what it
    // can't send in one datagram, and still reports it as unreliable: encryption opens a message
    // by its kind.
    Unreliable,
};

struct HostDesc {
    // The address to take connections on: empty for every network the device is on, or
    // "127.0.0.1" for this device alone.
    std::string address;
    // 0 lets the system choose; port() says which it chose. Searches are answered on the next one.
    std::uint16_t port = 0;
    std::uint32_t max_peers = 8;
    // Channels keep their reliable messages in order apart from each other's. At most 16.
    std::uint8_t channels = 2;
    // Searches find only hosts of the same game.
    std::string game;
};

struct ConnectDesc {
    // An address, such as "192.168.1.20", or a name the network can look up.
    std::string address;
    std::uint16_t port = 0;
    // As many as the host takes.
    std::uint8_t channels = 2;
    // The game, as the host gave it: a relay turns away a player whose game isn't its room's.
    std::string game;
    // A number the host sees in its Connected event, as the connection carries it: a relay's
    // players tell each other apart by it when they connect directly (ADR 0134). Anyone on the way
    // can read it, so it is no secret.
    std::uint32_t token = 0;
};

struct SearchDesc {
    // The port hosts take connections on; they answer on the next one.
    std::uint16_t port = 0;
    std::string game;
};

struct Event {
    enum class Kind : std::uint8_t {
        // A peer connected: one that connected to this host, or the host that connect() reached.
        Connected,
        // A peer left, was lost, or never answered connect(). Its id is not used again.
        Disconnected,
        // A message from `peer` on `channel`, in `data`.
        Received,
        // A host of the game answered a search, at `address` and `port`.
        Found,
    };

    Kind kind = Kind::Received;
    PeerId peer = 0;
    std::uint8_t channel = 0;
    // How a Received message was sent.
    Delivery delivery = Delivery::Reliable;
    std::vector<std::byte> data;
    std::string address;
    std::uint16_t port = 0;
    // For Connected at a host: the token the peer connected with.
    std::uint32_t token = 0;
};

struct PeerStats {
    // How long a message takes there and back, in milliseconds.
    double round_trip_ms = 0.0;
    // The share of packets lost lately, from 0 to 1.
    double packet_loss = 0.0;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
};

class TransportBackend {
public:
    static constexpr std::string_view k_module_interface = "net_transport";

    virtual ~TransportBackend() = default;

    // Whether this backend can reach anything. `null` can't, and its other calls fail.
    [[nodiscard]] virtual bool available() const = 0;

    // Starts taking connections. Fails when the port is in use, or when already hosting.
    [[nodiscard]] virtual core::Result<void> host(const HostDesc& desc) = 0;

    // Starts connecting to a host, and gives the peer it will be. Connected or Disconnected
    // follows from poll.
    [[nodiscard]] virtual core::Result<PeerId> connect(const ConnectDesc& desc) = 0;

    // Asks the local network once which hosts run `desc.game`. Answers come as Found events.
    [[nodiscard]] virtual core::Result<void> search(const SearchDesc& desc) = 0;

    // Sends a message. Fails for a peer that isn't connected, or a channel it doesn't have.
    [[nodiscard]] virtual core::Result<void> send(PeerId peer, std::uint8_t channel,
                                                  Delivery delivery,
                                                  std::span<const std::byte> data) = 0;

    // Starts disconnecting a peer, after what was sent to it reliably. Disconnected follows.
    virtual void disconnect(PeerId peer) = 0;

    // Appends what happened since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;

    // Zeros for a peer that isn't connected.
    [[nodiscard]] virtual PeerStats stats(PeerId peer) const = 0;

    // The port taken by host(), or 0 when not hosting.
    [[nodiscard]] virtual std::uint16_t port() const = 0;

    // Sends a few bytes, which the other end's transport ignores, from the socket host() opened to
    // `address` and `port`, so that a router in front of this host lets that address's connection
    // in (hole punching, ADR 0134). Fails where the backend can't, as by default.
    [[nodiscard]] virtual core::Result<void> punch(const std::string& address, std::uint16_t port) {
        (void)address;
        (void)port;
        return core::Error{core::ErrorCode::InvalidArgument, "This transport can't punch"};
    }

    // Drops every peer and stops hosting. The reliable messages sent before go first, as with
    // disconnect: a transport may wait a moment for the other ends to have them, a quarter of a
    // second at most. Called by the destructor too.
    virtual void close() = 0;
};

} // namespace dream::net_transport
