// UDP through ENet 1.3 (ADR 0114): connections, and reliable and unreliable channels. A host also
// answers searches on the port after its own: a searcher broadcasts "DREAMNET1?<game>" there, and
// to this device, and each host of that game answers "DREAMNET1!<port>" to the searcher alone.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <enet/enet.h>

#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/net_transport/net_transport.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace dream::modules {
namespace {

using namespace net_transport;

constexpr std::string_view k_query = "DREAMNET1?";
constexpr std::string_view k_answer = "DREAMNET1!";
// Peers a transport that only connects can have at once.
constexpr std::size_t k_most_outgoing = 8;
constexpr std::size_t k_most_channels = 16;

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

std::string address_text(const ENetAddress& address) {
    std::array<char, 64> text{};
    if (enet_address_get_host_ip(&address, text.data(), text.size()) != 0) {
        return {};
    }
    return text.data();
}

ENetSocket open_datagram_socket(enet_uint32 host, enet_uint16 port, bool broadcast) {
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (socket == ENET_SOCKET_NULL) {
        return ENET_SOCKET_NULL;
    }
    ENetAddress address{};
    address.host = host;
    address.port = port;
    if (enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1) != 0 ||
        (broadcast && enet_socket_set_option(socket, ENET_SOCKOPT_BROADCAST, 1) != 0) ||
        enet_socket_bind(socket, &address) != 0) {
        enet_socket_destroy(socket);
        return ENET_SOCKET_NULL;
    }
    return socket;
}

void send_text(ENetSocket socket, const ENetAddress& to, std::string_view text) {
    ENetBuffer buffer{};
    buffer.data = const_cast<char*>(text.data());
    buffer.dataLength = text.size();
    enet_socket_send(socket, &to, &buffer, 1);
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
        address.host = ENET_HOST_ANY;
        if (!desc.address.empty() && enet_address_set_host_ip(&address, desc.address.c_str()) != 0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' isn't an address to host on", desc.address)};
        }
        address.port = desc.port;
        m_host = enet_host_create(&address, desc.max_peers, desc.channels, 0, 0);
        if (m_host == nullptr) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Port {} couldn't be opened; it may be in use",
                                           desc.port)};
        }
        m_game = desc.game;
        // Searches are answered on the next port, on the same addresses.
        m_answers = open_datagram_socket(address.host,
                                         static_cast<enet_uint16>(m_host->address.port + 1), false);
        if (m_answers == ENET_SOCKET_NULL) {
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
        if (enet_address_set_host(&address, desc.address.c_str()) != 0) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("'{}' isn't an address the network knows", desc.address)};
        }
        address.port = desc.port;
        ENetHost* from = m_host;
        if (from == nullptr) {
            if (m_outgoing == nullptr) {
                m_outgoing = enet_host_create(nullptr, k_most_outgoing, k_most_channels, 0, 0);
            }
            if (m_outgoing == nullptr) {
                return core::Error{core::ErrorCode::IoError, "No port could be opened to connect"};
            }
            from = m_outgoing;
        }
        ENetPeer* const peer = enet_host_connect(from, &address, desc.channels, 0);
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
            m_search = open_datagram_socket(ENET_HOST_ANY, 0, true);
            if (m_search == ENET_SOCKET_NULL) {
                return core::Error{core::ErrorCode::IoError, "No port could be opened to search"};
            }
        }
        m_found.clear();
        const std::string query = std::string(k_query) + desc.game;
        ENetAddress to{};
        to.port = static_cast<enet_uint16>(desc.port + 1);
        to.host = ENET_HOST_BROADCAST;
        send_text(m_search, to, query);
        // Broadcasts don't reach a host on this device's own address, so it is asked too.
        enet_address_set_host_ip(&to, "127.0.0.1");
        send_text(m_search, to, query);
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
        ENetPacket* const packet =
            enet_packet_create(data.data(), data.size(),
                               delivery == Delivery::Reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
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
            enet_peer_disconnect_later(found->second, 0);
        }
    }

    void poll(std::vector<Event>& events) override {
        answer_searches();
        read_answers(events);
        for (ENetHost* const host : {m_host, m_outgoing}) {
            if (host != nullptr) {
                service(host, events);
            }
        }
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
        // Each peer is told at once; none waits for an answer.
        for (const auto& [id, peer] : m_peers) {
            enet_peer_disconnect_now(peer, 0);
        }
        m_peers.clear();
        m_bytes.clear();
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
                !m_found.emplace(from.host, port).second) {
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
                if (id == 0) {
                    // One that connected to this host.
                    id = m_next_peer++;
                    event.peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
                    m_peers.emplace(id, event.peer);
                }
                events.push_back(Event{.kind = Event::Kind::Connected, .peer = id});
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
            case ENET_EVENT_TYPE_DISCONNECT: {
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
    ENetSocket m_answers = ENET_SOCKET_NULL;
    ENetSocket m_search = ENET_SOCKET_NULL;
    std::string m_game;
    std::map<PeerId, ENetPeer*> m_peers;
    std::map<PeerId, PeerStats> m_bytes;
    // The hosts that answered the latest search, so each is found once.
    std::set<std::pair<enet_uint32, std::uint16_t>> m_found;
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
