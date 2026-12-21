#include "dream/core/config.h"
#include "dream/runtime/network.h"
#include "dream/runtime/relay.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Direct connections through the relay (ADR 0134), over an internet in memory whose players sit
// behind routers that translate addresses as real ones do.

using namespace dream;
using namespace dream::net_transport;
using runtime::relay::Message;

namespace {

// How a router in front of a player translates its socket's address.
enum class Nat : std::uint8_t {
    // None: on the internet itself, as a relay.
    None,
    // One public port for the socket, whoever it sends to; a packet gets in from an address the
    // socket sent to before. Most home routers and many phone networks.
    Cone,
    // A new public port for each address and port the socket sends to, letting in only that one.
    // Some phone networks and offices: no hole a stranger can use.
    Symmetric,
};

struct Internet;

// One socket of one player, as ENet's: it connects from it, and once hosting takes connections on
// it, so the router's port the relay sees is the one guests connect to.
class NatTransport final : public TransportBackend {
public:
    NatTransport(Internet& internet, std::string ip, Nat nat)
        : m_internet(internet), m_ip(std::move(ip)), m_nat(nat) {}
    ~NatTransport() override;

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& desc) override;
    core::Result<PeerId> connect(const ConnectDesc& desc) override {
        const PeerId mine = m_next++;
        m_attempts[mine] = Attempt{desc.address, desc.port, desc.channels, desc.token};
        return mine;
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId peer, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override;
    void disconnect(PeerId peer) override;
    void poll(std::vector<Event>& events) override;
    PeerStats stats(PeerId /*peer*/) const override {
        return PeerStats{.round_trip_ms = 1.0};
    }
    std::uint16_t port() const override {
        return m_hosting ? std::uint16_t{5000} : std::uint16_t{0};
    }
    core::Result<void> punch(const std::string& address, std::uint16_t port) override {
        if (!m_hosting) {
            return core::Error{core::ErrorCode::InvalidArgument, "Only a host punches"};
        }
        ++punches;
        (void)outbound(address, port);
        return {};
    }
    void close() override;
    // Loses every connection at once, as a phone leaving the network, hearing of it.
    void cut() {
        while (!m_links.empty()) {
            disconnect(m_links.begin()->first);
        }
    }

    // The router: the public port a packet to `ip` and `port` leaves from, and whether one from
    // `from` gets in at `port`.
    std::uint16_t outbound(const std::string& ip, std::uint16_t port);
    [[nodiscard]] bool inbound(std::uint16_t port, const std::string& from) const;

    int punches = 0;
    // Connections that got in, by their token.
    std::vector<std::uint32_t> tokens;

private:
    struct Attempt {
        std::string ip;
        std::uint16_t port = 0;
        std::uint8_t channels = 0;
        std::uint32_t token = 0;
    };
    struct Link {
        NatTransport* other = nullptr;
        PeerId other_peer = 0;
        std::uint8_t channels = 0;
    };
    struct Mapping {
        std::uint16_t port = 0;
        std::set<std::string> allowed;
    };

    Internet& m_internet;
    std::string m_ip;
    Nat m_nat;
    bool m_hosting = false;
    std::uint16_t m_fixed_port = 0;
    PeerId m_next = 1;
    std::map<PeerId, Attempt> m_attempts;
    std::map<PeerId, Link> m_links;
    // By where it sends: one for a cone, "<ip>:<port>" for each with a symmetric router.
    std::map<std::string, Mapping> m_mappings;
    std::vector<Event> m_inbox;
};

struct Internet {
    std::map<std::pair<std::string, std::uint16_t>, NatTransport*> endpoints;
    std::uint16_t next_port = 40000;
};

NatTransport::~NatTransport() {
    close();
}

core::Result<void> NatTransport::host(const HostDesc& desc) {
    if (m_hosting) {
        return core::Error{core::ErrorCode::InvalidArgument, "This transport already hosts"};
    }
    m_hosting = true;
    if (m_nat == Nat::None) {
        m_fixed_port = desc.port;
        m_internet.endpoints[{m_ip, desc.port}] = this;
    }
    return {};
}

std::uint16_t NatTransport::outbound(const std::string& ip, std::uint16_t port) {
    if (m_nat == Nat::None) {
        if (m_fixed_port == 0) {
            m_fixed_port = m_internet.next_port++;
            m_internet.endpoints[{m_ip, m_fixed_port}] = this;
        }
        return m_fixed_port;
    }
    const std::string key = m_nat == Nat::Symmetric ? std::format("{}:{}", ip, port) : "";
    auto [mapping, added] = m_mappings.try_emplace(key);
    if (added) {
        mapping->second.port = m_internet.next_port++;
        m_internet.endpoints[{m_ip, mapping->second.port}] = this;
    }
    mapping->second.allowed.insert(ip);
    return mapping->second.port;
}

bool NatTransport::inbound(std::uint16_t port, const std::string& from) const {
    if (m_nat == Nat::None) {
        return port == m_fixed_port;
    }
    for (const auto& [where, mapping] : m_mappings) {
        if (mapping.port == port) {
            return mapping.allowed.contains(from);
        }
    }
    return false;
}

core::Result<void> NatTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                      std::span<const std::byte> data) {
    const auto link = m_links.find(peer);
    if (link == m_links.end() || channel >= link->second.channels) {
        return core::Error{core::ErrorCode::NotFound, "no such peer or channel"};
    }
    link->second.other->m_inbox.push_back(Event{.kind = Event::Kind::Received,
                                                .peer = link->second.other_peer,
                                                .channel = channel,
                                                .delivery = delivery,
                                                .data = {data.begin(), data.end()}});
    return {};
}

