#include "dream/runtime/encrypted_transport.h"

#include "dream/core/log.h"

#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <tuple>
#include <utility>

namespace dream::runtime {

using namespace net_transport;
using net_crypto::Key;
using net_crypto::KeyPair;
using net_crypto::SessionKeys;
using net_crypto::Side;

namespace {

// The handshake's messages, sent as they are, and sealed ones (ADR 0118):
//
//     Hello      1, version, the client's key for this connection (32 bytes)
//     Welcome    2, version, the host's key for this connection, the host's identity
//     Message    3, counter (8 bytes, little-endian), the game's message sealed
//     Ready      4, counter, nothing sealed: the client has its keys
constexpr std::byte k_hello{1};
constexpr std::byte k_welcome{2};
constexpr std::byte k_message{3};
constexpr std::byte k_ready{4};
// Changes whenever the handshake or the sealing does, so ends of different versions refuse each
// other rather than misread each other.
constexpr std::byte k_version{1};

constexpr std::size_t k_header = 1 + 8;
constexpr std::size_t k_hello_size = 2 + net_crypto::k_key_size;
constexpr std::size_t k_welcome_size = 2 + 2 * net_crypto::k_key_size;

std::uint16_t stream_of(std::uint8_t channel, Delivery delivery) {
    return static_cast<std::uint16_t>(channel * 2 + (delivery == Delivery::Unreliable ? 1 : 0));
}

net_crypto::Nonce nonce_of(std::uint64_t counter, std::uint8_t channel, Delivery delivery) {
    net_crypto::Nonce nonce{};
    for (std::size_t i = 0; i < 8; ++i) {
        nonce[i] = static_cast<std::byte>((counter >> (8 * i)) & 0xFF);
    }
    nonce[8] = static_cast<std::byte>(channel);
    nonce[9] = static_cast<std::byte>(delivery == Delivery::Unreliable ? 1 : 0);
    return nonce;
}

Key key_at(std::span<const std::byte> data, std::size_t offset) {
    Key key{};
    std::memcpy(key.data(), data.data() + offset, key.size());
    return key;
}

} // namespace

std::string key_text(const Key& key) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(key.size() * 2);
    for (const std::byte value : key) {
        const auto bits = std::to_integer<unsigned>(value);
        text.push_back(digits[bits >> 4]);
        text.push_back(digits[bits & 0xF]);
    }
    return text;
}

std::optional<Key> parse_key(std::string_view text) {
    if (text.size() != net_crypto::k_key_size * 2) {
        return std::nullopt;
    }
    const auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    };
    Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        const int high = digit(text[2 * i]);
        const int low = digit(text[2 * i + 1]);
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        key[i] = static_cast<std::byte>(high * 16 + low);
    }
    return key;
}

EncryptedTransport::EncryptedTransport(std::unique_ptr<TransportBackend> inner,
                                       std::unique_ptr<net_crypto::CryptoBackend> crypto,
                                       KeyPair identity, std::optional<Key> server_key,
                                       Clock clock)
    : m_inner(std::move(inner)), m_crypto(std::move(crypto)), m_identity(identity),
      m_server_key(server_key), m_clock(std::move(clock)) {}

EncryptedTransport::~EncryptedTransport() {
    close();
}

double EncryptedTransport::now() const {
    if (m_clock) {
        return m_clock();
    }
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

bool EncryptedTransport::available() const {
    return m_inner != nullptr && m_inner->available() && m_crypto != nullptr &&
           m_crypto->available();
}

core::Result<void> EncryptedTransport::host(const HostDesc& desc) {
    return m_inner->host(desc);
}

core::Result<PeerId> EncryptedTransport::connect(const ConnectDesc& desc) {
    return connect_expecting(desc, m_server_key);
}

core::Result<PeerId> EncryptedTransport::connect_expecting(const ConnectDesc& desc,
                                                          std::optional<Key> identity) {
    core::Result<PeerId> id = m_inner->connect(desc);
    if (id.has_value()) {
        Peer& peer = m_peers[id.value()];
        peer = Peer{};
        peer.side = Side::Client;
        peer.stage = Stage::Connecting;
        peer.since = now();
        peer.expected = identity;
    }
    return id;
}

core::Result<void> EncryptedTransport::search(const SearchDesc& desc) {
    return m_inner->search(desc);
}

core::Result<void> EncryptedTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                            std::span<const std::byte> data) {
    const auto found = m_peers.find(peer);
    if (found == m_peers.end() || !found->second.reported) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("Peer {} isn't connected", peer)};
    }
    return seal_and_send(peer, found->second, std::to_integer<std::uint8_t>(k_message), channel,
                         delivery, data);
}

