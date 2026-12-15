#include "dream/runtime/network.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <string_view>
#include <tuple>

namespace dream::runtime {

using namespace net_transport;

namespace {

// A resent reliable message gives up after this many tries, as a real one would disconnect.
constexpr int k_most_resends = 10;

} // namespace

SimulatedTransport::SimulatedTransport(std::unique_ptr<TransportBackend> inner,
                                       NetworkConditions conditions, std::uint64_t seed,
                                       Clock clock)
    : m_inner(std::move(inner)), m_conditions(conditions), m_clock(std::move(clock)),
      m_random(seed) {}

SimulatedTransport::~SimulatedTransport() {
    close();
}

double SimulatedTransport::now() const {
    if (m_clock) {
        return m_clock();
    }
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

double SimulatedTransport::one_way() {
    std::uniform_real_distribution<double> spread(-1.0, 1.0);
    const double jitter = m_conditions.jitter_ms > 0.0 ? m_conditions.jitter_ms * spread(m_random)
                                                       : 0.0;
    return std::max(0.0, m_conditions.latency_ms * 0.5 + jitter);
}

bool SimulatedTransport::lost() {
    if (m_conditions.loss <= 0.0) {
        return false;
    }
    std::uniform_real_distribution<double> roll(0.0, 1.0);
    return roll(m_random) < m_conditions.loss;
}

double SimulatedTransport::arrival(bool reliable) {
    double due = now() + one_way();
    if (reliable) {
        // A resend waits for the loss to be noticed: about a round trip.
        const double resend = std::max(m_conditions.latency_ms, 1.0);
        for (int tries = 0; tries < k_most_resends && lost(); ++tries) {
            due += resend;
        }
    }
    return due;
}

bool SimulatedTransport::available() const {
    return m_inner->available();
}

core::Result<void> SimulatedTransport::host(const HostDesc& desc) {
    return m_inner->host(desc);
}

core::Result<PeerId> SimulatedTransport::connect(const ConnectDesc& desc) {
    return m_inner->connect(desc);
}

core::Result<void> SimulatedTransport::search(const SearchDesc& desc) {
    return m_inner->search(desc);
}

core::Result<void> SimulatedTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                            std::span<const std::byte> data) {
    if (!m_peers.contains(peer)) {
        return core::Error{core::ErrorCode::NotFound, std::format("Peer {} isn't connected", peer)};
    }
    const bool reliable = delivery == Delivery::Reliable;
    if (!reliable && lost()) {
        ++m_dropped;
        return {};
    }
    double due = arrival(reliable);
    if (reliable) {
        double& last = m_last_out[{peer, channel}];
        due = std::max(due, last);
        last = due;
    }
    m_outgoing.push_back(Outgoing{.due = due,
                                  .peer = peer,
                                  .channel = channel,
                                  .delivery = delivery,
                                  .data = {data.begin(), data.end()}});
    return {};
}

void SimulatedTransport::release_outgoing(double until, PeerId only) {
    // In the order they are due; equal times keep the order they were sent in.
    std::ranges::stable_sort(m_outgoing, {}, &Outgoing::due);
    std::vector<Outgoing> waiting;
    for (Outgoing& message : m_outgoing) {
        if (message.due > until && (only == 0 || message.peer != only)) {
            waiting.push_back(std::move(message));
            continue;
        }
        if (const core::Result<void> sent =
                m_inner->send(message.peer, message.channel, message.delivery, message.data);
            !sent.has_value()) {
            DREAM_LOG_WARNING("A simulated message wasn't sent: {}", sent.error().message);
        }
    }
    m_outgoing = std::move(waiting);
}

void SimulatedTransport::disconnect(PeerId peer) {
    // What was sent before goes first, as the transport's own disconnect promises.
    release_outgoing(now(), peer);
    m_inner->disconnect(peer);
}

void SimulatedTransport::poll(std::vector<Event>& events) {
    const double time = now();
    release_outgoing(time);

    std::vector<Event> heard;
    m_inner->poll(heard);
    for (Event& event : heard) {
        const PeerId peer = event.peer;
        double due = time;
        switch (event.kind) {
        case Event::Kind::Found:
            events.push_back(std::move(event));
            continue;
        case Event::Kind::Connected:
            m_peers.insert(peer);
            due = time + one_way();
            m_connected_due[peer] = due;
            break;
        case Event::Kind::Received: {
            const bool reliable = event.delivery == Delivery::Reliable;
            if (!reliable && lost()) {
                ++m_dropped;
                continue;
            }
            due = arrival(reliable);
            if (reliable) {
                double& last = m_last_in[{peer, event.channel}];
                due = std::max(due, last);
                last = due;
            }
            break;
        }
        case Event::Kind::Disconnected:
            m_peers.erase(peer);
            due = time + one_way();
            break;
        }
        if (const auto connected = m_connected_due.find(peer); connected != m_connected_due.end()) {
            due = std::max(due, connected->second);
        }
        double& latest = m_latest_in[peer];
        if (event.kind == Event::Kind::Disconnected) {
            due = std::max(due, latest);
        }
        latest = std::max(latest, due);
        m_incoming.push_back(Incoming{.due = due, .order = m_order++, .event = std::move(event)});
    }

    std::ranges::sort(m_incoming, [](const Incoming& a, const Incoming& b) {
        return a.due != b.due ? a.due < b.due : a.order < b.order;
    });
    std::vector<Incoming> waiting;
    for (Incoming& incoming : m_incoming) {
        if (incoming.due > time) {
            waiting.push_back(std::move(incoming));
            continue;
        }
        if (incoming.event.kind == Event::Kind::Disconnected) {
            const PeerId peer = incoming.event.peer;
            m_connected_due.erase(peer);
            m_latest_in.erase(peer);
            std::erase_if(m_last_in, [peer](const auto& entry) { return entry.first.first == peer; });
            std::erase_if(m_last_out,
                          [peer](const auto& entry) { return entry.first.first == peer; });
        }
        events.push_back(std::move(incoming.event));
    }
    m_incoming = std::move(waiting);
}

PeerStats SimulatedTransport::stats(PeerId peer) const {
    PeerStats stats = m_inner->stats(peer);
    if (m_peers.contains(peer)) {
        stats.round_trip_ms += m_conditions.latency_ms;
        stats.packet_loss = std::max(stats.packet_loss, m_conditions.loss);
    }
    return stats;
}

std::uint16_t SimulatedTransport::port() const {
    return m_inner->port();
}

void SimulatedTransport::close() {
    m_outgoing.clear();
    m_incoming.clear();
    m_last_out.clear();
    m_last_in.clear();
    m_connected_due.clear();
    m_latest_in.clear();
    m_peers.clear();
    m_inner->close();
}

Network::~Network() {
    close();
}

core::Result<NetworkConditions> Network::read_conditions(const core::Config& config) {
    NetworkConditions conditions;
    for (const auto& [key, field, most] :
         {std::tuple{std::string_view("network.simulate.latency_ms"), &conditions.latency_ms,
                     10000.0},
          std::tuple{std::string_view("network.simulate.jitter_ms"), &conditions.jitter_ms,
                     10000.0},
          std::tuple{std::string_view("network.simulate.loss"), &conditions.loss, 0.99}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || *value < 0.0 || *value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from 0 to {}", key, most)};
        }
        *field = *value;
    }
    return conditions;
}

core::Result<void> Network::initialize(App& app) {
    if (!app.has_module<TransportBackend>()) {
        DREAM_LOG_INFO("The project lists no net_transport module, so it has no network");
        return {};
    }
    core::Result<std::unique_ptr<TransportBackend>> backend = app.create_module<TransportBackend>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app.config(), std::move(backend).value());
}