void NatTransport::disconnect(PeerId peer) {
    // One still connecting is forgotten, as ENet resets it, with no event.
    m_attempts.erase(peer);
    const auto link = m_links.find(peer);
    if (link == m_links.end()) {
        return;
    }
    const Link gone = link->second;
    m_links.erase(link);
    gone.other->m_links.erase(gone.other_peer);
    gone.other->m_inbox.push_back(
        Event{.kind = Event::Kind::Disconnected, .peer = gone.other_peer});
    m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
}

void NatTransport::poll(std::vector<Event>& events) {
    // Each attempt sends again, as ENet does until it's answered or reset.
    for (auto attempt = m_attempts.begin(); attempt != m_attempts.end();) {
        const Attempt& to = attempt->second;
        const std::uint16_t from_port = outbound(to.ip, to.port);
        const auto target = m_internet.endpoints.find({to.ip, to.port});
        if (target == m_internet.endpoints.end() || !target->second->m_hosting ||
            !target->second->inbound(to.port, m_ip)) {
            ++attempt;
            continue;
        }
        NatTransport& other = *target->second;
        const PeerId theirs = other.m_next++;
        m_links[attempt->first] = Link{&other, theirs, to.channels};
        other.m_links[theirs] = Link{this, attempt->first, to.channels};
        other.tokens.push_back(to.token);
        m_inbox.push_back(Event{.kind = Event::Kind::Connected,
                                .peer = attempt->first,
                                .address = to.ip,
                                .port = to.port});
        other.m_inbox.push_back(Event{.kind = Event::Kind::Connected,
                                      .peer = theirs,
                                      .address = m_ip,
                                      .port = from_port,
                                      .token = to.token});
        attempt = m_attempts.erase(attempt);
    }
    events.insert(events.end(), m_inbox.begin(), m_inbox.end());
    m_inbox.clear();
}

void NatTransport::close() {
    while (!m_links.empty()) {
        disconnect(m_links.begin()->first);
    }
    m_attempts.clear();
    m_inbox.clear();
    for (auto endpoint = m_internet.endpoints.begin(); endpoint != m_internet.endpoints.end();) {
        endpoint = endpoint->second == this ? m_internet.endpoints.erase(endpoint) : ++endpoint;
    }
    m_mappings.clear();
    m_hosting = false;
    m_fixed_port = 0;
}

const std::string k_relay_ip = "203.0.113.1";
constexpr std::uint16_t k_relay_port = 27100;

core::Config config(std::string_view text) {
    return core::Config::parse(text).value();
}