core::Result<void> EncryptedTransport::seal_and_send(PeerId id, Peer& peer, std::uint8_t kind,
                                                     std::uint8_t channel, Delivery delivery,
                                                     std::span<const std::byte> data) {
    const std::uint64_t counter = ++peer.sent[stream_of(channel, delivery)];
    std::array<std::byte, k_header> header{};
    header[0] = static_cast<std::byte>(kind);
    for (std::size_t i = 0; i < 8; ++i) {
        header[1 + i] = static_cast<std::byte>((counter >> (8 * i)) & 0xFF);
    }
    m_buffer.assign(header.begin(), header.end());
    if (core::Result<void> sealed = m_crypto->seal(peer.keys.send,
                                                   nonce_of(counter, channel, delivery), header,
                                                   data, m_buffer);
        !sealed.has_value()) {
        return sealed;
    }
    return m_inner->send(id, channel, delivery, m_buffer);
}

void EncryptedTransport::disconnect(PeerId peer) {
    m_inner->disconnect(peer);
}

void EncryptedTransport::poll(std::vector<Event>& events) {
    m_inner_events.clear();
    m_inner->poll(m_inner_events);
    for (Event& event : m_inner_events) {
        switch (event.kind) {
        case Event::Kind::Found:
            events.push_back(std::move(event));
            break;
        case Event::Kind::Connected: {
            const auto found = m_peers.find(event.peer);
            if (found != m_peers.end() && found->second.side == Side::Client) {
                Peer& peer = found->second;
                core::Result<KeyPair> ephemeral = m_crypto->generate_key_pair();
                if (!ephemeral.has_value()) {
                    DREAM_LOG_ERROR("No key for the connection to peer {}: {}", event.peer,
                                    ephemeral.error().message);
                    drop(event.peer, events);
                    break;
                }
                peer.ephemeral = ephemeral.value();
                peer.connected = std::move(event);
                peer.stage = Stage::AwaitingWelcome;
                peer.since = now();
                std::array<std::byte, k_hello_size> hello{};
                hello[0] = k_hello;
                hello[1] = k_version;
                std::memcpy(hello.data() + 2, peer.ephemeral.public_key.data(),
                            net_crypto::k_key_size);
                if (const core::Result<void> sent =
                        m_inner->send(peer.connected.peer, 0, Delivery::Reliable, hello);
                    !sent.has_value()) {
                    DREAM_LOG_WARNING("Peer {} wasn't greeted: {}", peer.connected.peer,
                                      sent.error().message);
                }
            } else {
                Peer& peer = m_peers[event.peer];
                peer = Peer{};
                peer.side = Side::Server;
                peer.stage = Stage::AwaitingHello;
                peer.since = now();
                peer.connected = std::move(event);
            }
            break;
        }
        case Event::Kind::Disconnected: {
            const auto found = m_peers.find(event.peer);
            if (found == m_peers.end()) {
                break;
            }
            if (found->second.reported || found->second.side == Side::Client) {
                events.push_back(std::move(event));
            }
            m_peers.erase(found);
            break;
        }
        case Event::Kind::Received: {
            const auto found = m_peers.find(event.peer);
            if (found == m_peers.end()) {
                ++m_refused;
                break;
            }
            receive(event.peer, found->second, event, events);
            break;
        }
        }
    }

    const double time = now();
    std::vector<PeerId> late;
    for (const auto& [id, peer] : m_peers) {
        if (peer.stage != Stage::Ready && time - peer.since > k_handshake_timeout_ms) {
            late.push_back(id);
        }
    }
    for (const PeerId id : late) {
        DREAM_LOG_WARNING("Peer {} didn't finish agreeing on keys in time", id);
        drop(id, events);
    }
}

