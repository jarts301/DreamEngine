#include "dream/core/config.h"
#include "dream/core/sha256.h"
#include "dream/runtime/network.h"
#include "dream/runtime/relay.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using runtime::relay::Message;

namespace {

// An internet in memory: ends host on a port, connect to one, and hear each other at once.
struct Hub;

class HubTransport final : public TransportBackend {
public:
    explicit HubTransport(Hub& hub) : m_hub(hub) {}
    ~HubTransport() override;

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& desc) override;
    core::Result<PeerId> connect(const ConnectDesc& desc) override;
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId peer, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override;
    void disconnect(PeerId peer) override;
    void poll(std::vector<Event>& events) override {
        events.insert(events.end(), m_inbox.begin(), m_inbox.end());
        m_inbox.clear();
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return PeerStats{.round_trip_ms = 1.0};
    }
    std::uint16_t port() const override {
        return m_port;
    }
    void close() override;

    struct Link {
        HubTransport* other = nullptr;
        PeerId other_peer = 0;
        std::uint8_t channels = 0;
    };

    Hub& m_hub;
    std::uint16_t m_port = 0;
    PeerId m_next = 1;
    std::map<PeerId, Link> m_links;
    std::vector<Event> m_inbox;
    // Sent, for tests that look at the wire.
    std::vector<std::pair<std::uint8_t, std::vector<std::byte>>> m_sent;
};

struct Hub {
    std::map<std::uint16_t, HubTransport*> hosts;
};

HubTransport::~HubTransport() {
    close();
}

core::Result<void> HubTransport::host(const HostDesc& desc) {
    if (m_hub.hosts.contains(desc.port)) {
        return core::Error{core::ErrorCode::InvalidArgument, "port in use"};
    }
    m_port = desc.port;
    m_hub.hosts[desc.port] = this;
    return {};
}

core::Result<PeerId> HubTransport::connect(const ConnectDesc& desc) {
    const PeerId mine = m_next++;
    const auto host = m_hub.hosts.find(desc.port);
    if (host == m_hub.hosts.end()) {
        m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = mine});
        return mine;
    }
    HubTransport& other = *host->second;
    const PeerId theirs = other.m_next++;
    m_links[mine] = Link{.other = &other, .other_peer = theirs, .channels = desc.channels};
    other.m_links[theirs] = Link{.other = this, .other_peer = mine, .channels = desc.channels};
    m_inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = mine});
    other.m_inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = theirs});
    return mine;
}

core::Result<void> HubTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                      std::span<const std::byte> data) {
    const auto link = m_links.find(peer);
    if (link == m_links.end() || channel >= link->second.channels) {
        return core::Error{core::ErrorCode::NotFound, "no such peer or channel"};
    }
    m_sent.emplace_back(channel, std::vector<std::byte>(data.begin(), data.end()));
    link->second.other->m_inbox.push_back(Event{.kind = Event::Kind::Received,
                                                .peer = link->second.other_peer,
                                                .channel = channel,
                                                .delivery = delivery,
                                                .data = {data.begin(), data.end()}});
    return {};
}

void HubTransport::disconnect(PeerId peer) {
    const auto link = m_links.find(peer);
    if (link == m_links.end()) {
        return;
    }
    const Link gone = link->second;
    m_links.erase(link);
    gone.other->m_links.erase(gone.other_peer);
    gone.other->m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = gone.other_peer});
    m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
}

void HubTransport::close() {
    while (!m_links.empty()) {
        disconnect(m_links.begin()->first);
    }
    m_inbox.clear();
    if (m_port != 0 && m_hub.hosts[m_port] == this) {
        m_hub.hosts.erase(m_port);
    }
    m_port = 0;
}

constexpr std::uint16_t k_relay_port = 27100;
const std::string k_secret = "test-secret";

core::Config config(std::string_view text) {
    return core::Config::parse(text).value();
}

// The relay program, in memory.
struct Relay {
    runtime::Network network;
    std::unique_ptr<runtime::RelayServer> server;