core::Result<void> Network::initialize(const core::Config& config,
                                       std::unique_ptr<TransportBackend> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "The network needs a backend"};
    }
    const core::Result<NetworkConditions> conditions = read_conditions(config);
    if (!conditions.has_value()) {
        return conditions.error();
    }
    close();
    m_backend = std::move(backend);
    if (conditions.value().any()) {
        const NetworkConditions& simulated = conditions.value();
        DREAM_LOG_INFO("Simulating a network with {} ms more latency, {} ms of jitter and {:.0f}% "
                       "loss",
                       simulated.latency_ms, simulated.jitter_ms, simulated.loss * 100.0);
        const auto seed = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        m_backend = std::make_unique<SimulatedTransport>(std::move(m_backend), simulated, seed);
    }
    return {};
}

core::Result<void> Network::ready() const {
    if (m_backend == nullptr) {
        return core::Error{core::ErrorCode::NotFound, "This project has no network module"};
    }
    return {};
}

core::Result<void> Network::host(const HostDesc& desc) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable;
    }
    if (core::Result<void> hosting = m_backend->host(desc); !hosting.has_value()) {
        return hosting;
    }
    DREAM_LOG_INFO("Hosting on port {}", m_backend->port());
    return {};
}

core::Result<PeerId> Network::connect(const ConnectDesc& desc) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable.error();
    }
    DREAM_LOG_INFO("Connecting to {} on port {}", desc.address, desc.port);
    return m_backend->connect(desc);
}

core::Result<void> Network::search(const SearchDesc& desc) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable;
    }
    return m_backend->search(desc);
}

core::Result<void> Network::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                 std::span<const std::byte> data) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable;
    }
    return m_backend->send(peer, channel, delivery, data);
}

void Network::send_to_all(std::uint8_t channel, Delivery delivery,
                          std::span<const std::byte> data) {
    for (const PeerId peer : m_peers) {
        if (const core::Result<void> sent = send(peer, channel, delivery, data);
            !sent.has_value()) {
            DREAM_LOG_WARNING("A message to peer {} wasn't sent: {}", peer, sent.error().message);
        }
    }
}

void Network::disconnect(PeerId peer) {
    if (m_backend != nullptr) {
        m_backend->disconnect(peer);
    }
}

void Network::close() {
    if (m_backend != nullptr) {
        m_backend->close();
    }
    m_events.clear();
    m_peers.clear();
}

void Network::update() {
    m_events.clear();
    if (m_backend == nullptr) {
        return;
    }
    m_backend->poll(m_events);
    for (const Event& event : m_events) {
        if (event.kind == Event::Kind::Connected) {
            DREAM_LOG_INFO("Peer {} connected", event.peer);
            m_peers.push_back(event.peer);
        } else if (event.kind == Event::Kind::Disconnected) {
            DREAM_LOG_INFO("Peer {} disconnected", event.peer);
            std::erase(m_peers, event.peer);
        }
    }
}

PeerStats Network::stats(PeerId peer) const {
    return m_backend != nullptr ? m_backend->stats(peer) : PeerStats{};
}

std::uint16_t Network::port() const {
    return m_backend != nullptr ? m_backend->port() : 0;
}

} // namespace dream::runtime
