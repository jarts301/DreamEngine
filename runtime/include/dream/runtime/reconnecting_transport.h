#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/net_crypto/net_crypto.h"
#include "dream/net_transport/net_transport.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

class EncryptedTransport;

// [network.reconnect]'s settings (ADR 0128). Both ends of a connection must agree on `enabled`.
struct ReconnectSettings {
    // Whether connections survive a drop. Off, a connection is the transport's own, as before.
    bool enabled = true;
    // How long a player who dropped may take to come back before the match lets them go.
    double grace_seconds = 15.0;
    // Nothing heard from a peer for this long counts as a drop: a player's end connects again.
    double silence_seconds = 3.0;
    // How long a player's end waits between tries to connect again.
    double retry_seconds = 1.0;
    // Reliable messages a peer hasn't confirmed, in bytes, kept to send again after a drop. A peer
    // that falls further behind is let go.
    std::size_t most_unconfirmed = 1024 * 1024;

    [[nodiscard]] static core::Result<ReconnectSettings> read(const core::Config& config);
};

// Wraps a transport, above the encryption, so a connection survives a drop (ADR 0128): Wi-Fi
// changing to mobile data, a phone putting the game in the background, a moment without signal.
//
// When a player connects, the host gives them a session: a random token, sent only over the
// connection, encrypted when the network encrypts. If the connection drops, the player's end
// connects again to the same address, checks the host has the identity it had, and shows the
// token; the host puts the new connection where the old one was. Peers keep their numbers, and
// reliable messages are numbered on each channel and kept until the other end confirms them, so
// the ones a drop lost are sent again and none comes twice. Unreliable ones sent meanwhile are
// lost, as on any bad network. To the game, a drop looks like a long pause: Waiting when it starts,
// Back when the peer returns, and Disconnected only if it doesn't within the grace period, or
// left on purpose.
//
// Each message gains a byte for its kind, and a reliable one 1 to 10 more for its number. Each end
// sends a short confirmation about four times a second while there is something to confirm, and
// often enough that silence means a drop.
class ReconnectingTransport final : public net_transport::TransportBackend {
public:
    // Seconds from any start; the steady clock when empty.
    using Clock = std::function<double()>;

    static constexpr std::uint8_t k_version = 2;
    // A game's version, at most, in bytes.
    static constexpr std::size_t k_longest_game_version = 64;
    static constexpr std::size_t k_token_size = 16;
    // A player's end gives up on one try to connect again after this long.
    static constexpr double k_try_seconds = 6.0;
    // A host drops a connection that doesn't say who it is in this long.
    static constexpr double k_hello_seconds = 10.0;

    // A change in a connection the game kept.
    struct Change {
        enum class Kind : std::uint8_t {
            // A peer dropped: messages to it wait, and it may come back within the grace period.
            Waiting,
            // It came back, with everything reliable sent while it was away.
            Back,
        };
        Kind kind = Kind::Waiting;
        net_transport::PeerId peer = 0;
    };

    // `encryption`, if the network encrypts, is part of `inner`: players check a host they connect
    // to again has the identity it had.
    ReconnectingTransport(std::unique_ptr<net_transport::TransportBackend> inner,
                          ReconnectSettings settings, EncryptedTransport* encryption = nullptr,
                          Clock clock = {}, std::uint64_t seed = std::random_device{}());
    ~ReconnectingTransport() override;

    [[nodiscard]] bool available() const override;
    [[nodiscard]] core::Result<void> host(const net_transport::HostDesc& desc) override;
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect(const net_transport::ConnectDesc& desc) override;
    [[nodiscard]] core::Result<void> search(const net_transport::SearchDesc& desc) override;
    // To a waiting peer, keeps a reliable message to send when it's back, and drops an unreliable
    // one.
    [[nodiscard]] core::Result<void> send(net_transport::PeerId peer, std::uint8_t channel,
                                          net_transport::Delivery delivery,
                                          std::span<const std::byte> data) override;
    // On purpose: tells the peer, which doesn't come back.
    void disconnect(net_transport::PeerId peer) override;
    void poll(std::vector<net_transport::Event>& events) override;
    [[nodiscard]] net_transport::PeerStats stats(net_transport::PeerId peer) const override;
    [[nodiscard]] std::uint16_t port() const override;
    void close() override;

    // The changes since the last call, which happened during the polls since.
    [[nodiscard]] std::vector<Change> take_changes();
    // Whether `peer` dropped and hasn't come back yet.
    [[nodiscard]] bool waiting(net_transport::PeerId peer) const;
    // While it waits, the seconds left before it is let go; otherwise 0.
    [[nodiscard]] double seconds_left(net_transport::PeerId peer) const;
    // The transport's own peer under `peer`, or 0 while it is away.
    [[nodiscard]] net_transport::PeerId inner_peer(net_transport::PeerId peer) const;
    // Times a peer came back.
    [[nodiscard]] std::uint64_t returns() const {
        return m_returns;
    }
    // Broken messages from peers, dropped.
    [[nodiscard]] std::uint64_t refused() const {
        return m_refused;
    }
    [[nodiscard]] const ReconnectSettings& settings() const {
        return m_settings;
    }