    Relay(Hub& hub, runtime::RelayServerSettings settings, std::uint16_t port = k_relay_port) {
        // A relay passes on a whole room's messages, so its limits are a host's many times over.
        REQUIRE(network
                    .initialize(config("[network.limits]\nmessages_per_second = 0\n"
                                       "bytes_per_second = 0\n"
                                       "[network.reconnect]\nenabled = false\n"),
                                std::make_unique<HubTransport>(hub))
                    .has_value());
        REQUIRE(network.host({.port = port, .max_peers = 64, .channels = 16}).has_value());
        server = std::make_unique<runtime::RelayServer>(network, std::move(settings));
    }

    void update() {
        network.update();
        server->update();
    }
};

// A player, with the relay in [network.relay].
struct Player {
    runtime::Network network;
    std::vector<Event> heard;

    Player(Hub& hub, std::string ticket) {
        REQUIRE(network
                    .initialize(config("[network.relay]\naddress = \"relay\"\nport = 27100\n"),
                                std::make_unique<HubTransport>(hub))
                    .has_value());
        network.set_relay_ticket(std::move(ticket));
    }

    void update() {
        network.update();
        heard.insert(heard.end(), network.events().begin(), network.events().end());
        changes.insert(changes.end(), network.changes().begin(), network.changes().end());
    }

    std::vector<runtime::Network::Change> changes;

    [[nodiscard]] int count(runtime::Network::Change::Kind kind) const {
        return static_cast<int>(std::ranges::count(changes, kind, &runtime::Network::Change::kind));
    }

    [[nodiscard]] const Event* find(Event::Kind kind) const {
        for (const Event& event : heard) {
            if (event.kind == kind) {
                return &event;
            }
        }
        return nullptr;
    }
};

std::string ticket(std::string_view player, std::int64_t from_now_ms = 60'000,
                   std::string_view secret = k_secret) {
    return runtime::relay::make_ticket(player, runtime::relay::now_ms() + from_now_ms, secret);
}

void settle(Relay& relay, std::vector<Player*> players) {
    for (int round = 0; round < 6; ++round) {
        for (Player* player : players) {
            player->update();
        }
        relay.update();
    }
    for (Player* player : players) {
        player->update();
    }
}

std::vector<std::byte> bytes(std::string_view text) {
    const auto* data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

// The relay's own messages, written and read as the relay does.
class Out {
public:
    explicit Out(Message message) {
        u8(static_cast<std::uint8_t>(message));
    }
    Out& u8(std::uint8_t value) {
        m_bytes.push_back(static_cast<std::byte>(value));
        return *this;
    }
    Out& u16(std::uint16_t value) {
        u8(static_cast<std::uint8_t>(value >> 8));
        return u8(static_cast<std::uint8_t>(value & 0xff));
    }
    Out& text(std::string_view value) {
        u16(static_cast<std::uint16_t>(value.size()));
        const auto* data = reinterpret_cast<const std::byte*>(value.data());
        m_bytes.insert(m_bytes.end(), data, data + value.size());
        return *this;
    }
    [[nodiscard]] std::span<const std::byte> bytes() const {
        return m_bytes;
    }

private:
    std::vector<std::byte> m_bytes;
};

class In {
public:
    explicit In(std::span<const std::byte> data) : m_data(data) {}
    std::uint8_t u8() {
        return m_at < m_data.size() ? static_cast<std::uint8_t>(m_data[m_at++]) : 0;
    }
    std::string text(std::size_t longest) {
        const std::size_t size = static_cast<std::size_t>(u8()) << 8 | u8();
        if (size > longest || m_data.size() - m_at < size) {
            return {};
        }
        std::string value(reinterpret_cast<const char*>(m_data.data() + m_at), size);
        m_at += size;
        return value;
    }

private:
    std::span<const std::byte> m_data;
    std::size_t m_at = 0;
};

} // namespace