struct Relay {
    runtime::Network network;
    std::unique_ptr<runtime::RelayServer> server;

    explicit Relay(Internet& internet) {
        REQUIRE(network
                    .initialize(config("[network.limits]\nmessages_per_second = 0\n"
                                       "bytes_per_second = 0\n"
                                       "[network.reconnect]\nenabled = false\n"),
                                std::make_unique<NatTransport>(internet, k_relay_ip, Nat::None))
                    .has_value());
        REQUIRE(network.host({.port = k_relay_port, .max_peers = 64, .channels = 16}).has_value());
        server = std::make_unique<runtime::RelayServer>(network, runtime::RelayServerSettings{});
    }

    void update() {
        network.update();
        server->update();
    }
};

struct Player {
    runtime::Network network;
    NatTransport* transport = nullptr;
    std::vector<Event> heard;

    Player(Internet& internet, std::string ip, Nat nat, std::string_view more = "",
           double punch_seconds = 0.3) {
        auto owned = std::make_unique<NatTransport>(internet, std::move(ip), nat);
        transport = owned.get();
        REQUIRE(network
                    .initialize(config(std::format("[network.relay]\naddress = \"{}\"\nport = {}\n"
                                                   "punch_seconds = {}\n{}\n"
                                                   "[network.reconnect]\nenabled = false\n",
                                                   k_relay_ip, k_relay_port, punch_seconds, more)),
                                std::move(owned))
                    .has_value());
    }

    void update() {
        network.update();
        heard.insert(heard.end(), network.events().begin(), network.events().end());
    }

    [[nodiscard]] const Event* connected() const {
        for (const Event& event : heard) {
            if (event.kind == Event::Kind::Connected) {
                return &event;
            }
        }
        return nullptr;
    }

    [[nodiscard]] int count(Event::Kind kind) const {
        int found = 0;
        for (const Event& event : heard) {
            found += event.kind == kind ? 1 : 0;
        }
        return found;
    }

    [[nodiscard]] std::vector<std::string> received() const {
        std::vector<std::string> texts;
        for (const Event& event : heard) {
            if (event.kind == Event::Kind::Received) {
                texts.emplace_back(reinterpret_cast<const char*>(event.data.data()),
                                   event.data.size());
            }
        }
        return texts;
    }
};

