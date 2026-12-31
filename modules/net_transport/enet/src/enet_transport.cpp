// UDP through enet6, ENet with IPv6 (ADR 0114, 0125, 0127): connections, and reliable and unreliable
// channels, over IPv4 and IPv6. A host takes both on one dual-stack socket; a connection goes to
// the name's IPv4 address where the network has IPv4, and to IPv6 otherwise, so an iPhone on an
// IPv6-only network with NAT64 reaches IPv4 servers through the addresses its system makes up.
//
// A host also answers searches on the port after its own, over IPv4: a searcher broadcasts
// "DREAMNET1?<game>" there, and to this device, and each host of that game answers
// "DREAMNET1!<port>" to the searcher alone. IPv6 has no broadcast, and its link-local addresses
// need an interface that ENet's addresses don't carry. iOS lets an app broadcast only with Apple's
// multicast entitlement, so without it a search there fails, and says so.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <enet6/enet.h>

#if defined(_WIN32)
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/net_transport/net_transport.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace dream::modules {
namespace {

using namespace net_transport;

constexpr std::string_view k_query = "DREAMNET1?";
constexpr std::string_view k_answer = "DREAMNET1!";
// Peers a transport that only connects can have at once.
constexpr std::size_t k_most_outgoing = 8;
constexpr std::size_t k_most_channels = 16;
// The longest that closing waits for the other ends to answer the last messages.
constexpr std::chrono::milliseconds k_last_messages{250};

// ENet is set up once for the program, while any transport needs it.
std::mutex g_users_mutex;
int g_users = 0;

bool start_enet() {
    const std::scoped_lock lock(g_users_mutex);
    if (g_users == 0 && enet_initialize() != 0) {
        return false;
    }
    ++g_users;
    return true;
}

void stop_enet() {
    const std::scoped_lock lock(g_users_mutex);
    if (--g_users == 0) {
        enet_deinitialize();
    }
}

PeerId id_of(const ENetPeer* peer) {
    return static_cast<PeerId>(reinterpret_cast<std::uintptr_t>(peer->data));
}

// An IPv4 address reaching a dual-stack socket comes as IPv6, ::ffff:a.b.c.d; it is shown as IPv4,
// as it was given.
bool is_mapped_ipv4(const ENetAddress& address) {
    if (address.type != ENET_ADDRESS_TYPE_IPV6) {
        return false;
    }
    std::array<std::uint8_t, 16> bytes{};
    std::memcpy(bytes.data(), address.host.v6, bytes.size());
    return std::all_of(bytes.begin(), bytes.begin() + 10, [](std::uint8_t b) { return b == 0; }) &&
           bytes[10] == 0xff && bytes[11] == 0xff;
}

std::string address_text(const ENetAddress& address) {
    if (is_mapped_ipv4(address)) {
        std::array<std::uint8_t, 16> bytes{};
        std::memcpy(bytes.data(), address.host.v6, bytes.size());
        return std::format("{}.{}.{}.{}", bytes[12], bytes[13], bytes[14], bytes[15]);
    }
    // enet6 writes the port after the address when it isn't 0; events give the port apart.
    ENetAddress host = address;
    host.port = 0;
    std::array<char, ENET_ADDRESS_MAX_LENGTH> text{};
    if (enet_address_get_host_ip(&host, text.data(), text.size()) != 0) {
        return {};
    }
    return text.data();
}

// enet6 6.1.4's enet_address_is_any and enet_address_is_loopback give the opposite answer, so the
// transport asks its own.
bool is_any(const ENetAddress& address) {
    if (address.type == ENET_ADDRESS_TYPE_IPV4) {
        return std::all_of(std::begin(address.host.v4), std::end(address.host.v4),
                           [](enet_uint8 b) { return b == 0; });
    }
    return std::all_of(std::begin(address.host.v6), std::end(address.host.v6),
                       [](enet_uint16 b) { return b == 0; });
}

bool is_ipv4_loopback(const ENetAddress& address) {
    return address.type == ENET_ADDRESS_TYPE_IPV4 && address.host.v4[0] == 127;
}

// The address to connect to for `name`, an address or a host name. IPv4 where the network offers
// it, since a server's IPv6 isn't always forwarded (a container's published port, say), and IPv6
// where it's all there is. On an IPv6-only network with NAT64, the system answers for IPv4 with
// IPv6 addresses it makes up; Apple's systems only do it for an IPv4 address when asked with
// AI_DEFAULT, and Android's and Windows' translate IPv4 themselves.
bool resolve(const std::string& name, ENetAddress& address) {
    ENetAddress literal{};
    const bool numeric = enet_address_set_host_ip(&literal, name.c_str()) == 0;
    literal.port = 0;
#if !defined(__APPLE__)
    if (numeric) {
        address = literal;
        return true;
    }
#else
    if (numeric && literal.type == ENET_ADDRESS_TYPE_IPV6) {
        address = literal;
        return true;
    }
#endif
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
#if defined(__APPLE__)
    hints.ai_flags = AI_DEFAULT;
#else
    // Only the kinds this device has an address of, so an IPv6-only one gets no IPv4.
    hints.ai_flags = AI_ADDRCONFIG;
#endif
    addrinfo* found = nullptr;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0 || found == nullptr) {
        // An address still stands where the lookup refuses it, as 127.0.0.1 on a device with no
        // network.
        if (numeric) {
            address = literal;
        }
        return numeric;
    }
    bool chosen = false;
    for (const int family : {AF_INET, AF_INET6}) {
        for (const addrinfo* entry = found; entry != nullptr && !chosen; entry = entry->ai_next) {
            std::array<char, NI_MAXHOST> text{};
            if (entry->ai_family != family ||
                getnameinfo(entry->ai_addr, static_cast<socklen_t>(entry->ai_addrlen), text.data(),
                            static_cast<socklen_t>(text.size()), nullptr, 0, NI_NUMERICHOST) != 0) {
                continue;
            }
            ENetAddress candidate{};
            // A link-local address names its interface, which ENet's addresses can't carry.
            if (enet_address_set_host_ip(&candidate, text.data()) == 0) {
                candidate.port = 0;
                address = candidate;
                chosen = true;
            }
        }
    }
    freeaddrinfo(found);
    return chosen;
}

// What a host's socket reaches.
enum class Stack : std::uint8_t { IPv4, IPv6, Dual };

struct CreatedHost {
    ENetHost* host = nullptr;
    Stack stack = Stack::IPv4;
};

// A host for `address` (nullptr for one that only connects): dual-stack where the device has IPv6,
// so it takes and reaches both, and IPv4 alone where it hasn't, as in a container without IPv6. A
// host on a given address takes that address's kind alone.
CreatedHost create_host(const ENetAddress* address, std::size_t peers, std::size_t channels) {
    if (address != nullptr && !is_any(*address)) {
        return {enet_host_create(address->type, address, peers, channels, 0, 0),
                address->type == ENET_ADDRESS_TYPE_IPV6 ? Stack::IPv6 : Stack::IPv4};
    }
    ENetAddress any{};
    if (address != nullptr) {
        enet_address_build_any(&any, ENET_ADDRESS_TYPE_IPV6);
        any.port = address->port;
    }
    if (ENetHost* const host = enet_host_create(
            ENET_ADDRESS_TYPE_ANY, address != nullptr ? &any : nullptr, peers, channels, 0, 0)) {
        return {host, Stack::Dual};
    }
    if (address != nullptr) {
        enet_address_build_any(&any, ENET_ADDRESS_TYPE_IPV4);
        any.port = address->port;
    }
    return {enet_host_create(ENET_ADDRESS_TYPE_IPV4, address != nullptr ? &any : nullptr, peers,
                             channels, 0, 0),
            Stack::IPv4};
}

// Puts `address` in the form a socket of `stack` sends to, or fails when it can't reach it: a
// dual-stack socket reaches IPv4 as ::ffff:a.b.c.d, and an IPv4 one reaches no IPv6 address.
bool fit_address(Stack stack, ENetAddress& address) {
    switch (stack) {
    case Stack::IPv4:
        return address.type == ENET_ADDRESS_TYPE_IPV4;
    case Stack::IPv6:
        return address.type == ENET_ADDRESS_TYPE_IPV6;
    case Stack::Dual:
        if (address.type == ENET_ADDRESS_TYPE_IPV4) {
            enet_address_convert_ipv6(&address);
        }
        return true;
    }
    return false;
}

ENetSocket open_datagram_socket(const ENetAddress& address, bool broadcast) {
    const ENetSocket socket = enet_socket_create(address.type, ENET_SOCKET_TYPE_DATAGRAM);
    if (socket == ENET_SOCKET_NULL) {
        return ENET_SOCKET_NULL;
    }
    if (enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1) != 0 ||
        (broadcast && enet_socket_set_option(socket, ENET_SOCKOPT_BROADCAST, 1) != 0) ||
        enet_socket_bind(socket, &address) != 0) {
        enet_socket_destroy(socket);
        return ENET_SOCKET_NULL;
    }
    return socket;
}