TEST_CASE("A ticket is the player's until it runs out, and only with the secret") {
    const std::int64_t now = runtime::relay::now_ms();
    const std::string good = runtime::relay::make_ticket("player-7", now + 1000, k_secret);
    REQUIRE(runtime::relay::check_ticket(good, k_secret, now).has_value());
    CHECK(runtime::relay::check_ticket(good, k_secret, now).value() == "player-7");
    CHECK_FALSE(runtime::relay::check_ticket(good, k_secret, now + 2000).has_value());
    CHECK_FALSE(runtime::relay::check_ticket(good, "another secret", now).has_value());
    std::string changed = good;
    changed[0] = 'q';
    CHECK_FALSE(runtime::relay::check_ticket(changed, k_secret, now).has_value());
    CHECK_FALSE(runtime::relay::check_ticket("", k_secret, now).has_value());
    CHECK_FALSE(runtime::relay::check_ticket("a.b.c", k_secret, now).has_value());
    CHECK_FALSE(runtime::relay::check_ticket("pl ayer.1.ab", k_secret, now).has_value());
    // Without a secret, anyone: for a test on one machine.
    CHECK(runtime::relay::check_ticket("", "", now).has_value());
    // Signed as Nakama's module signs them, checked against Python's hmac in
    // tools/online/test_module.py: HMAC-SHA256 of "<player>.<expiry>", in lowercase hexadecimal.
    CHECK(runtime::relay::make_ticket("p", 5, "k") ==
          "p.5." + core::hex(core::hmac_sha256("k", "p.5")));
}

TEST_CASE("Room codes are 5 letters and digits that don't look alike") {
    CHECK(runtime::relay::valid_code("K7QX2"));
    CHECK(runtime::relay::valid_code("k7qx2"));
    CHECK_FALSE(runtime::relay::valid_code("K7QX"));
    CHECK_FALSE(runtime::relay::valid_code("K7QX0")); // 0 looks like O.
    CHECK_FALSE(runtime::relay::valid_code("K7 X2"));
}

TEST_CASE("A room takes only players of its game's version, and says which update") {
    using runtime::relay::other_game;
    using runtime::relay::same_game;
    CHECK(same_game("duo@1.4", "duo@1.4"));
    CHECK(same_game("duo@1.4", "@1.4"));
    CHECK_FALSE(same_game("duo@1.4", "@1.3"));
    CHECK_FALSE(same_game("duo@1.4", "golf@1.4"));
    CHECK(other_game("duo@1.4", "@1.3") ==
          "That room plays version 1.4 and this game is version 1.3: update this game");
    CHECK(other_game("duo@1.4", "duo@2.0") == "That room plays version 1.4 and this game is "
                                              "version 2.0: the room's host needs an update");
    CHECK(other_game("duo@1.4", "golf@1.4") == "That room plays another game");

    Hub hub;
    Relay relay(hub, {.secret = k_secret});
    Player host(hub, ticket("host-v"));
    host.network.set_version("1.4");
    REQUIRE(host.network.host({.address = "relay", .channels = 2, .game = "duo"}).has_value());
    settle(relay, {&host});
    const std::string code = host.network.relay_room();
    REQUIRE(runtime::relay::valid_code(code));

    Player old_guest(hub, ticket("guest-old"));
    old_guest.network.set_version("1.3");
    REQUIRE(old_guest.network.connect({.address = "relay:" + code, .channels = 2}).has_value());
    settle(relay, {&host, &old_guest});
    CHECK(old_guest.find(Event::Kind::Connected) == nullptr);
    CHECK(old_guest.find(Event::Kind::Disconnected) != nullptr);
    CHECK(old_guest.network.relay_problem() ==
          "That room plays version 1.4 and this game is version 1.3: update this game");

    Player guest(hub, ticket("guest-new"));
    guest.network.set_version("1.4");
    REQUIRE(guest.network.connect({.address = "relay:" + code, .channels = 2}).has_value());
    settle(relay, {&host, &guest});
    CHECK(guest.find(Event::Kind::Connected) != nullptr);
    CHECK(host.network.peers().size() == 1);
}

