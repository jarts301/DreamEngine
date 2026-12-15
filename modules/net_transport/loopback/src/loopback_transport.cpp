// Every transport in the same program, connected through memory by port (ADR 0114). What one sends
// is in the other's next poll, in order, and nothing is lost: [network.simulate] makes it worse.

#include "dream/core/module_registry.h"
#include "dream/net_transport/net_transport.h"

#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace dream::modules {
namespace {

using namespace net_transport;

class LoopbackTransport;

// The transports of the program. One lock keeps them all, since each writes to the others.
struct Hub {
    std::mutex mutex;
    std::map<std::uint16_t, LoopbackTransport*> hosts;
    std::uint16_t next_port = 49152;
};

Hub& hub() {
    static Hub instance;
    return instance;
}

class LoopbackTransport final : public TransportBackend {
public:
    ~LoopbackTransport() override {
        close();
    }

    bool available() const override {
        return true;
    }

    core::Result<void> host(const HostDesc& desc) override {
        if (desc.channels == 0 || desc.channels > 16) {
            return core::Error{core::ErrorCode::InvalidArgument, "A host needs 1 to 16 channels"};
        }
        const std::scoped_lock lock(hub().mutex);
        if (m_port != 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "This transport already hosts"};
        }
        std::uint16_t port = desc.port;
        while (port == 0 && hub().hosts.contains(hub().next_port)) {
            ++hub().next_port;
        }
        if (port == 0) {
            port = hub().next_port++;
        }
        if (hub().hosts.contains(port)) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Port {} is in use in this program", port)};
        }
        hub().hosts.emplace(port, this);
        m_port = port;
        m_game = desc.game;
        m_max_peers = desc.max_peers;
        m_channels = desc.channels;
        return {};
    }

    core::Result<PeerId> connect(const ConnectDesc& desc) override {
        if (desc.channels == 0 || desc.channels > 16) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "A connection needs 1 to 16 channels"};
        }
        const std::scoped_lock lock(hub().mutex);
        const PeerId id = m_next_peer++;
        const auto found = hub().hosts.find(desc.port);
        LoopbackTransport* const host = found == hub().hosts.end() ? nullptr : found->second;
        if (host == nullptr || host == this || host->m_peers.size() >= host->m_max_peers ||
            desc.channels > host->m_channels) {
            m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = id});
            return id;
        }
        const PeerId host_id = host->m_next_peer++;
        m_peers.emplace(id, Peer{.other = host, .other_id = host_id, .channels = desc.channels});
        host->m_peers.emplace(host_id, Peer{.other = this, .other_id = id, .channels = desc.channels});
        m_inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = id});
        host->m_inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = host_id});
        return id;
    }

    core::Result<void> search(const SearchDesc& desc) override {
        const std::scoped_lock lock(hub().mutex);
        const auto found = hub().hosts.find(desc.port);
        if (found != hub().hosts.end() && found->second != this && found->second->m_game == desc.game) {
            m_inbox.push_back(
                Event{.kind = Event::Kind::Found, .address = "127.0.0.1", .port = desc.port});
        }
        return {};
    }

    core::Result<void> send(PeerId peer, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override {
        const std::scoped_lock lock(hub().mutex);
        const auto found = m_peers.find(peer);
        if (found == m_peers.end()) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("Peer {} isn't connected", peer)};
        }
        Peer& to = found->second;
        if (channel >= to.channels) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Peer {} has no channel {}", peer, channel)};
        }
        to.stats.bytes_sent += data.size();
        to.other->m_peers.at(to.other_id).stats.bytes_received += data.size();
        to.other->m_inbox.push_back(Event{.kind = Event::Kind::Received,
                                          .peer = to.other_id,
                                          .channel = channel,
                                          .delivery = delivery,
                                          .data = {data.begin(), data.end()}});
        return {};
    }

    void disconnect(PeerId peer) override {
        const std::scoped_lock lock(hub().mutex);
        const auto found = m_peers.find(peer);
        if (found == m_peers.end()) {
            return;
        }
        const Peer to = found->second;
        m_peers.erase(found);
        to.other->m_peers.erase(to.other_id);
        m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
        to.other->m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = to.other_id});
    }

    void poll(std::vector<Event>& events) override {
        const std::scoped_lock lock(hub().mutex);
        for (Event& event : m_inbox) {
            events.push_back(std::move(event));
        }
        m_inbox.clear();
    }

    PeerStats stats(PeerId peer) const override {
        const std::scoped_lock lock(hub().mutex);
        const auto found = m_peers.find(peer);
        return found == m_peers.end() ? PeerStats{} : found->second.stats;
    }

    std::uint16_t port() const override {
        const std::scoped_lock lock(hub().mutex);
        return m_port;
    }

    void close() override {
        const std::scoped_lock lock(hub().mutex);
        for (const auto& [id, to] : m_peers) {
            to.other->m_peers.erase(to.other_id);
            to.other->m_inbox.push_back(
                Event{.kind = Event::Kind::Disconnected, .peer = to.other_id});
        }
        m_peers.clear();
        m_inbox.clear();
        if (m_port != 0) {
            hub().hosts.erase(m_port);
            m_port = 0;
        }
    }

private:
    struct Peer {
        LoopbackTransport* other = nullptr;
        PeerId other_id = 0;
        std::uint8_t channels = 0;
        PeerStats stats;
    };

    std::map<PeerId, Peer> m_peers;
    std::vector<Event> m_inbox;
    std::string m_game;
    PeerId m_next_peer = 1;
    std::uint32_t m_max_peers = 0;
    std::uint16_t m_port = 0;
    std::uint8_t m_channels = 0;
};

core::Result<std::unique_ptr<TransportBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<TransportBackend>{std::make_unique<LoopbackTransport>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_transport_loopback(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<TransportBackend>{.name = "loopback", .create = &create});
}

} // namespace dream::modules
