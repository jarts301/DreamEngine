#include "dream/runtime/connection_gate.h"

#include "dream/core/log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace dream::runtime {

using net_transport::ConnectDesc;
using net_transport::Delivery;
using net_transport::Event;
using net_transport::HostDesc;
using net_transport::PeerId;
using net_transport::PeerStats;
using net_transport::SearchDesc;

namespace {

// How long a dropped peer's events are swallowed at most, should the transport never report it
// gone; and how often buckets that filled up again are forgotten.
constexpr double k_forget_seconds = 60.0;

// What a peer's address counts as: an IPv4 address itself, and an IPv6 address's first 64 bits,
// the network a home or a phone is given, whose other addresses a player can take at will.
std::string address_key(const std::string& address) {
    if (address.find(':') == std::string::npos) {
        return address;
    }
    // The groups before "::" and after it, with the zeros it stands for between.
    const auto split = [](std::string_view part) {
        std::vector<std::string> groups;
        std::size_t start = 0;
        while (start < part.size()) {
            const std::size_t end = std::min(part.find(':', start), part.size());
            groups.emplace_back(part.substr(start, end - start));
            start = end + 1;
        }
        return groups;
    };
    const std::string_view text(address);
    const std::size_t gap = text.find("::");
    const std::vector<std::string> head = split(text.substr(0, gap));
    const std::vector<std::string> tail =
        gap == std::string_view::npos ? std::vector<std::string>{} : split(text.substr(gap + 2));
    std::string key;
    for (std::size_t i = 0; i < 4; ++i) {
        std::string group = "0";
        const std::size_t zeros = 8 - std::min<std::size_t>(8, head.size() + tail.size());
        if (i < head.size()) {
            group = head[i];
        } else if (i >= head.size() + zeros && i - head.size() - zeros < tail.size()) {
            group = tail[i - head.size() - zeros];
        }
        std::ranges::transform(group, group.begin(), [](char c) {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        });
        const std::size_t first = group.find_first_not_of('0');
        key += first == std::string::npos ? "0" : group.substr(first);
        key += ':';
    }
    return key + ":/64";
}

} // namespace

core::Result<ConnectionLimits> ConnectionLimits::read(const core::Config& config) {
    ConnectionLimits limits;
    double handshakes = static_cast<double>(limits.handshakes);
    for (const auto& [key, field, most] :
         {std::tuple{std::string_view("network.connections.attempts_per_minute"),
                     &limits.attempts_per_minute, 1'000'000.0},
          std::tuple{std::string_view("network.connections.handshakes"), &handshakes, 100'000.0},
          std::tuple{std::string_view("network.connections.handshake_seconds"),
                     &limits.handshake_seconds, 3600.0}}) {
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
    limits.handshakes = static_cast<std::uint32_t>(handshakes);
    return limits;
}

ConnectionGate::ConnectionGate(std::unique_ptr<net_transport::TransportBackend> inner,
                               ConnectionLimits limits, Clock clock)
    : m_inner(std::move(inner)), m_limits(limits), m_clock(std::move(clock)) {}

ConnectionGate::~ConnectionGate() = default;

bool ConnectionGate::available() const {
    return m_inner->available();
}

core::Result<void> ConnectionGate::host(const HostDesc& desc) {
    return m_inner->host(desc);
}

core::Result<PeerId> ConnectionGate::connect(const ConnectDesc& desc) {
    core::Result<PeerId> peer = m_inner->connect(desc);
    if (peer.has_value()) {
        m_own.insert(peer.value());
    }
    return peer;
}

core::Result<void> ConnectionGate::search(const SearchDesc& desc) {
    return m_inner->search(desc);
}

core::Result<void> ConnectionGate::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                        std::span<const std::byte> data) {
    if (m_dropped.contains(peer)) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("Peer {} was disconnected", peer)};
    }
    return m_inner->send(peer, channel, delivery, data);
}

void ConnectionGate::disconnect(PeerId peer) {
    m_handshaking.erase(peer);
    m_inner->disconnect(peer);
}

void ConnectionGate::admit(PeerId peer) {
    m_handshaking.erase(peer);
}