TEST_CASE("A host opens a room, and a guest joins it by its code and plays") {
    Hub hub;
    Relay relay(hub, {.secret = k_secret});
    Player host(hub, ticket("host-1"));
    Player guest(hub, ticket("guest-1"));
    REQUIRE(host.network.host({.address = "relay", .max_peers = 4, .channels = 2, .game = "duo"})
                .has_value());
    settle(relay, {&host});
    const std::string code = host.network.relay_room();
    REQUIRE(runtime::relay::valid_code(code));
    CHECK(relay.server->stats().rooms == 1);

    const core::Result<PeerId> to_host =
        guest.network.connect({.address = "relay:" + code, .channels = 2});
    REQUIRE(to_host.has_value());
    CHECK(guest.network.relayed(to_host.value()));
    settle(relay, {&host, &guest});
    REQUIRE(guest.find(Event::Kind::Connected) != nullptr);
    CHECK(guest.find(Event::Kind::Connected)->peer == to_host.value());
    REQUIRE(host.find(Event::Kind::Connected) != nullptr);
    const PeerId to_guest = host.find(Event::Kind::Connected)->peer;
    CHECK(host.network.relayed(to_guest));
    CHECK(host.network.peers().size() == 1);

    REQUIRE(guest.network.send(to_host.value(), 1, Delivery::Unreliable, bytes("throw")).has_value());
    REQUIRE(host.network.send(to_guest, 0, Delivery::Reliable, bytes("state")).has_value());
    settle(relay, {&host, &guest});
    const Event* at_host = host.find(Event::Kind::Received);
    REQUIRE(at_host != nullptr);
    CHECK(at_host->peer == to_guest);
    CHECK(at_host->channel == 1);
    CHECK(at_host->delivery == Delivery::Unreliable);
    CHECK(at_host->data == bytes("throw"));
    const Event* at_guest = guest.find(Event::Kind::Received);
    REQUIRE(at_guest != nullptr);
    CHECK(at_guest->channel == 0);
    CHECK(at_guest->data == bytes("state"));
    // The game's two, and the sessions' own (ADR 0128).
    CHECK(relay.server->stats().messages >= 2);
    CHECK_FALSE(host.network.send(to_guest, 2, Delivery::Reliable, bytes("x")).has_value());

    // The guest leaves: the host hears it.
    guest.network.disconnect(to_host.value());
    settle(relay, {&host, &guest});
    CHECK(host.find(Event::Kind::Disconnected) != nullptr);
    CHECK(host.network.peers().empty());
}

TEST_CASE("Each relay's codes start with its prefix, and players use the relay they're given") {
    Hub hub;
    Relay europe(hub, {.secret = k_secret, .code_prefix = "E"});
    Relay americas(hub, {.secret = k_secret, .code_prefix = "A"}, k_relay_port + 1);
    Player host(hub, ticket("host-1"));
    Player guest(hub, ticket("guest-1"));
    // As online services hand out, instead of [network.relay]'s.
    host.network.use_relay("relay-us", k_relay_port + 1);
    REQUIRE(host.network.host({.address = "relay", .max_peers = 4, .channels = 2, .game = "duo"})
                .has_value());
    settle(americas, {&host});
    const std::string code = host.network.relay_room();
    REQUIRE(runtime::relay::valid_code(code));
    CHECK(code.starts_with("A"));
    CHECK(americas.server->stats().rooms == 1);
    CHECK(europe.server->stats().rooms == 0);

    guest.network.use_relay("relay-us", k_relay_port + 1);
    REQUIRE(guest.network.connect({.address = "relay:" + code, .channels = 2}).has_value());
    settle(americas, {&host, &guest});
    CHECK(guest.find(Event::Kind::Connected) != nullptr);
    CHECK(host.find(Event::Kind::Connected) != nullptr);

    // A prefix is up to 2 of the code's letters.
    CHECK(runtime::RelayServerSettings::read(config("[relay]\ncode_prefix = \"e\"\n"))
              .value()
              .code_prefix == "E");
    CHECK_FALSE(
        runtime::RelayServerSettings::read(config("[relay]\ncode_prefix = \"I\"\n")).has_value());
    CHECK_FALSE(
        runtime::RelayServerSettings::read(config("[relay]\ncode_prefix = \"ABC\"\n")).has_value());
}