    // For checks: as if this device lost its network for `seconds`. Its connections drop at once,
    // without a word to the other ends, and it neither connects nor takes connections until then.
    void interrupt(double seconds);
    // The game's network version (ADR 0129). A host turns away a player of another one, which
    // then hears Disconnected, with problem() saying why.
    void set_game_version(std::string version);
    [[nodiscard]] const std::string& game_version() const {
        return m_game_version;
    }
    // Why the last host this player connected to turned it away; empty when none did.
    [[nodiscard]] const std::string& problem() const {
        return m_problem;
    }

private:
    enum class Kind : std::uint8_t {
        // A player to its host: who it is. version, token (zeros for a new player), confirmations.
        Hello = 1,
        // A host to a player: version, token, whether it came back, confirmations.
        Welcome,
        // A host to a player: its session isn't known, as when the grace period ran out.
        Unknown,
        // A reliable message: its number on the channel, then the game's bytes.
        Reliable,
        // An unreliable message: the game's bytes.
        Unreliable,
        // The reliable messages received so far on each channel.
        Confirm,
        // The end is leaving on purpose.
        Bye,
        // A host to a player that can't play here: the host's protocol version and game version.
        Refused,
    };

    using Token = std::array<std::byte, k_token_size>;

    struct Kept {
        std::uint8_t channel = 0;
        std::uint64_t number = 0;
        std::vector<std::byte> framed;
    };

    struct Session {
        // Whether this end hosts it; otherwise this end is the player who connected.
        bool hosting = false;
        // The game was told it connected, so it must be told when it leaves.
        bool reported = false;
        // A player's end: the host answered this connection.
        bool welcomed = false;
        // Waiting was reported and Back not yet.
        bool waiting = false;
        // It leaves on purpose: it doesn't come back.
        bool leaving = false;
        net_transport::PeerId inner = 0;
        Token token{};
        std::string address;
        double heard = 0.0;
        double sent_at = 0.0;
        double away_since = 0.0;
        // A player's end: when to try again, and when this try began.
        double next_try = 0.0;
        double try_since = 0.0;
        net_transport::ConnectDesc desc;
        std::optional<net_crypto::Key> host_key;
        std::map<std::uint8_t, std::uint64_t> sent;
        std::map<std::uint8_t, std::uint64_t> received;
        bool confirm_due = false;
        double confirmed_at = -1.0e9;
        std::deque<Kept> unconfirmed;
        std::size_t unconfirmed_bytes = 0;
        // A player's end: messages that came before the host's welcome, as messages on other
        // channels may.
        std::vector<net_transport::Event> early;
    };

    [[nodiscard]] double now() const;
    void on_connected(net_transport::Event& event);
    void on_disconnected(net_transport::PeerId inner, std::vector<net_transport::Event>& events);
    void on_received(net_transport::Event& event, std::vector<net_transport::Event>& events);
    void on_hello(net_transport::PeerId inner, std::span<const std::byte> data,
                  std::vector<net_transport::Event>& events);
    void on_message(net_transport::PeerId id, Session& session, net_transport::Event& event,
                    std::vector<net_transport::Event>& events);
    void on_welcome(net_transport::PeerId id, Session& session, std::span<const std::byte> data,
                    std::vector<net_transport::Event>& events);
    // The peer dropped; a player's end tries again.
    void away(net_transport::PeerId id, Session& session);
    void back(net_transport::PeerId id, Session& session);
    void end(net_transport::PeerId id, std::vector<net_transport::Event>& events);
    void detach(Session& session);
    // Forgets the messages the peer confirmed.
    void confirm(Session& session, const std::map<std::uint8_t, std::uint64_t>& confirmed);
    void send_again(Session& session);
    void on_refused(std::span<const std::byte> data);
    void send_control(net_transport::PeerId inner, std::span<const std::byte> data,
                      net_transport::Delivery delivery = net_transport::Delivery::Reliable);
    void try_again(net_transport::PeerId id, Session& session);
    void tick(std::vector<net_transport::Event>& events);
    // Closes the transport and hosts again on the same port, with every session away.
    void reopen();
    [[nodiscard]] Token new_token();

    std::unique_ptr<net_transport::TransportBackend> m_inner;
    ReconnectSettings m_settings;
    EncryptedTransport* m_encryption = nullptr;
    Clock m_clock;
    std::mt19937_64 m_random;
    bool m_hosting = false;
    // The players a host takes. Its transport takes twice as many connections, so a player's new
    // one gets in while its old one, dead without a word, still holds a place.
    std::uint32_t m_max_players = 0;
    // What the transport hosts, and when to host it again after this device was stopped.
    net_transport::HostDesc m_hosted;
    std::optional<double> m_reopen_at;
    net_transport::PeerId m_next = 1;
    std::map<net_transport::PeerId, Session> m_sessions;
    std::map<net_transport::PeerId, net_transport::PeerId> m_by_inner;
    // A host: connections that haven't said who they are, since when, and their addresses.
    std::map<net_transport::PeerId, std::pair<double, std::string>> m_pending;
    std::vector<net_transport::Event> m_raw;
    std::vector<net_transport::Event> m_queued;
    std::vector<Change> m_changes;
    double m_blocked_until = -1.0e9;
    // When poll last ran: a longer gap than the silence means this device was stopped, as a phone
    // stops a game in the background, and its connections may be dead without a word.
    std::optional<double> m_last_poll;
    std::uint64_t m_returns = 0;
    std::uint64_t m_refused = 0;
    std::string m_game_version;
    std::string m_problem;
};

} // namespace dream::runtime