// Whether the datagram left.
bool send_text(ENetSocket socket, const ENetAddress& to, std::string_view text) {
    ENetBuffer buffer{};
    buffer.data = const_cast<char*>(text.data());
    buffer.dataLength = text.size();
    return enet_socket_send(socket, &to, &buffer, 1) >= 0;
}

// Reads one datagram, or gives false when none waits.
bool receive_text(ENetSocket socket, ENetAddress& from, std::string& text) {
    std::array<char, 512> data{};
    ENetBuffer buffer{};
    buffer.data = data.data();
    buffer.dataLength = data.size();
    const int length = enet_socket_receive(socket, &from, &buffer, 1);
    if (length <= 0) {
        return false;
    }
    text.assign(data.data(), static_cast<std::size_t>(length));
    return true;
}

class EnetTransport final : public TransportBackend {
public:
    EnetTransport() : m_started(start_enet()) {
        if (!m_started) {
            DREAM_LOG_ERROR("ENet couldn't start");
        }
    }

    ~EnetTransport() override {
        close();
        if (m_started) {
            stop_enet();
        }
    }

    bool available() const override {
        return m_started;
    }

    core::Result<void> host(const HostDesc& desc) override {
        if (!m_started) {
            return core::Error{core::ErrorCode::IoError, "ENet couldn't start"};
        }
        if (m_host != nullptr) {
            return core::Error{core::ErrorCode::InvalidArgument, "This transport already hosts"};
        }
        if (desc.channels == 0 || desc.channels > k_most_channels) {
            return core::Error{core::ErrorCode::InvalidArgument, "A host needs 1 to 16 channels"};
        }
        ENetAddress address{};
        enet_address_build_any(&address, ENET_ADDRESS_TYPE_IPV6);
        if (!desc.address.empty() && enet_address_set_host_ip(&address, desc.address.c_str()) != 0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' isn't an address to host on", desc.address)};
        }
        address.port = desc.port;
        const CreatedHost created = create_host(&address, desc.max_peers, desc.channels);
        if (created.host == nullptr) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Port {} couldn't be opened; it may be in use",
                                           desc.port)};
        }
        m_host = created.host;
        m_host_stack = created.stack;
        m_game = desc.game;
        // Searches are answered on the next port, over IPv4: on this device alone for a host on
        // 127.0.0.1, and on every network otherwise.
        ENetAddress answers{};
        enet_address_build_any(&answers, ENET_ADDRESS_TYPE_IPV4);
        if (is_ipv4_loopback(address)) {
            enet_address_build_loopback(&answers, ENET_ADDRESS_TYPE_IPV4);
        }
        answers.port = static_cast<enet_uint16>(m_host->address.port + 1);
        if (m_host_stack != Stack::IPv6) {
            m_answers = open_datagram_socket(answers, false);
        }
        if (m_answers == ENET_SOCKET_NULL && m_host_stack != Stack::IPv6) {
            DREAM_LOG_WARNING("Port {} couldn't be opened, so searches won't find this host",
                              m_host->address.port + 1);
        }
        return {};
    }

    core::Result<PeerId> connect(const ConnectDesc& desc) override {
        if (!m_started) {
            return core::Error{core::ErrorCode::IoError, "ENet couldn't start"};
        }
        if (desc.channels == 0 || desc.channels > k_most_channels) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "A connection needs 1 to 16 channels"};
        }
        ENetAddress address{};
        if (!resolve(desc.address, address)) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("'{}' isn't an address the network knows", desc.address)};
        }
        address.port = desc.port;
        ENetHost* from = m_host;
        Stack stack = m_host_stack;
        if (from == nullptr) {
            if (m_outgoing == nullptr) {
                const CreatedHost created = create_host(nullptr, k_most_outgoing, k_most_channels);
                m_outgoing = created.host;
                m_outgoing_stack = created.stack;
            }
            if (m_outgoing == nullptr) {
                return core::Error{core::ErrorCode::IoError, "No port could be opened to connect"};
            }
            from = m_outgoing;
            stack = m_outgoing_stack;
        }
        if (!fit_address(stack, address)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' is {}, which this end can't reach", desc.address,
                                           address.type == ENET_ADDRESS_TYPE_IPV6 ? "IPv6"
                                                                                   : "IPv4")};
        }
        // The token travels as ENet's connect data, which the host's connect event gives.
        ENetPeer* const peer = enet_host_connect(from, &address, desc.channels, desc.token);
        if (peer == nullptr) {
            return core::Error{core::ErrorCode::IoError, "No more connections can be made"};
        }
        const PeerId id = m_next_peer++;
        peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
        m_peers.emplace(id, peer);
        return id;
    }

    core::Result<void> search(const SearchDesc& desc) override {
        if (!m_started) {
            return core::Error{core::ErrorCode::IoError, "ENet couldn't start"};
        }
        if (m_search == ENET_SOCKET_NULL) {
            ENetAddress any{};
            enet_address_build_any(&any, ENET_ADDRESS_TYPE_IPV4);
            m_search = open_datagram_socket(any, true);
            if (m_search == ENET_SOCKET_NULL) {
                return core::Error{core::ErrorCode::IoError, "No port could be opened to search"};
            }
        }
        m_found.clear();
        const std::string query = std::string(k_query) + desc.game;
        ENetAddress to{};
        enet_address_set_host_ip(&to, "255.255.255.255");
        to.port = static_cast<enet_uint16>(desc.port + 1);
        const bool broadcast = send_text(m_search, to, query);
        // Broadcasts don't reach a host on this device's own address, so it is asked too.
        enet_address_build_loopback(&to, ENET_ADDRESS_TYPE_IPV4);
        to.port = static_cast<enet_uint16>(desc.port + 1);
        send_text(m_search, to, query);
        if (!broadcast) {
#if defined(__APPLE__) && TARGET_OS_IPHONE
            return core::Error{core::ErrorCode::IoError,
                               "iOS lets a game search the local network only with Apple's "
                               "multicast entitlement; join by address instead"};
#else
            return core::Error{core::ErrorCode::IoError,
                               "This device couldn't send to the local network"};
#endif
        }
        return {};
    }

    core::Result<void> send(PeerId peer, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override {
        const auto found = m_peers.find(peer);
        if (found == m_peers.end() || found->second->state != ENET_PEER_STATE_CONNECTED) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("Peer {} isn't connected", peer)};
        }
        ENetPeer* const to = found->second;
        if (channel >= to->channelCount) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Peer {} has no channel {}", peer, channel)};
        }
        // Without its second flag, ENet makes an unreliable message too big for one datagram a
        // reliable one, and the other end, told so, couldn't open it: encryption seals a message
        // by how it was sent. (It also does that to one in 65,535, which is lost, as they may be.)
        ENetPacket* const packet = enet_packet_create(
            data.data(), data.size(),
            delivery == Delivery::Reliable ? ENET_PACKET_FLAG_RELIABLE
                                           : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT);
        if (packet == nullptr || enet_peer_send(to, channel, packet) != 0) {
            if (packet != nullptr) {
                enet_packet_destroy(packet);
            }
            return core::Error{core::ErrorCode::IoError,
                               std::format("A message to peer {} couldn't be sent", peer)};
        }
        m_bytes[peer].bytes_sent += data.size();
        // Sent now rather than on the next poll, a frame later.
        enet_host_flush(to->host);
        return {};
    }

    void disconnect(PeerId peer) override {
        if (const auto found = m_peers.find(peer); found != m_peers.end()) {
            // After what was queued for it, as the interface promises: enet_peer_disconnect would
            // drop that. A peer that never answers still times out.
            ENetPeer* const connection = found->second;
            enet_peer_disconnect_later(connection, 0);
            // ENet lets go of one that never connected without an event, and gives its place to
            // the next: the number must not lead there.
            if (connection->state == ENET_PEER_STATE_DISCONNECTED) {
                connection->data = nullptr;
                m_peers.erase(found);
                m_bytes.erase(peer);
                m_given_up.push_back(peer);
            }
        }
    }

    void poll(std::vector<Event>& events) override {
        answer_searches();
        read_answers(events);
        for (const PeerId peer : m_given_up) {
            events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
        }
        m_given_up.clear();
        for (ENetHost* const host : {m_host, m_outgoing}) {
            if (host != nullptr) {
                service(host, events);
            }
        }
    }

    core::Result<void> punch(const std::string& address, std::uint16_t port) override {
        if (m_host == nullptr) {
            return core::Error{core::ErrorCode::InvalidArgument, "Only a host punches"};
        }
        ENetAddress to{};
        if (!resolve(address, to)) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("'{}' isn't an address the network knows", address)};
        }
        to.port = port;
        if (!fit_address(m_host_stack, to)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' is an address this host can't reach", address)};
        }
        // One byte, shorter than any ENet header, so the other end's ENet drops it unread.
        if (!send_text(m_host->socket, to, std::string_view("\0", 1))) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Nothing could be sent to {}", address)};
        }
        return {};
    }

    PeerStats stats(PeerId peer) const override {
        const auto found = m_peers.find(peer);
        if (found == m_peers.end()) {
            return {};
        }
        PeerStats stats;
        if (const auto bytes = m_bytes.find(peer); bytes != m_bytes.end()) {
            stats = bytes->second;
        }
        stats.round_trip_ms = static_cast<double>(found->second->roundTripTime);
        stats.packet_loss = static_cast<double>(found->second->packetLoss) /
                            static_cast<double>(ENET_PEER_PACKET_LOSS_SCALE);
        return stats;
    }

    std::uint16_t port() const override {
        return m_host != nullptr ? m_host->address.port : std::uint16_t{0};
    }

    void close() override {
        deliver_last_messages();
        for (const auto& [id, peer] : m_peers) {
            enet_peer_disconnect_now(peer, 0);
        }
        m_peers.clear();
        m_bytes.clear();
        m_given_up.clear();
        for (ENetHost** const host : {&m_host, &m_outgoing}) {
            if (*host != nullptr) {
                enet_host_destroy(*host);
                *host = nullptr;
            }
        }
        for (ENetSocket* const socket : {&m_answers, &m_search}) {
            if (*socket != ENET_SOCKET_NULL) {
                enet_socket_destroy(*socket);
                *socket = ENET_SOCKET_NULL;
            }
        }
        m_found.clear();
    }