TEST_CASE("A relay's players count as connecting until they host or join") {
    Hub hub;
    double now = 0.0;
    runtime::Network network;
    REQUIRE(network
                .initialize(config("[network.reconnect]\nenabled = false\n"
                                   "[network.connections]\nhandshakes = 2\n"),
                            std::make_unique<HubTransport>(hub))
                .has_value());
    REQUIRE(network.host({.port = k_relay_port, .channels = 16}).has_value());
    runtime::RelayServer server(network, {.secret = k_secret, .hello_seconds = 5.0},
                                [&now] { return now; });
    Player host(hub, ticket("host-1"));
    REQUIRE(host.network.host({.address = "relay", .max_peers = 4, .channels = 2, .game = "duo"})
                .has_value());
    for (int round = 0; round < 6; ++round) {
        host.update();
        network.update();
        server.update();
    }
    REQUIRE_FALSE(host.network.relay_room().empty());
    REQUIRE(network.gate() != nullptr);
    CHECK(network.gate()->handshaking() == 0);
    // Two that say nothing fill the places for players connecting, so a third is turned away
    // before the relay hears of it.
    HubTransport quiet_1(hub);
    HubTransport quiet_2(hub);
    HubTransport quiet_3(hub);
    for (HubTransport* quiet : {&quiet_1, &quiet_2, &quiet_3}) {
        REQUIRE(quiet->connect({.port = k_relay_port, .channels = 3}).has_value());
    }
    network.update();
    server.update();
    CHECK(network.gate()->handshaking() == 2);
    CHECK(network.gate()->turned_away() == 1);
    CHECK(server.stats().players == 3);
}

TEST_CASE("When the host leaves, its guests go, and the room closes") {
    Hub hub;
    Relay relay(hub, {.secret = k_secret, .host_grace_seconds = 0.0});
    Player host(hub, ticket("host-2"));
    Player first(hub, ticket("guest-2"));
    Player second(hub, ticket("guest-3"));
    REQUIRE(host.network.host({.address = "relay", .channels = 2}).has_value());
    settle(relay, {&host});
    for (Player* guest : {&first, &second}) {
        REQUIRE(guest->network.connect({.address = "relay:" + host.network.relay_room()})
                    .has_value());
    }
    settle(relay, {&host, &first, &second});
    CHECK(host.network.peers().size() == 2);
    host.network.close();
    settle(relay, {&host, &first, &second});
    CHECK(first.find(Event::Kind::Disconnected) != nullptr);
    CHECK(second.find(Event::Kind::Disconnected) != nullptr);
    CHECK(relay.server->stats().rooms == 0);
}

TEST_CASE("A host disconnects a guest through the relay") {
    Hub hub;
    Relay relay(hub, {.secret = k_secret});
    Player host(hub, ticket("host-3"));
    Player guest(hub, ticket("guest-4"));
    REQUIRE(host.network.host({.address = "relay", .channels = 2}).has_value());
    settle(relay, {&host});
    REQUIRE(guest.network.connect({.address = "relay:" + host.network.relay_room()}).has_value());
    settle(relay, {&host, &guest});
    REQUIRE(host.network.peers().size() == 1);
    host.network.disconnect(host.network.peers()[0]);
    settle(relay, {&host, &guest});
    CHECK(guest.find(Event::Kind::Disconnected) != nullptr);
    CHECK(host.network.peers().empty());
}