// Runs everyone until `done`, for up to `seconds`.
bool run(Relay& relay, const std::vector<Player*>& players, const std::function<bool()>& done,
         double seconds = 2.0) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until) {
        for (Player* player : players) {
            player->update();
        }
        relay.update();
        if (done()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

std::vector<std::byte> bytes(std::string_view text) {
    const auto* data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

// A host with a room, and a guest that asked to join it.
struct Game {
    PeerId to_host = 0;

    Game(Relay& relay, Player& host, Player& guest) {
        REQUIRE(
            host.network.host({.address = "relay", .max_peers = 4, .channels = 2, .game = "duo"})
                .has_value());
        REQUIRE(run(relay, {&host}, [&] { return !host.network.relay_room().empty(); }));
        const core::Result<PeerId> joined =
            guest.network.connect({.address = "relay:" + host.network.relay_room(), .channels = 2});
        REQUIRE(joined.has_value());
        to_host = joined.value();
    }
};

bool connected_both(Player& host, Player& guest) {
    return host.count(Event::Kind::Connected) == 1 && guest.count(Event::Kind::Connected) == 1;
}

} // namespace

TEST_CASE("Behind routers that keep a port per socket, players connect directly") {
    Internet internet;
    Relay relay(internet);
    Player host(internet, "198.51.100.10", Nat::Cone);
    Player guest(internet, "192.0.2.20", Nat::Cone);
    const Game game(relay, host, guest);
    REQUIRE(run(relay, {&host, &guest}, [&] { return connected_both(host, guest); }));

    // The same peer the game was given, now direct.
    CHECK(guest.connected()->peer == game.to_host);
    CHECK(guest.network.relayed(game.to_host));
    CHECK(guest.network.direct(game.to_host));
    REQUIRE(host.network.peers().size() == 1);
    const PeerId to_guest = host.network.peers()[0];
    CHECK(host.network.direct(to_guest));
    CHECK(host.transport->punches >= 1);
    // Where each really is, not the room.
    CHECK(guest.connected()->address == "198.51.100.10");
    // The host's gate counts it as admitted, as any player that finished connecting.
    CHECK(host.network.gate()->handshaking() == 0);

    // The guest leaves the room, and their messages no longer pass the relay.
    REQUIRE(run(relay, {&host, &guest}, [&] { return relay.server->stats().players == 1; }));
    const std::uint64_t relayed = relay.server->stats().messages;
    REQUIRE(guest.network.send(game.to_host, 1, Delivery::Unreliable, bytes("throw")).has_value());
    REQUIRE(host.network.send(to_guest, 0, Delivery::Reliable, bytes("state")).has_value());
    REQUIRE(run(relay, {&host, &guest},
                [&] { return !host.received().empty() && !guest.received().empty(); }));
    CHECK(host.received() == std::vector<std::string>{"throw"});
    CHECK(guest.received() == std::vector<std::string>{"state"});
    CHECK(relay.server->stats().messages == relayed);
    CHECK(host.count(Event::Kind::Disconnected) == 0);
    CHECK(guest.count(Event::Kind::Disconnected) == 0);

    // Playing directly, the host keeps its guest when it loses the relay.
    for (const PeerId peer : relay.network.peers()) {
        relay.network.backend()->disconnect(peer);
    }
    REQUIRE(run(relay, {&host, &guest}, [&] { return relay.server->stats().players == 0; }));
    REQUIRE(host.network.send(to_guest, 0, Delivery::Reliable, bytes("still")).has_value());
    REQUIRE(run(relay, {&host, &guest}, [&] { return guest.received().size() == 2; }));
    CHECK(host.count(Event::Kind::Disconnected) == 0);

    // And hears when it goes.
    guest.network.disconnect(game.to_host);
    REQUIRE(
        run(relay, {&host, &guest}, [&] { return host.count(Event::Kind::Disconnected) == 1; }));
    CHECK(host.network.peers().empty());
}

TEST_CASE("Behind a router with a port per address, players fall back to the relay") {
    Internet internet;
    Relay relay(internet);
    Player host(internet, "198.51.100.10", Nat::Symmetric);
    Player guest(internet, "192.0.2.20", Nat::Cone);
    const Game game(relay, host, guest);
    const auto started = std::chrono::steady_clock::now();
    REQUIRE(run(relay, {&host, &guest}, [&] { return connected_both(host, guest); }));
    // After punch_seconds, and the host as soon as the guest says so.
    CHECK(std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(300));
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    CHECK_FALSE(guest.network.direct(game.to_host));
    CHECK(guest.connected()->address.starts_with("relay:"));
    REQUIRE(host.network.peers().size() == 1);
    const PeerId to_guest = host.network.peers()[0];
    CHECK_FALSE(host.network.direct(to_guest));
    CHECK(host.network.relayed(to_guest));

    REQUIRE(guest.network.send(game.to_host, 1, Delivery::Reliable, bytes("throw")).has_value());
    REQUIRE(host.network.send(to_guest, 0, Delivery::Reliable, bytes("state")).has_value());
    REQUIRE(run(relay, {&host, &guest},
                [&] { return !host.received().empty() && !guest.received().empty(); }));
    CHECK(host.received() == std::vector<std::string>{"throw"});
    CHECK(guest.received() == std::vector<std::string>{"state"});
    CHECK(relay.server->stats().players == 2);
    CHECK(host.count(Event::Kind::Disconnected) == 0);
    CHECK(guest.count(Event::Kind::Disconnected) == 0);
}

TEST_CASE("A player with direct = false keeps its address from the other") {
    Internet internet;
    Relay relay(internet);
    Player host(internet, "198.51.100.10", Nat::Cone);
    Player guest(internet, "192.0.2.20", Nat::Cone, "direct = false");
    const Game game(relay, host, guest);
    REQUIRE(run(relay, {&host, &guest}, [&] { return connected_both(host, guest); }));
    CHECK_FALSE(guest.network.direct(game.to_host));
    CHECK(host.transport->punches == 0);
    CHECK(host.connected()->address.starts_with("relay:"));
    CHECK(guest.connected()->address.starts_with("relay:"));
    // Nothing reached the host but the relay.
    CHECK(host.transport->tokens.empty());

    // A host with it off doesn't even host for them.
    Player shy_host(internet, "198.51.100.11", Nat::Cone, "direct = false");
    Player guest2(internet, "192.0.2.21", Nat::Cone);
    const Game game2(relay, shy_host, guest2);
    REQUIRE(run(relay, {&shy_host, &guest2}, [&] { return connected_both(shy_host, guest2); }));
    CHECK_FALSE(guest2.network.direct(game2.to_host));
    CHECK(shy_host.network.port() == 0);
}

TEST_CASE("A host turns away a direct connection without its guest's token") {
    Internet internet;
    Relay relay(internet);
    Player host(internet, "198.51.100.10", Nat::Cone);
    Player guest(internet, "192.0.2.20", Nat::Cone);
    const Game game(relay, host, guest);
    REQUIRE(run(relay, {&host, &guest}, [&] { return connected_both(host, guest); }));
    REQUIRE(guest.network.direct(game.to_host));
    REQUIRE(host.transport->tokens.size() == 1);

    // Another device behind the guest's address, as on a carrier's NAT, gets through the host's
    // router, which the host opened to that address. It connects with no token, a guessed one,
    // and the guest's, which was used.
    std::uint16_t host_port = 0;
    for (const auto& [where, transport] : internet.endpoints) {
        if (transport == host.transport) {
            host_port = where.second;
        }
    }
    REQUIRE(host_port != 0);
    NatTransport stranger(internet, "192.0.2.20", Nat::Cone);
    for (const std::uint32_t token : {0u, 12345u, host.transport->tokens[0]}) {
        REQUIRE(stranger.connect({.address = "198.51.100.10", .port = host_port, .token = token})
                    .has_value());
    }
    std::vector<Event> stranger_heard;
    REQUIRE(run(relay, {&host, &guest}, [&] {
        stranger.poll(stranger_heard);
        int dropped = 0;
        for (const Event& event : stranger_heard) {
            dropped += event.kind == Event::Kind::Disconnected ? 1 : 0;
        }
        return dropped == 3;
    }));
    CHECK(host.transport->tokens.size() == 4);
    CHECK(host.count(Event::Kind::Connected) == 1);
    CHECK(host.network.peers().size() == 1);
    CHECK(host.count(Event::Kind::Disconnected) == 0);
}

TEST_CASE("Players that drop while punching leave nothing behind") {
    Internet internet;
    Relay relay(internet);
    SUBCASE("The guest goes") {
        Player host(internet, "198.51.100.10", Nat::Symmetric);
        Player guest(internet, "192.0.2.20", Nat::Cone);
        const Game game(relay, host, guest);
        REQUIRE(run(relay, {&host, &guest}, [&] { return host.transport->punches > 0; }));
        guest.network.disconnect(game.to_host);
        REQUIRE(run(relay, {&host, &guest},
                    [&] { return guest.count(Event::Kind::Disconnected) == 1; }));
        // The host never told the game of it, so it hears nothing, and stops punching.
        REQUIRE(run(relay, {&host, &guest}, [&] { return relay.server->stats().players == 1; }));
        const int punches = host.transport->punches;
        run(relay, {&host, &guest}, [] { return false; }, 0.3);
        CHECK(host.transport->punches == punches);
        CHECK(host.count(Event::Kind::Connected) == 0);
        CHECK(host.count(Event::Kind::Disconnected) == 0);
        CHECK(host.network.peers().empty());
    }
    SUBCASE("The host goes") {
        Player host(internet, "198.51.100.10", Nat::Symmetric);
        Player guest(internet, "192.0.2.20", Nat::Cone, "", 5.0);
        const Game game(relay, host, guest);
        REQUIRE(run(relay, {&host, &guest}, [&] { return host.transport->punches > 0; }));
        host.network.close();
        // The relay lets the guest go with the room, and its direct try with it.
        REQUIRE(run(relay, {&host, &guest},
                    [&] { return guest.count(Event::Kind::Disconnected) == 1; }));
        CHECK(guest.count(Event::Kind::Connected) == 0);
        CHECK_FALSE(guest.network.direct(game.to_host));
    }
    SUBCASE("The direct connection drops after") {
        Player host(internet, "198.51.100.10", Nat::Cone);
        Player guest(internet, "192.0.2.20", Nat::Cone);
        const Game game(relay, host, guest);
        REQUIRE(run(relay, {&host, &guest}, [&] { return connected_both(host, guest); }));
        REQUIRE(guest.network.direct(game.to_host));
        guest.transport->cut();
        REQUIRE(run(relay, {&host, &guest}, [&] {
            return host.count(Event::Kind::Disconnected) == 1 &&
                   guest.count(Event::Kind::Disconnected) == 1;
        }));
        CHECK(host.network.peers().empty());
        // The guest can join again.
        const core::Result<PeerId> again =
            guest.network.connect({.address = "relay:" + host.network.relay_room(), .channels = 2});
        CHECK(again.has_value());
    }
}

TEST_CASE("A relay takes players of its version 3, who play through it") {
    Internet internet;
    Relay relay(internet);
    Player host(internet, "198.51.100.10", Nat::Cone);
    REQUIRE(host.network.host({.address = "relay", .max_peers = 4, .channels = 2}).has_value());
    REQUIRE(run(relay, {&host}, [&] { return !host.network.relay_room().empty(); }));

    // A guest of the version before, written as it writes its join.
    NatTransport old_guest(internet, "192.0.2.20", Nat::Cone);
    const PeerId link =
        old_guest.connect({.address = k_relay_ip, .port = k_relay_port, .channels = 3}).value();
    std::vector<Event> heard;
    REQUIRE(run(relay, {&host}, [&] {
        old_guest.poll(heard);
        return !heard.empty();
    }));
    std::vector<std::byte> join{static_cast<std::byte>(Message::Join),
                                std::byte{runtime::relay::k_oldest_version}, std::byte{2}};
    const std::string room = host.network.relay_room();
    const std::string game = host.network.versioned("");
    for (const std::string_view text :
         {std::string_view(), std::string_view(room), std::string_view(game)}) {
        join.push_back(static_cast<std::byte>(text.size() >> 8));
        join.push_back(static_cast<std::byte>(text.size() & 0xff));
        for (const char letter : text) {
            join.push_back(static_cast<std::byte>(letter));
        }
    }
    REQUIRE(old_guest.send(link, 0, Delivery::Reliable, join).has_value());
    REQUIRE(run(relay, {&host}, [&] {
        old_guest.poll(heard);
        return host.count(Event::Kind::Connected) == 1;
    }));
    // The host told the game at once, without punching, and the guest heard a bare Joined.
    CHECK(host.transport->punches == 0);
    CHECK_FALSE(host.network.direct(host.network.peers()[0]));
    bool bare_joined = false;
    for (const Event& event : heard) {
        if (event.kind == Event::Kind::Received && event.data.size() == 1 &&
            event.data[0] == static_cast<std::byte>(Message::Joined)) {
            bare_joined = true;
        }
    }
    CHECK(bare_joined);
}

TEST_CASE("[network.relay] direct and punch_seconds are read and checked") {
    const auto read = [](std::string_view text) {
        return runtime::RelaySettings::read(config(text));
    };
    REQUIRE(read("").has_value());
    CHECK(read("").value().direct);
    CHECK(read("").value().punch_seconds == doctest::Approx(3.0));
    const auto off = read("[network.relay]\ndirect = false\npunch_seconds = 1.5\n");
    REQUIRE(off.has_value());
    CHECK_FALSE(off.value().direct);
    CHECK(off.value().punch_seconds == doctest::Approx(1.5));
    CHECK_FALSE(read("[network.relay]\ndirect = 1\n").has_value());
    CHECK_FALSE(read("[network.relay]\npunch_seconds = 0\n").has_value());
    CHECK_FALSE(read("[network.relay]\npunch_seconds = 31\n").has_value());
}