void EncryptedTransport::receive(PeerId id, Peer& peer, Event& event, std::vector<Event>& events) {
    const std::span<const std::byte> data = event.data;
    const std::byte kind = data.empty() ? std::byte{0} : data[0];
    if (kind == k_hello && peer.side == Side::Server && peer.stage == Stage::AwaitingHello) {
        on_hello(id, peer, data);
        return;
    }
    if (kind == k_welcome && peer.side == Side::Client && peer.stage == Stage::AwaitingWelcome) {
        on_welcome(id, peer, data, events);
        return;
    }
    if ((kind == k_message || kind == k_ready) &&
        (peer.stage == Stage::Ready || peer.stage == Stage::AwaitingFirst)) {
        on_sealed(id, peer, event, events);
        return;
    }
    ++m_refused;
    if (peer.stage != Stage::Ready) {
        DREAM_LOG_WARNING("Peer {} doesn't encrypt, or encrypts another way: disconnecting it", id);
        drop(id, events);
    }
}

core::Result<SessionKeys> EncryptedTransport::mix(const SessionKeys& first,
                                                   const SessionKeys& second) {
    std::array<std::byte, 2 * net_crypto::k_key_size> both{};
    SessionKeys mixed;
    for (const auto [out, a, b] : {std::tuple{&mixed.receive, &first.receive, &second.receive},
                                   std::tuple{&mixed.send, &first.send, &second.send}}) {
        std::memcpy(both.data(), a->data(), a->size());
        std::memcpy(both.data() + a->size(), b->data(), b->size());
        core::Result<Key> hashed = m_crypto->hash(both);
        if (!hashed.has_value()) {
            return hashed.error();
        }
        *out = hashed.value();
    }
    return mixed;
}

void EncryptedTransport::on_hello(PeerId id, Peer& peer, std::span<const std::byte> data) {
    std::vector<Event> none;
    if (data.size() != k_hello_size || data[1] != k_version) {
        ++m_refused;
        DREAM_LOG_WARNING("Peer {} encrypts with another version of the engine: disconnecting it",
                          id);
        drop(id, none);
        return;
    }
    const Key client_key = key_at(data, 2);
    core::Result<KeyPair> ephemeral = m_crypto->generate_key_pair();
    if (!ephemeral.has_value()) {
        DREAM_LOG_ERROR("No key for the connection from peer {}: {}", id,
                        ephemeral.error().message);
        drop(id, none);
        return;
    }
    peer.ephemeral = ephemeral.value();
    const core::Result<SessionKeys> first =
        m_crypto->session_keys(Side::Server, peer.ephemeral, client_key);
    const core::Result<SessionKeys> second =
        m_crypto->session_keys(Side::Server, m_identity, client_key);
    core::Result<SessionKeys> mixed =
        first.has_value() && second.has_value() ? mix(first.value(), second.value())
                                                : core::Result<SessionKeys>{core::Error{
                                                      core::ErrorCode::InvalidArgument,
                                                      "Its key agrees on nothing safe"}};
    if (!mixed.has_value()) {
        ++m_refused;
        DREAM_LOG_WARNING("Peer {} gave a key that can't be used: {}", id,
                          mixed.error().message);
        drop(id, none);
        return;
    }
    peer.keys = mixed.value();
    peer.stage = Stage::AwaitingFirst;

    std::array<std::byte, k_welcome_size> welcome{};
    welcome[0] = k_welcome;
    welcome[1] = k_version;
    std::memcpy(welcome.data() + 2, peer.ephemeral.public_key.data(), net_crypto::k_key_size);
    std::memcpy(welcome.data() + 2 + net_crypto::k_key_size, m_identity.public_key.data(),
                net_crypto::k_key_size);
    if (const core::Result<void> sent = m_inner->send(id, 0, Delivery::Reliable, welcome);
        !sent.has_value()) {
        DREAM_LOG_WARNING("Peer {} wasn't answered: {}", id, sent.error().message);
    }
}