TEST_CASE("The relay turns away who it should, and says why") {
    Hub hub;
    Relay relay(hub, {.secret = k_secret, .max_guests = 1});
    Player host(hub, ticket("host-4"));
    REQUIRE(host.network.host({.address = "relay", .max_peers = 8, .channels = 2}).has_value());
    settle(relay, {&host});
    const std::string code = host.network.relay_room();

    const auto refused = [&](std::string ticket_text, std::string address, std::uint8_t channels,
                             std::string_view words) {
        Player player(hub, std::move(ticket_text));
        const core::Result<PeerId> peer =
            player.network.connect({.address = std::move(address), .channels = channels});
        REQUIRE(peer.has_value());
        settle(relay, {&host, &player});
        CHECK(player.find(Event::Kind::Connected) == nullptr);
        REQUIRE(player.find(Event::Kind::Disconnected) != nullptr);
        CHECK(player.find(Event::Kind::Disconnected)->peer == peer.value());
        INFO(player.network.relay_problem());
        CHECK(player.network.relay_problem().find(words) != std::string::npos);
    };
    refused(ticket("p", 60'000, "wrong"), "relay:" + code, 2, "isn't signed");
    refused(ticket("p", -1000), "relay:" + code, 2, "ran out");
    refused("", "relay:" + code, 2, "needs a ticket");
    refused(ticket("p"), "relay:ZZZZZ", 2, "no room ZZZZZ");
    refused(ticket("p"), "relay:" + code, 3, "another version");

    Player first(hub, ticket("guest-5"));
    REQUIRE(first.network.connect({.address = "relay:" + code, .channels = 2}).has_value());
    settle(relay, {&host, &first});
    REQUIRE(first.find(Event::Kind::Connected) != nullptr);
    // max_guests is the relay's 1, whatever the host asked.
    refused(ticket("p"), "relay:" + code, 2, "full");

    // Not a code at all, before anything is sent.
    Player player(hub, ticket("p"));
    CHECK_FALSE(player.network.connect({.address = "relay:nope"}).has_value());
    CHECK(relay.server->stats().refused == 6);
}

TEST_CASE("A game without [network.relay] can't use one, and plays as before") {
    Hub hub;
    runtime::Network network;
    REQUIRE(network.initialize(config(""), std::make_unique<HubTransport>(hub)).has_value());
    CHECK_FALSE(network.has_relay());
    const core::Result<void> hosted = network.host({.address = "relay"});
    REQUIRE_FALSE(hosted.has_value());
    CHECK(hosted.error().message.find("[network.relay]") != std::string::npos);
    CHECK(network.host({.port = 27015}).has_value());
    CHECK(network.port() == 27015);
    CHECK_FALSE(runtime::Network{}.has_relay());
    CHECK_FALSE(network.initialize(config("[network.relay]\nport = 0\n"),
                                   std::make_unique<HubTransport>(hub))
                    .has_value());
}

TEST_CASE("Connections that say nothing are dropped") {
    Hub hub;
    double now = 0.0;
    runtime::Network network;
    REQUIRE(network
                .initialize(config("[network.reconnect]\nenabled = false\n"),
                            std::make_unique<HubTransport>(hub))
                .has_value());
    REQUIRE(network.host({.port = k_relay_port, .channels = 16}).has_value());
    runtime::RelayServer server(network, {.secret = k_secret, .hello_seconds = 5.0},
                                [&now] { return now; });
    HubTransport quiet(hub);
    REQUIRE(quiet.connect({.port = k_relay_port, .channels = 3}).has_value());
    network.update();
    server.update();
    CHECK(server.stats().players == 1);
    now = 6.0;
    network.update();
    server.update();
    network.update();
    server.update();
    CHECK(server.stats().players == 0);
}

TEST_CASE("The relay survives broken and hostile messages") {
    Hub hub;
    Relay relay(hub, {.secret = k_secret});
    Player host(hub, ticket("host-5"));
    REQUIRE(host.network.host({.address = "relay", .channels = 2}).has_value());
    settle(relay, {&host});
    const std::string code = host.network.relay_room();
    std::mt19937 random(123);
    const auto any = [&random](std::size_t below) {
        return std::uniform_int_distribution<std::size_t>(0, below - 1)(random);
    };
    const std::vector<std::byte> good_join = [&] {
        // The first control message a guest sends: version, channels, ticket, code.
        std::vector<std::byte> join{static_cast<std::byte>(Message::Join), std::byte{1},
                                    std::byte{2}};
        const std::string text = ticket("probe");
        join.push_back(static_cast<std::byte>(text.size() >> 8));
        join.push_back(static_cast<std::byte>(text.size() & 0xff));
        for (const char letter : text) {
            join.push_back(static_cast<std::byte>(letter));
        }
        join.push_back(std::byte{0});
        join.push_back(std::byte{5});
        for (const char letter : code) {
            join.push_back(static_cast<std::byte>(letter));
        }
        return join;
    }();
    for (int round = 0; round < 2000; ++round) {
        HubTransport attacker(hub);
        const core::Result<PeerId> link = attacker.connect({.port = k_relay_port, .channels = 16});
        REQUIRE(link.has_value());
        for (int message = 0; message < 4; ++message) {
            std::vector<std::byte> data = good_join;
            switch (any(4)) {
            case 0:
                data[any(data.size())] ^= static_cast<std::byte>(1u << any(8));
                break;
            case 1:
                data.resize(any(data.size() + 1));
                break;
            case 2:
                data.insert(data.begin() + static_cast<std::ptrdiff_t>(any(data.size() + 1)),
                            static_cast<std::byte>(any(256)));
                break;
            default:
                data.resize(any(64));
                for (std::byte& byte : data) {
                    byte = static_cast<std::byte>(any(256));
                }
                break;
            }
            (void)attacker.send(link.value(), static_cast<std::uint8_t>(any(16)),
                                any(2) == 0 ? Delivery::Reliable : Delivery::Unreliable, data);
        }
        relay.update();
        host.update();
        attacker.close();
        relay.update();
    }
    settle(relay, {&host});
    // The room is still there, and only real guests are in it.
    CHECK(relay.server->stats().rooms == 1);
    CHECK(host.network.relay_room() == code);
    CHECK(relay.server->stats().players <= 3);
}

TEST_CASE("A player survives a relay that answers anything") {
    std::mt19937 random(124);
    const auto any = [&random](std::size_t below) {
        return std::uniform_int_distribution<std::size_t>(0, below - 1)(random);
    };
    for (int round = 0; round < 300; ++round) {
        Hub hub;
        HubTransport fake_relay(hub);
        REQUIRE(fake_relay.host({.port = k_relay_port}).has_value());
        Player player(hub, ticket("p"));
        const bool hosting = any(2) == 0;
        if (hosting) {
            REQUIRE(player.network.host({.address = "relay", .channels = 2}).has_value());
        } else {
            REQUIRE(player.network.connect({.address = "relay:K7QX2", .channels = 2}).has_value());
        }
        player.update();
        for (int message = 0; message < 8; ++message) {
            std::vector<std::byte> data(any(24));
            for (std::byte& byte : data) {
                byte = static_cast<std::byte>(any(256));
            }
            if (!data.empty() && any(2) == 0) {
                data[0] = static_cast<std::byte>(1 + any(8));
            }
            (void)fake_relay.send(1, static_cast<std::uint8_t>(any(3)),
                                  any(2) == 0 ? Delivery::Reliable : Delivery::Unreliable, data);
            player.update();
        }
        for (const Event& event : player.heard) {
            if (event.kind == Event::Kind::Received) {
                CHECK(event.channel < 2);
            }
        }
        // A room's code from the relay is always one.
        CHECK((player.network.relay_room().empty() ||
               runtime::relay::valid_code(player.network.relay_room())));
    }
}

TEST_CASE("A host that loses the relay takes its room back, and its guest comes back to it") {
    using Kind = runtime::Network::Change::Kind;
    Hub hub;
    Relay relay(hub, {.secret = k_secret});
    Player host(hub, ticket("host-9"));
    Player guest(hub, ticket("guest-9"));
    REQUIRE(host.network.host({.address = "relay", .channels = 2}).has_value());
    settle(relay, {&host});
    const std::string code = host.network.relay_room();
    const core::Result<PeerId> to_host = guest.network.connect({.address = "relay:" + code});
    REQUIRE(to_host.has_value());
    settle(relay, {&host, &guest});
    REQUIRE(host.network.peers().size() == 1);
    const PeerId to_guest = host.network.peers()[0];

    // The relay loses the host, as when its phone changes networks.
    PeerId host_link = 0;
    for (const PeerId peer : relay.network.peers()) {
        if (relay.server->room_of(peer) == code) {
            host_link = peer;
        }
    }
    REQUIRE(host_link != 0);
    relay.network.backend()->disconnect(host_link);
    settle(relay, {&host, &guest});
    CHECK(host.network.relay()->taking_back());
    CHECK(host.network.waiting(to_guest));
    CHECK(relay.server->stats().rooms == 1);
    // Sent while the guest is away: it gets it when it's back.
    REQUIRE(host.network.send(to_guest, 0, Delivery::Reliable, bytes("kept")).has_value());

    // The host connects again after a second, and the guest tries again each second.
    for (int i = 0; i < 80 && (host.count(Kind::Back) == 0 || guest.count(Kind::Back) == 0); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        settle(relay, {&host, &guest});
    }
    CHECK(host.count(Kind::Waiting) == 1);
    CHECK(host.count(Kind::Back) == 1);
    CHECK(guest.count(Kind::Back) == 1);
    CHECK_FALSE(host.network.relay()->taking_back());
    CHECK(host.network.relay_room() == code);
    CHECK(host.find(Event::Kind::Disconnected) == nullptr);
    CHECK(guest.find(Event::Kind::Disconnected) == nullptr);
    const Event* kept = guest.find(Event::Kind::Received);
    REQUIRE(kept != nullptr);
    CHECK(kept->data == bytes("kept"));
    REQUIRE(host.network.peers().size() == 1);
    CHECK(host.network.peers()[0] == to_guest);
}

TEST_CASE("Only the room's key takes a room back, and a room left too long closes") {
    Hub hub;
    double now = 0.0;
    runtime::Network network;
    REQUIRE(network
                .initialize(config("[network.reconnect]\nenabled = false\n"),
                            std::make_unique<HubTransport>(hub))
                .has_value());
    REQUIRE(network.host({.port = k_relay_port, .channels = 16}).has_value());
    runtime::RelayServer server(network, {.secret = k_secret, .host_grace_seconds = 20.0},
                                [&now] { return now; });
    const auto step = [&] {
        for (int i = 0; i < 3; ++i) {
            network.update();
            server.update();
        }
    };
    // A host opens a room and drops. Written as a game of the relay's version 3 writes it, which
    // the relay still takes: without saying whether guests may connect directly.
    HubTransport host(hub);
    const PeerId link = host.connect({.port = k_relay_port, .channels = 3}).value();
    step();
    REQUIRE(host.send(link, 0, Delivery::Reliable,
                      Out(Message::Host)
                          .u8(runtime::relay::k_oldest_version)
                          .u8(2)
                          .u16(4)
                          .text(ticket("h"))
                          .text("duo")
                          .bytes())
                .has_value());
    step();
    std::vector<Event> heard;
    host.poll(heard);
    std::string code;
    std::string key;
    for (const Event& event : heard) {
        if (event.kind == Event::Kind::Received && !event.data.empty() &&
            event.data[0] == static_cast<std::byte>(Message::Room)) {
            In in(event.data);
            (void)in.u8();
            code = in.text(5);
            key = in.text(32);
        }
    }
    REQUIRE(code.size() == 5);
    REQUIRE(key.size() == 32);
    host.close();
    step();
    CHECK(server.stats().rooms == 1);
    // Another key, even with a good ticket, doesn't take it.
    HubTransport thief(hub);
    const PeerId thief_link = thief.connect({.port = k_relay_port, .channels = 3}).value();
    step();
    std::string wrong = key;
    wrong[0] = wrong[0] == 'a' ? 'b' : 'a';
    REQUIRE(thief
                .send(thief_link, 0, Delivery::Reliable,
                      Out(Message::Host)
                          .u8(runtime::relay::k_oldest_version)
                          .u8(2)
                          .u16(4)
                          .text(ticket("t"))
                          .text("duo")
                          .text(code)
                          .text(wrong)
                          .bytes())
                .has_value());
    step();
    CHECK(server.room_of(thief_link).empty());
    // A guest meanwhile is told the host is away.
    const std::uint64_t refused = server.stats().refused;
    HubTransport guest(hub);
    const PeerId guest_link = guest.connect({.port = k_relay_port, .channels = 3}).value();
    step();
    REQUIRE(guest
                .send(guest_link, 0, Delivery::Reliable,
                      Out(Message::Join)
                          .u8(runtime::relay::k_oldest_version)
                          .u8(2)
                          .text(ticket("g"))
                          .text(code)
                          .bytes())
                .has_value());
    step();
    CHECK(server.stats().refused == refused + 1);
    // Too long: the room closes.
    now = 21.0;
    step();
    CHECK(server.stats().rooms == 0);
}
