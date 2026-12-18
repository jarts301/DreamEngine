#pragma once

#include "dream/core/result.h"
#include "dream/net_crypto/net_crypto.h"
#include "dream/net_transport/net_transport.h"

#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

// A key as 64 hexadecimal digits, as logs and settings show it.
[[nodiscard]] std::string key_text(const net_crypto::Key& key);
// Nothing unless `text` is 64 hexadecimal digits.
[[nodiscard]] std::optional<net_crypto::Key> parse_key(std::string_view text);

// Wraps a transport and encrypts everything sent through it (ADR 0118). When a connection opens,
// the two ends agree on keys of its own: the end that connected sends a key made for this
// connection; the host answers with one of its own and its lasting key, its identity; and each
// end mixes the exchanges of both. Only the host holding the identity's secret key can make the
// same keys, so a client that knows the identity it expects can't be fooled by another host.
//
// Every message is then sealed with a counter of its own channel and delivery. A message that was
// changed, sealed for another connection or channel, or sent before, is dropped and counted by
// refused(). Reliable messages must come in order, as the transport delivers them; unreliable ones
// may come out of order, up to 256 messages late.
//
// Nothing from a peer comes before its Connected: a client's comes when the host has answered,
// and a host's when the client's first sealed message arrives. A peer that doesn't encrypt, or
// doesn't finish in 10 seconds, is disconnected; the host's game never hears of it. Searches are
// not encrypted: they say only which game a host runs, and its port.
class EncryptedTransport final : public net_transport::TransportBackend {
public:
    // Milliseconds from any start; the steady clock when empty.
    using Clock = std::function<double()>;

    // What each message gains: a byte for its kind, 8 for its counter, and the crypto's tag.
    static constexpr std::size_t k_overhead = 1 + 8 + net_crypto::k_tag_size;
    static constexpr double k_handshake_timeout_ms = 10'000.0;

    // `identity` is this end's lasting key pair, which the hosts it runs show to clients. With
    // `server_key`, connections to a host with another identity fail.
    EncryptedTransport(std::unique_ptr<net_transport::TransportBackend> inner,
                       std::unique_ptr<net_crypto::CryptoBackend> crypto,
                       net_crypto::KeyPair identity,
                       std::optional<net_crypto::Key> server_key = {}, Clock clock = {});
    ~EncryptedTransport() override;

    [[nodiscard]] bool available() const override;
    [[nodiscard]] core::Result<void> host(const net_transport::HostDesc& desc) override;
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect(const net_transport::ConnectDesc& desc) override;
    // As connect, expecting the host to have `identity`, or any with none; server_key() aside.
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect_expecting(const net_transport::ConnectDesc& desc,
                      std::optional<net_crypto::Key> identity);
    [[nodiscard]] core::Result<void> search(const net_transport::SearchDesc& desc) override;
    // Fails for a peer this end hasn't been told is connected.
    [[nodiscard]] core::Result<void> send(net_transport::PeerId peer, std::uint8_t channel,
                                          net_transport::Delivery delivery,
                                          std::span<const std::byte> data) override;
    void disconnect(net_transport::PeerId peer) override;
    void poll(std::vector<net_transport::Event>& events) override;
    [[nodiscard]] net_transport::PeerStats stats(net_transport::PeerId peer) const override;
    [[nodiscard]] std::uint16_t port() const override;
    void close() override;

    // This end's identity, which clients of its hosts see.
    [[nodiscard]] const net_crypto::Key& public_key() const {
        return m_identity.public_key;
    }
    // The identity expected of hosts connected to from now on; nothing accepts any.
    void set_server_key(std::optional<net_crypto::Key> key) {
        m_server_key = key;
    }
    [[nodiscard]] const std::optional<net_crypto::Key>& server_key() const {
        return m_server_key;
    }
    // The identity of a host this end connected to, once it answered.
    [[nodiscard]] std::optional<net_crypto::Key> identity_of(net_transport::PeerId peer) const;
    // Messages dropped so far: changed, repeated, unencrypted or from another connection.
    [[nodiscard]] std::uint64_t refused() const {
        return m_refused;
    }

private:
    enum class Stage : std::uint8_t {
        // A client, until the transport connects.
        Connecting,
        // A client, until the host answers.
        AwaitingWelcome,
        // A host, until the client says hello.
        AwaitingHello,
        // A host with keys, until the client's first sealed message.
        AwaitingFirst,
        Ready,
    };

    // Which messages of a channel and delivery came already.
    struct Window {
        std::uint64_t highest = 0;
        // Bit i: whether highest - i came.
        std::bitset<256> seen;
    };

    struct Peer {
        net_crypto::Side side = net_crypto::Side::Server;
        Stage stage = Stage::Connecting;
        double since = 0.0;
        // Whether the game was told it connected, so it must be told it left.
        bool reported = false;
        net_transport::Event connected;
        net_crypto::KeyPair ephemeral;
        net_crypto::SessionKeys keys;
        std::optional<net_crypto::Key> identity;
        std::optional<net_crypto::Key> expected;
        std::map<std::uint16_t, std::uint64_t> sent;
        std::map<std::uint16_t, Window> received;
    };

    [[nodiscard]] double now() const;
    void receive(net_transport::PeerId id, Peer& peer, net_transport::Event& event,
                 std::vector<net_transport::Event>& events);
    void on_hello(net_transport::PeerId id, Peer& peer, std::span<const std::byte> data);
    void on_welcome(net_transport::PeerId id, Peer& peer, std::span<const std::byte> data,
                    std::vector<net_transport::Event>& events);
    void on_sealed(net_transport::PeerId id, Peer& peer, net_transport::Event& event,
                   std::vector<net_transport::Event>& events);
    [[nodiscard]] core::Result<net_crypto::SessionKeys>
    mix(const net_crypto::SessionKeys& first, const net_crypto::SessionKeys& second);
    [[nodiscard]] core::Result<void> seal_and_send(net_transport::PeerId id, Peer& peer,
                                                   std::uint8_t kind, std::uint8_t channel,
                                                   net_transport::Delivery delivery,
                                                   std::span<const std::byte> data);
    // Drops a peer: the game hears it left if it heard it connected, or if it's a host it tried.
    void drop(net_transport::PeerId id, std::vector<net_transport::Event>& events);
    void report_connected(net_transport::PeerId id, Peer& peer,
                          std::vector<net_transport::Event>& events);

    std::unique_ptr<net_transport::TransportBackend> m_inner;
    std::unique_ptr<net_crypto::CryptoBackend> m_crypto;
    net_crypto::KeyPair m_identity;
    std::optional<net_crypto::Key> m_server_key;
    Clock m_clock;
    std::map<net_transport::PeerId, Peer> m_peers;
    std::vector<net_transport::Event> m_inner_events;
    std::vector<std::byte> m_buffer;
    std::uint64_t m_refused = 0;
};

} // namespace dream::runtime
