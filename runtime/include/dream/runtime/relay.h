#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/net_transport/net_transport.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A relay (ADR 0123): a program on the internet that forwards players' messages when neither can
// reach the other, as when both are behind home routers. A host opens a room on it and gets a
// short code; guests join the room by the code, and the relay passes each message on. Messages are
// encrypted from player to player above it (ADR 0118), so the relay can't read or change them, and
// players check the host's key as with any host.
//
// The wire, over the relay's transport: channel 0 carries the relay's own messages, reliably, and
// a game's channel c is the relay's channel c + 1, with its delivery kept. A host's messages to the
// relay start with the guest they are for, and the relay's to the host with the guest they are
// from, as 4 bytes; a guest's carry only the game's bytes, since a guest has only the host.
namespace dream::runtime::relay {

constexpr std::uint8_t k_version = 3;
constexpr std::uint8_t k_control_channel = 0;
// A game's channels, at most, so that with the relay's own the transport's limit of 16 holds.
constexpr std::uint8_t k_most_channels = 15;
// A room's code: 5 of these, without letters that look like others.
constexpr std::string_view k_code_letters = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
constexpr std::size_t k_code_length = 5;
constexpr std::size_t k_longest_ticket = 512;
constexpr std::size_t k_longest_reason = 200;
constexpr std::size_t k_longest_game = 64;
// The key that takes a room back after its host drops (ADR 0128), as hexadecimal digits.
constexpr std::size_t k_key_length = 32;

enum class Message : std::uint8_t {
    // A player to the relay: open a room. version, channels, most guests, ticket, game; and to
    // take its room back after a drop, the room's code and key.
    Host = 1,
    // A player to the relay: join a room. version, channels, ticket, code, game (ADR 0129).
    Join,
    // The relay to a host: its room's code, and the key that takes it back after a drop.
    Room,
    // The relay to a guest: it is in the room, connected to the host.
    Joined,
    // The relay to a player: why it is turned away, before it is disconnected.
    Refused,
    // The relay to a host: a guest joined, and its number in the room.
    GuestIn,
    // The relay to a host: a guest left.
    GuestOut,
    // A host to the relay: disconnect a guest.
    Kick,
};

// A ticket says which player may use the relay until when, signed with the secret the relay and
// the game's online services share: "<player>.<expiry in ms since 1970>.<HMAC-SHA256 of the two,
// in hexadecimal>". Online services give them to signed-in players who aren't banned.
[[nodiscard]] std::string make_ticket(std::string_view player, std::int64_t expires_ms,
                                      std::string_view secret);
// The player a ticket names, or why it is refused.
[[nodiscard]] core::Result<std::string> check_ticket(std::string_view ticket,
                                                     std::string_view secret, std::int64_t now_ms);
// Milliseconds since 1970, as tickets count them.
[[nodiscard]] std::int64_t now_ms();
// Whether a player of `game` may join a room of `room_game`: the same version, and the same game
// unless the player didn't name one.
[[nodiscard]] bool same_game(std::string_view room_game, std::string_view game);
// Why a player of `game` can't join a room of `room_game`, each "<game>@<version>" as Network
// writes them (ADR 0129): which versions they are, and which side needs an update.
[[nodiscard]] std::string other_game(std::string_view room_game, std::string_view game);
// Whether `code` could be a room's code: 5 of k_code_letters, after upper-casing.
[[nodiscard]] bool valid_code(std::string_view code);

} // namespace dream::runtime::relay

namespace dream::runtime {

class Network;

// [relay]'s settings, for the relay program.
struct RelayServerSettings {
    // The secret tickets are signed with. Empty takes players without a ticket: for trying things
    // out on one machine only.
    std::string secret;
    std::uint32_t max_rooms = 1000;
    // Guests in a room, at most, whatever the host asks.
    std::uint32_t max_guests = 16;
    // A connection that hasn't asked to host or join in this long is dropped.
    double hello_seconds = 10.0;
    // How long a room waits for a host that dropped to take it back (ADR 0128); 0 closes it at
    // once. Its guests are let go meanwhile, and join again when it's back.
    double host_grace_seconds = 30.0;
    // What every room's code starts with, up to 2 of relay::k_code_letters, so that online services
    // with several relays know which one a room is on (ADR 0130); empty for any code.
    std::string code_prefix;

    [[nodiscard]] static core::Result<RelayServerSettings> read(const core::Config& config);
};

// The relay's side: rooms, and passing messages on. It hosts on a Network of its own, whose
// [network.limits] bound what each player sends it, and with [network.reconnect] enabled = false:
// players' sessions run through it, from player to player.
class RelayServer {
public:
    // Seconds from any start; the steady clock when empty.
    using Clock = std::function<double()>;

    RelayServer(Network& network, RelayServerSettings settings, Clock clock = {},
                std::uint64_t seed = std::random_device{}());

    // Each frame, after Network::update: acts on its events, and drops connections that said
    // nothing.
    void update();

    struct Stats {
        std::uint32_t rooms = 0;
        std::uint32_t players = 0;
        std::uint64_t rooms_opened = 0;
        std::uint64_t messages = 0;
        std::uint64_t bytes = 0;
        // Players turned away: a ticket refused, a room full or gone, or a broken message.
        std::uint64_t refused = 0;
    };
    [[nodiscard]] Stats stats() const;