void EncryptedTransport::on_welcome(PeerId id, Peer& peer, std::span<const std::byte> data,
                                    std::vector<Event>& events) {
    if (data.size() != k_welcome_size || data[1] != k_version) {
        ++m_refused;
        DREAM_LOG_ERROR("The host encrypts with another version of the engine");
        drop(id, events);
        return;
    }
    const Key host_key = key_at(data, 2);
    const Key identity = key_at(data, 2 + net_crypto::k_key_size);
    if (peer.expected.has_value() && *peer.expected != identity) {
        ++m_refused;
        DREAM_LOG_ERROR("The host isn't the one expected: its key is {}, not {}",
                        key_text(identity), key_text(*peer.expected));
        drop(id, events);
        return;
    }
    const core::Result<SessionKeys> first =
        m_crypto->session_keys(Side::Client, peer.ephemeral, host_key);
    const core::Result<SessionKeys> second =
        m_crypto->session_keys(Side::Client, peer.ephemeral, identity);
    core::Result<SessionKeys> mixed =
        first.has_value() && second.has_value() ? mix(first.value(), second.value())
                                                : core::Result<SessionKeys>{core::Error{
                                                      core::ErrorCode::InvalidArgument,
                                                      "Its keys agree on nothing safe"}};
    if (!mixed.has_value()) {
        ++m_refused;
        DREAM_LOG_ERROR("The host gave keys that can't be used: {}", mixed.error().message);
        drop(id, events);
        return;
    }
    peer.keys = mixed.value();
    peer.identity = identity;
    peer.stage = Stage::Ready;
    if (peer.expected.has_value()) {
        DREAM_LOG_INFO("The host's key is the one expected");
    } else {
        DREAM_LOG_INFO("The host's key is {}: set network.encryption.server_key to it to make "
                       "sure it is this host next time",
                       key_text(identity));
    }
    if (const core::Result<void> sent = seal_and_send(
            id, peer, std::to_integer<std::uint8_t>(k_ready), 0, Delivery::Reliable, {});
        !sent.has_value()) {
        DREAM_LOG_WARNING("The host wasn't told the keys are ready: {}", sent.error().message);
    }
    report_connected(id, peer, events);
}

void EncryptedTransport::on_sealed(PeerId id, Peer& peer, Event& event,
                                   std::vector<Event>& events) {
    const std::span<const std::byte> data = event.data;
    if (data.size() < k_header + net_crypto::k_tag_size) {
        ++m_refused;
        return;
    }
    std::uint64_t counter = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        counter |= std::to_integer<std::uint64_t>(data[1 + i]) << (8 * i);
    }
    Window& window = peer.received[stream_of(event.channel, event.delivery)];
    bool fresh = false;
    if (event.delivery == Delivery::Reliable) {
        fresh = counter == window.highest + 1;
    } else if (counter > window.highest) {
        fresh = true;
    } else {
        const std::uint64_t late = window.highest - counter;
        fresh = late < window.seen.size() && !window.seen[late];
    }
    if (!fresh) {
        ++m_refused;
        return;
    }
    m_buffer.clear();
    if (const core::Result<void> opened =
            m_crypto->open(peer.keys.receive, nonce_of(counter, event.channel, event.delivery),
                           data.first(k_header), data.subspan(k_header), m_buffer);
        !opened.has_value()) {
        ++m_refused;
        return;
    }
    if (counter > window.highest) {
        const std::uint64_t ahead = counter - window.highest;
        window.seen = ahead >= window.seen.size() ? std::bitset<256>{} : window.seen << ahead;
        window.seen.set(0);
        window.highest = counter;
    } else {
        window.seen.set(window.highest - counter);
    }

    if (peer.stage == Stage::AwaitingFirst) {
        peer.stage = Stage::Ready;
        report_connected(id, peer, events);
    }
    if (data[0] == k_message) {
        event.data.assign(m_buffer.begin(), m_buffer.end());
        events.push_back(std::move(event));
    }
}

void EncryptedTransport::report_connected(PeerId id, Peer& peer, std::vector<Event>& events) {
    peer.reported = true;
    Event connected = peer.connected;
    connected.kind = Event::Kind::Connected;
    connected.peer = id;
    events.push_back(std::move(connected));
}

void EncryptedTransport::drop(PeerId id, std::vector<Event>& events) {
    const auto found = m_peers.find(id);
    if (found == m_peers.end()) {
        return;
    }
    m_inner->disconnect(id);
    if (found->second.reported || found->second.side == Side::Client) {
        Event left;
        left.kind = Event::Kind::Disconnected;
        left.peer = id;
        events.push_back(std::move(left));
    }
    m_peers.erase(found);
}

std::optional<Key> EncryptedTransport::identity_of(PeerId peer) const {
    const auto found = m_peers.find(peer);
    return found != m_peers.end() ? found->second.identity : std::nullopt;
}

PeerStats EncryptedTransport::stats(PeerId peer) const {
    return m_inner->stats(peer);
}

std::uint16_t EncryptedTransport::port() const {
    return m_inner->port();
}

void EncryptedTransport::close() {
    if (m_inner != nullptr) {
        m_inner->close();
    }
    m_peers.clear();
}

} // namespace dream::runtime