private:
    // An end that reads "disconnected" drops the messages it hasn't handed over yet, and one sent
    // right behind them is read with them: a goodbye would always be lost (ADR 0128). So each peer
    // answers what it was sent before it is told, or has had its time to.
    void deliver_last_messages() {
        const auto waits = [this] {
            return std::ranges::any_of(m_peers, [](const auto& entry) {
                ENetPeer* const peer = entry.second;
                return (peer->state == ENET_PEER_STATE_CONNECTED ||
                        peer->state == ENET_PEER_STATE_DISCONNECT_LATER) &&
                       enet_peer_has_outgoing_commands(peer) != 0;
            });
        };
        const auto until = std::chrono::steady_clock::now() + k_last_messages;
        std::vector<Event> unread;
        while (waits() && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            for (ENetHost* const host : {m_host, m_outgoing}) {
                if (host != nullptr) {
                    service(host, unread);
                }
            }
            unread.clear();
        }
    }

    void answer_searches() {
        if (m_answers == ENET_SOCKET_NULL) {
            return;
        }
        ENetAddress from{};
        std::string text;
        const std::string wanted = std::string(k_query) + m_game;
        const std::string answer = std::format("{}{}", k_answer, port());
        while (receive_text(m_answers, from, text)) {
            if (text == wanted) {
                send_text(m_answers, from, answer);
            }
        }
    }

    void read_answers(std::vector<Event>& events) {
        if (m_search == ENET_SOCKET_NULL) {
            return;
        }
        ENetAddress from{};
        std::string text;
        while (receive_text(m_search, from, text)) {
            if (!text.starts_with(k_answer)) {
                continue;
            }
            const std::string_view digits = std::string_view(text).substr(k_answer.size());
            std::uint16_t port = 0;
            const auto [end, error] =
                std::from_chars(digits.data(), digits.data() + digits.size(), port);
            if (error != std::errc{} || end != digits.data() + digits.size() ||
                !m_found.emplace(address_text(from), port).second) {
                continue;
            }
            events.push_back(
                Event{.kind = Event::Kind::Found, .address = address_text(from), .port = port});
        }
    }

    void service(ENetHost* host, std::vector<Event>& events) {
        ENetEvent event{};
        while (enet_host_service(host, &event, 0) > 0) {
            switch (event.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                PeerId id = id_of(event.peer);
                std::uint32_t token = 0;
                if (id == 0) {
                    // One that connected to this host.
                    token = event.data;
                    id = m_next_peer++;
                    event.peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
                    m_peers.emplace(id, event.peer);
                }
                // Where it is, so a host can limit connections from one address (ADR 0130).
                events.push_back(Event{.kind = Event::Kind::Connected,
                                       .peer = id,
                                       .address = address_text(event.peer->address),
                                       .port = event.peer->address.port,
                                       .token = token});
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                const PeerId id = id_of(event.peer);
                const auto* const data = reinterpret_cast<const std::byte*>(event.packet->data);
                const bool reliable = (event.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
                if (id != 0) {
                    m_bytes[id].bytes_received += event.packet->dataLength;
                    events.push_back(Event{.kind = Event::Kind::Received,
                                           .peer = id,
                                           .channel = event.channelID,
                                           .delivery = reliable ? Delivery::Reliable
                                                                : Delivery::Unreliable,
                                           .data = {data, data + event.packet->dataLength}});
                }
                enet_packet_destroy(event.packet);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT:
            case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT: {
                const PeerId id = id_of(event.peer);
                event.peer->data = nullptr;
                if (id != 0) {
                    m_peers.erase(id);
                    m_bytes.erase(id);
                    events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = id});
                }
                break;
            }
            case ENET_EVENT_TYPE_NONE:
                break;
            }
        }
    }

    bool m_started = false;
    ENetHost* m_host = nullptr;
    ENetHost* m_outgoing = nullptr;
    Stack m_host_stack = Stack::IPv4;
    Stack m_outgoing_stack = Stack::IPv4;
    ENetSocket m_answers = ENET_SOCKET_NULL;
    ENetSocket m_search = ENET_SOCKET_NULL;
    std::string m_game;
    std::map<PeerId, ENetPeer*> m_peers;
    // Disconnected before they connected, to tell on the next poll.
    std::vector<PeerId> m_given_up;
    std::map<PeerId, PeerStats> m_bytes;
    // The hosts that answered the latest search, so each is found once.
    std::set<std::pair<std::string, std::uint16_t>> m_found;
    PeerId m_next_peer = 1;
};

core::Result<std::unique_ptr<TransportBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<TransportBackend>{std::make_unique<EnetTransport>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_transport_enet(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<TransportBackend>{.name = "enet", .create = &create});
}

} // namespace dream::modules