    // The code of the room `peer` hosts, or empty.
    [[nodiscard]] std::string room_of(net_transport::PeerId peer) const;

private:
    struct Room {
        // 0 while the host is away.
        net_transport::PeerId host = 0;
        std::string key;
        double away_since = 0.0;
        std::uint8_t channels = 0;
        std::uint32_t max_guests = 0;
        std::uint32_t next_guest = 1;
        // The host's game and its version: only players of the same join.
        std::string game;
        // A guest's number in the room, and its connection.
        std::map<std::uint32_t, net_transport::PeerId> guests;
    };
    enum class Role : std::uint8_t { None, Host, Guest };
    struct Client {
        Role role = Role::None;
        double since = 0.0;
        std::string room;
        std::uint32_t guest = 0;
        std::string player;
        bool refused = false;
    };

    void on_event(const net_transport::Event& event);
    void on_control(net_transport::PeerId peer, Client& client, std::span<const std::byte> data);
    void on_data(net_transport::PeerId peer, const Client& client,
                 const net_transport::Event& event);
    void open_room(net_transport::PeerId peer, Client& client, std::uint8_t channels,
                   std::uint32_t max_guests, const std::string& game);
    void join_room(net_transport::PeerId peer, Client& client, std::uint8_t channels,
                   const std::string& code, const std::string& game);
    void take_back(net_transport::PeerId peer, Client& client, std::uint8_t channels,
                   const std::string& code, const std::string& key);
    void left(net_transport::PeerId peer);
    void refuse(net_transport::PeerId peer, std::string_view reason);
    void control(net_transport::PeerId peer, std::span<const std::byte> data);
    [[nodiscard]] std::string new_code();
    [[nodiscard]] std::string new_key();
    [[nodiscard]] double now() const;

    Network& m_network;
    RelayServerSettings m_settings;
    Clock m_clock;
    std::mt19937_64 m_random;
    std::map<std::string, Room> m_rooms;
    std::map<net_transport::PeerId, Client> m_clients;
    Stats m_stats;
};

// [network.relay]'s settings: where the game's relay is.
struct RelaySettings {
    std::string address;
    std::uint16_t port = 27100;

    [[nodiscard]] static core::Result<RelaySettings> read(const core::Config& config);
};

// A player's side, around the transport, under the simulation and the encryption, so messages
// are encrypted from player to player. Network makes one; a game uses it through Network:
//
//     m_network.set_relay_ticket(ticket);              // From online services.
//     m_network.host({.address = "relay", .game = "arcade"});
//     ... m_network.relay_room() is the code to give the other players, once the relay says it.
//
//     m_network.connect({.address = "relay:K7QX2"});   // A guest, by the code.
//
// Peers through the relay are numbered from 0x40000000, so they never meet the transport's own.
// Everything else passes to the transport as it is.
//
// A host that loses the relay connects again for up to a minute and takes its room back with the
// room's key, keeping its code (ADR 0128). Its guests are Disconnected meanwhile; above it,
// ReconnectingTransport brings them back.
class RelayTransport final : public net_transport::TransportBackend {
public:
    static constexpr net_transport::PeerId k_first_relayed = 0x40000000;
    // How long a host tries to take its room back, and how often.
    static constexpr double k_take_back_seconds = 60.0;
    static constexpr double k_retry_seconds = 1.0;

    RelayTransport(std::unique_ptr<net_transport::TransportBackend> inner, RelaySettings settings);
    ~RelayTransport() override;

    void set_ticket(std::string ticket) {
        m_ticket = std::move(ticket);
    }
    // While hosting through the relay, the room's code, once the relay gave it.
    [[nodiscard]] const std::string& room() const {
        return m_room;
    }
    // Whether this host lost the relay and is taking its room back.
    [[nodiscard]] bool taking_back() const {
        return m_taking_back;
    }
    // Why the relay turned this player away or was lost, the last time; empty when it wasn't.
    [[nodiscard]] const std::string& problem() const {
        return m_problem;
    }
    [[nodiscard]] bool relayed(net_transport::PeerId peer) const {
        return peer >= k_first_relayed;
    }
    [[nodiscard]] const RelaySettings& settings() const {
        return m_settings;
    }
    // Another relay, from the next host or connect through one on: such as a relay in the same
    // program, on the port the system gave it.
    void set_settings(RelaySettings settings) {
        m_settings = std::move(settings);
    }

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
    void close() override;

private:
    enum class Mode : std::uint8_t { None, Host, Guest };

    [[nodiscard]] core::Result<void> open_link(std::uint8_t channels);
    void on_link(const net_transport::Event& event, std::vector<net_transport::Event>& events);
    void on_control(std::span<const std::byte> data, std::vector<net_transport::Event>& events);
    void lose_link(std::string_view why, std::vector<net_transport::Event>& events);
    void forget_link();
    [[nodiscard]] static double now();

    std::unique_ptr<net_transport::TransportBackend> m_inner;
    RelaySettings m_settings;
    std::string m_ticket;
    Mode m_mode = Mode::None;
    net_transport::PeerId m_link = 0;
    bool m_link_up = false;
    std::uint8_t m_channels = 0;
    std::uint32_t m_max_guests = 0;
    std::string m_game;
    std::string m_code;
    std::string m_room;
    std::string m_room_key;
    bool m_taking_back = false;
    bool m_take_back_refused = false;
    double m_retry_at = 0.0;
    double m_take_back_until = 0.0;
    std::string m_problem;
    net_transport::PeerId m_next = k_first_relayed;
    // A guest's host, through the relay.
    net_transport::PeerId m_host = 0;
    bool m_host_up = false;
    // A host's guests: their number in the room, and the peer they are here.
    std::map<std::uint32_t, net_transport::PeerId> m_guests;
    std::map<net_transport::PeerId, std::uint32_t> m_guest_of;
    std::vector<net_transport::Event> m_raw;
};

} // namespace dream::runtime