double ConnectionGate::now() const {
    if (m_clock) {
        return m_clock();
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool ConnectionGate::attempt(const std::string& address, double time) {
    // A transport that doesn't say where a peer is, such as one within the program, isn't limited
    // by address.
    if (m_limits.attempts_per_minute <= 0.0 || address.empty()) {
        return true;
    }
    auto [found, added] = m_buckets.try_emplace(address_key(address));
    Bucket& bucket = found->second;
    if (added) {
        bucket.attempts = m_limits.attempts_per_minute;
    } else if (time > bucket.updated) {
        bucket.attempts = std::min(m_limits.attempts_per_minute,
                                   bucket.attempts + (time - bucket.updated) *
                                                         m_limits.attempts_per_minute / 60.0);
    }
    bucket.updated = time;
    if (bucket.attempts < 1.0) {
        return false;
    }
    bucket.attempts -= 1.0;
    return true;
}

void ConnectionGate::forget_full_buckets(double time) {
    if (time - m_buckets_checked < k_forget_seconds) {
        return;
    }
    m_buckets_checked = time;
    std::erase_if(m_buckets, [&](const auto& entry) {
        const Bucket& bucket = entry.second;
        return bucket.attempts + (time - bucket.updated) * m_limits.attempts_per_minute / 60.0 >=
               m_limits.attempts_per_minute;
    });
    std::erase_if(m_dropped,
                  [&](const auto& entry) { return time - entry.second > k_forget_seconds; });
}

void ConnectionGate::drop(PeerId peer, double time) {
    m_handshaking.erase(peer);
    m_dropped[peer] = time;
    m_inner->disconnect(peer);
}

void ConnectionGate::poll(std::vector<Event>& events) {
    const double time = now();
    m_raw.clear();
    m_inner->poll(m_raw);
    for (Event& event : m_raw) {
        if (event.kind == Event::Kind::Found) {
            events.push_back(std::move(event));
            continue;
        }
        if (const auto dropped = m_dropped.find(event.peer); dropped != m_dropped.end()) {
            if (event.kind == Event::Kind::Disconnected) {
                m_dropped.erase(dropped);
            }
            continue;
        }
        if (event.kind == Event::Kind::Disconnected) {
            m_handshaking.erase(event.peer);
            m_own.erase(event.peer);
        } else if (event.kind == Event::Kind::Connected && !m_own.contains(event.peer)) {
            if (!attempt(event.address, time)) {
                ++m_turned_away;
                DREAM_LOG_WARNING("Turned away a connection from {}: too many from that address",
                                  event.address);
                drop(event.peer, time);
                continue;
            }
            if (m_limits.handshakes > 0 && m_handshaking.size() >= m_limits.handshakes) {
                ++m_turned_away;
                DREAM_LOG_WARNING("Turned away a connection from {}: {} are connecting already",
                                  event.address, m_handshaking.size());
                drop(event.peer, time);
                continue;
            }
            m_handshaking[event.peer] = time;
        }
        events.push_back(std::move(event));
    }
    if (m_limits.handshake_seconds > 0.0) {
        std::vector<PeerId> late;
        for (const auto& [peer, since] : m_handshaking) {
            if (time - since > m_limits.handshake_seconds) {
                late.push_back(peer);
            }
        }
        for (const PeerId peer : late) {
            ++m_timed_out;
            DREAM_LOG_WARNING("Dropped peer {}: it didn't finish connecting in {} seconds", peer,
                              m_limits.handshake_seconds);
            drop(peer, time);
            events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
        }
    }
    forget_full_buckets(time);
}

PeerStats ConnectionGate::stats(PeerId peer) const {
    return m_inner->stats(peer);
}

std::uint16_t ConnectionGate::port() const {
    return m_inner->port();
}

core::Result<void> ConnectionGate::punch(const std::string& address, std::uint16_t port) {
    return m_inner->punch(address, port);
}

void ConnectionGate::close() {
    m_inner->close();
    m_own.clear();
    m_handshaking.clear();
    m_dropped.clear();
    m_buckets.clear();
}

} // namespace dream::runtime
