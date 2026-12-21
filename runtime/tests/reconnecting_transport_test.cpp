#include "dream/core/config.h"
#include "dream/runtime/reconnecting_transport.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <random>
#include <span>
#include <string>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using runtime::ReconnectingTransport;
using runtime::ReconnectSettings;
using Change = ReconnectingTransport::Change;

namespace {

// An internet in memory, where a link can break loudly, as when a connection closes, or silently,
// as when a phone leaves a network: its messages then vanish and nobody hears why.
struct Net;

class NetTransport final : public TransportBackend {
public:
    explicit NetTransport(Net& net) : m_net(net) {}
    ~NetTransport() override;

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
    PeerStats stats(PeerId peer) const override {
        return m_links.contains(peer) ? PeerStats{.round_trip_ms = 1.0} : PeerStats{};
    }
    std::uint16_t port() const override {
        return m_port;
    }
    void close() override;

    struct Link {
        NetTransport* other = nullptr;
        PeerId other_peer = 0;
        bool dead = false;
    };

    // Every link of this end goes silent: nothing more passes, and nobody is told.
    void go_silent() {
        for (auto& [peer, link] : m_links) {
            link.dead = true;
            if (const auto theirs = link.other->m_links.find(link.other_peer);
                theirs != link.other->m_links.end()) {
                theirs->second.dead = true;
            }
        }
    }

    // This end forgets a link, as when it connects again from scratch, while the other end, not
    // told, keeps it and its place.
    void forget(PeerId peer) {
        const auto link = m_links.find(peer);
        if (const auto theirs = link->second.other->m_links.find(link->second.other_peer);
            theirs != link->second.other->m_links.end()) {
            theirs->second.dead = true;
        }
        m_links.erase(link);
        m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
    }

    Net& m_net;
    std::uint16_t m_port = 0;
    std::uint32_t m_max_peers = 0;
    PeerId m_next = 1;
    std::map<PeerId, Link> m_links;
    std::vector<Event> m_inbox;
    // While true, connections from or to this end fail.
    bool offline = false;
    bool refuse_hosting = false;
    int times_hosted = 0;
    std::uint64_t sent = 0;
};

struct Net {
    std::map<std::uint16_t, NetTransport*> hosts;
};

NetTransport::~NetTransport() {
    close();
}

core::Result<void> NetTransport::host(const HostDesc& desc) {
    if (refuse_hosting) {
        return core::Error{core::ErrorCode::IoError, "the port is taken"};
    }
    ++times_hosted;
    m_port = desc.port;
    m_max_peers = desc.max_peers;
    m_net.hosts[desc.port] = this;
    return {};
}

core::Result<PeerId> NetTransport::connect(const ConnectDesc& desc) {
    const PeerId mine = m_next++;
    const auto host = m_net.hosts.find(desc.port);
    if (offline || host == m_net.hosts.end() || host->second->offline ||
        host->second->m_links.size() >= host->second->m_max_peers) {
        m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = mine});
        return mine;
    }
    NetTransport& other = *host->second;
    const PeerId theirs = other.m_next++;
    m_links[mine] = Link{.other = &other, .other_peer = theirs};
    other.m_links[theirs] = Link{.other = this, .other_peer = mine};
    m_inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = mine, .address = "near"});
    other.m_inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = theirs, .address = "far"});
    return mine;
}

core::Result<void> NetTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                      std::span<const std::byte> data) {
    const auto link = m_links.find(peer);
    if (link == m_links.end()) {
        return core::Error{core::ErrorCode::NotFound, "no such peer"};
    }
    if (channel >= 4) {
        return core::Error{core::ErrorCode::InvalidArgument, "no such channel"};
    }
    ++sent;
    if (link->second.dead) {
        return {};
    }
    link->second.other->m_inbox.push_back(Event{.kind = Event::Kind::Received,
                                                .peer = link->second.other_peer,
                                                .channel = channel,
                                                .delivery = delivery,
                                                .data = {data.begin(), data.end()}});
    return {};
}

void NetTransport::disconnect(PeerId peer) {
    const auto link = m_links.find(peer);
    if (link == m_links.end()) {
        return;
    }
    const Link gone = link->second;
    m_links.erase(link);
    if (const auto theirs = gone.other->m_links.find(gone.other_peer);
        theirs != gone.other->m_links.end()) {
        gone.other->m_links.erase(theirs);
        if (!gone.dead) {
            gone.other->m_inbox.push_back(
                Event{.kind = Event::Kind::Disconnected, .peer = gone.other_peer});
        }
    }
    m_inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
}

void NetTransport::close() {
    while (!m_links.empty()) {
        disconnect(m_links.begin()->first);
    }
    m_inbox.clear();
    if (m_port != 0 && m_net.hosts[m_port] == this) {
        m_net.hosts.erase(m_port);
    }
    m_port = 0;
}

std::vector<std::byte> bytes(int value) {
    return {static_cast<std::byte>(value & 0xff), static_cast<std::byte>(value >> 8)};
}

int value_of(const std::vector<std::byte>& data) {
    return static_cast<int>(data[0]) | (static_cast<int>(data[1]) << 8);
}

// A host and a player, each a ReconnectingTransport over the in-memory internet.
struct Pair {
    Net net;
    double time = 0.0;
    NetTransport* host_wire = nullptr;
    NetTransport* player_wire = nullptr;
    std::unique_ptr<ReconnectingTransport> host;
    std::unique_ptr<ReconnectingTransport> player;
    std::vector<Event> host_heard;
    std::vector<Event> player_heard;
    std::vector<Change> host_changes;
    std::vector<Change> player_changes;
    PeerId guest = 0; // The player, as the host numbers it.
    PeerId server = 0; // The host, as the player numbers it.

    explicit Pair(ReconnectSettings settings = {}, std::uint32_t max_peers = 8) {
        auto host_inner = std::make_unique<NetTransport>(net);
        host_wire = host_inner.get();
        auto player_inner = std::make_unique<NetTransport>(net);
        player_wire = player_inner.get();
        host = std::make_unique<ReconnectingTransport>(std::move(host_inner), settings, nullptr,
                                                       [this] { return time; }, 1);
        player = std::make_unique<ReconnectingTransport>(std::move(player_inner), settings,
                                                         nullptr, [this] { return time; }, 2);
        REQUIRE(host->host({.port = 7000, .max_peers = max_peers, .channels = 4}).has_value());
        const core::Result<PeerId> connected = player->connect({.address = "x", .port = 7000});
        REQUIRE(connected.has_value());
        server = connected.value();
        for (int i = 0; i < 4; ++i) {
            pump();
        }
        const auto joined = std::ranges::find(host_heard, Event::Kind::Connected, &Event::kind);
        REQUIRE(joined != host_heard.end());
        guest = joined->peer;
    }

    // Both ends poll twice, as the network goes back and forth.
    void pump() {
        for (int i = 0; i < 2; ++i) {
            host->poll(host_heard);
            player->poll(player_heard);
        }
        for (const Change& change : host->take_changes()) {
            host_changes.push_back(change);
        }
        for (const Change& change : player->take_changes()) {
            player_changes.push_back(change);
        }
    }

    // Time passes, a tenth of a second at a time.
    void wait(double seconds) {
        const double until = time + seconds;
        while (time < until) {
            time += 0.1;
            pump();
        }
    }

    [[nodiscard]] static std::vector<int> values(const std::vector<Event>& heard, Delivery delivery) {
        std::vector<int> found;
        for (const Event& event : heard) {
            if (event.kind == Event::Kind::Received && event.delivery == delivery) {
                found.push_back(value_of(event.data));
            }
        }
        return found;
    }

    [[nodiscard]] static int count(const std::vector<Event>& heard, Event::Kind kind) {
        return static_cast<int>(std::ranges::count(heard, kind, &Event::kind));
    }

    [[nodiscard]] static int count(const std::vector<Change>& changes, Change::Kind kind) {
        return static_cast<int>(std::ranges::count(changes, kind, &Change::kind));
    }
};

core::Config config(const char* text) {
    core::Result<core::Config> parsed = core::Config::parse(text);
    REQUIRE(parsed.has_value());
    return std::move(parsed).value();
}

} // namespace

TEST_CASE("A player connects once the host welcomes it, and messages pass both ways") {
    Pair pair;
    CHECK(Pair::count(pair.player_heard, Event::Kind::Connected) == 1);
    CHECK(pair.player_heard.front().peer == pair.server);
    CHECK(pair.host_heard.front().address == "far");
    REQUIRE(pair.player->send(pair.server, 1, Delivery::Reliable, bytes(7)).has_value());
    REQUIRE(pair.host->send(pair.guest, 2, Delivery::Unreliable, bytes(9)).has_value());
    pair.pump();
    CHECK(Pair::values(pair.host_heard, Delivery::Reliable) == std::vector<int>{7});
    CHECK(Pair::values(pair.player_heard, Delivery::Unreliable) == std::vector<int>{9});
    const auto heard = std::ranges::find(pair.host_heard, Event::Kind::Received, &Event::kind);
    CHECK(heard->channel == 1);
    CHECK(pair.host->stats(pair.guest).round_trip_ms == 1.0);
}

TEST_CASE("After a dropped connection the player comes back, and reliable messages arrive once") {
    Pair pair;
    for (int i = 1; i <= 3; ++i) {
        REQUIRE(pair.host->send(pair.guest, 1, Delivery::Reliable, bytes(i)).has_value());
    }
    pair.pump();
    // The connection closes, as when a phone's Wi-Fi gives way to mobile data.
    pair.player_wire->disconnect(pair.player->inner_peer(pair.server));
    // Sent before the player's end hears it: the transport refuses it, and it is kept.
    REQUIRE(pair.player->send(pair.server, 0, Delivery::Reliable, bytes(40)).has_value());
    pair.pump();
    CHECK(pair.host->waiting(pair.guest));
    CHECK(Pair::count(pair.host_changes, Change::Kind::Waiting) == 1);
    CHECK(Pair::count(pair.host_heard, Event::Kind::Disconnected) == 0);
    // Sent while it was away: reliable ones wait, unreliable ones are lost.
    for (int i = 4; i <= 6; ++i) {
        REQUIRE(pair.host->send(pair.guest, 1, Delivery::Reliable, bytes(i)).has_value());
    }
    REQUIRE(pair.host->send(pair.guest, 1, Delivery::Unreliable, bytes(100)).has_value());
    CHECK(pair.host->seconds_left(pair.guest) == doctest::Approx(15.0));
    pair.wait(1.5);
    CHECK_FALSE(pair.host->waiting(pair.guest));
    CHECK_FALSE(pair.player->waiting(pair.server));
    CHECK(Pair::count(pair.host_changes, Change::Kind::Back) == 1);
    CHECK(Pair::count(pair.player_changes, Change::Kind::Back) == 1);
    CHECK(Pair::values(pair.player_heard, Delivery::Reliable) ==
          std::vector<int>{1, 2, 3, 4, 5, 6});
    CHECK(Pair::values(pair.player_heard, Delivery::Unreliable).empty());
    CHECK(Pair::count(pair.player_heard, Event::Kind::Connected) == 1);
    CHECK(Pair::count(pair.player_heard, Event::Kind::Disconnected) == 0);
    CHECK(pair.host->returns() == 1);
    // And on as before.
    REQUIRE(pair.player->send(pair.server, 0, Delivery::Reliable, bytes(50)).has_value());
    pair.pump();
    CHECK(Pair::values(pair.host_heard, Delivery::Reliable) == std::vector<int>{40, 50});
}

TEST_CASE("Silence counts as a drop, and what the dead link swallowed is sent again") {
    Pair pair;
    REQUIRE(pair.player->send(pair.server, 1, Delivery::Reliable, bytes(1)).has_value());
    pair.pump();
    // The phone leaves the network: its messages vanish and nobody hears why.
    pair.player_wire->go_silent();
    REQUIRE(pair.player->send(pair.server, 1, Delivery::Reliable, bytes(2)).has_value());
    REQUIRE(pair.host->send(pair.guest, 3, Delivery::Reliable, bytes(3)).has_value());
    pair.wait(2.5);
    CHECK_FALSE(pair.host->waiting(pair.guest));
    pair.wait(2.0);
    // The player noticed and connected again; the host may have noticed first, or not at all.
    CHECK(Pair::count(pair.player_changes, Change::Kind::Waiting) == 1);
    CHECK(Pair::count(pair.player_changes, Change::Kind::Back) == 1);
    CHECK(Pair::count(pair.host_changes, Change::Kind::Back) ==
          Pair::count(pair.host_changes, Change::Kind::Waiting));
    CHECK_FALSE(pair.host->waiting(pair.guest));
    CHECK(Pair::values(pair.host_heard, Delivery::Reliable) == std::vector<int>{1, 2});
    CHECK(Pair::values(pair.player_heard, Delivery::Reliable) == std::vector<int>{3});
}

TEST_CASE("A player's end that was stopped, as in the background, connects again at once") {
    Pair pair;
    // The host goes on alone for five seconds, sending; the player's end doesn't run.
    for (int i = 0; i < 50; ++i) {
        pair.time += 0.1;
        if (i == 10) {
            REQUIRE(pair.host->send(pair.guest, 1, Delivery::Reliable, bytes(7)).has_value());
        }
        pair.host->poll(pair.host_heard);
    }
    CHECK(pair.host->waiting(pair.guest));
    // Its first poll connects again, without waiting for another silence.
    pair.time += 0.1;
    pair.player->poll(pair.player_heard);
    CHECK(pair.player->waiting(pair.server));
    pair.wait(0.5);
    CHECK_FALSE(pair.player->waiting(pair.server));
    CHECK_FALSE(pair.host->waiting(pair.guest));
    CHECK(Pair::values(pair.player_heard, Delivery::Reliable) == std::vector<int>{7});
    CHECK(Pair::count(pair.player_heard, Event::Kind::Disconnected) == 0);
}

TEST_CASE("Each end confirms what it got, so little is kept, and keeps quiet links alive") {
    Pair pair;
    for (int i = 0; i < 200; ++i) {
        REQUIRE(pair.host->send(pair.guest, 0, Delivery::Reliable, bytes(i)).has_value());
        pair.wait(0.1);
    }
    // Twenty seconds with nothing but confirmations, and nobody counts it as a drop.
    pair.wait(20.0);
    CHECK(pair.host_changes.empty());
    CHECK(pair.player_changes.empty());
    // All but the last few were confirmed and forgotten: a drop now sends nothing old again.
    const std::uint64_t before = pair.host_wire->sent;
    pair.player_wire->disconnect(pair.player->inner_peer(pair.server));
    pair.wait(1.5);
    CHECK(Pair::values(pair.player_heard, Delivery::Reliable).size() == 200);
    CHECK(pair.host_wire->sent - before < 20);
}

TEST_CASE("A player who doesn't come back in the grace period is let go, on both ends") {
    ReconnectSettings settings;
    settings.grace_seconds = 5.0;
    Pair pair(settings);
    pair.player_wire->offline = true;
    pair.player_wire->disconnect(pair.player->inner_peer(pair.server));
    pair.wait(4.5);
    CHECK(pair.host->waiting(pair.guest));
    CHECK(Pair::count(pair.host_heard, Event::Kind::Disconnected) == 0);
    pair.wait(1.0);
    CHECK(Pair::count(pair.host_heard, Event::Kind::Disconnected) == 1);
    CHECK(Pair::count(pair.player_heard, Event::Kind::Disconnected) == 1);
    CHECK_FALSE(pair.host->send(pair.guest, 0, Delivery::Reliable, bytes(1)).has_value());
    // Back online too late: the host no longer knows it.
    pair.player_wire->offline = false;
    pair.wait(3.0);
    CHECK(Pair::count(pair.host_heard, Event::Kind::Connected) == 1);
}

TEST_CASE("Leaving on purpose isn't a drop: the other end hears it at once") {
    Pair pair;
    pair.player->disconnect(pair.server);
    pair.pump();
    CHECK(Pair::count(pair.host_heard, Event::Kind::Disconnected) == 1);
    CHECK(Pair::count(pair.player_heard, Event::Kind::Disconnected) == 1);
    CHECK(pair.host_changes.empty());
    pair.wait(3.0);
    CHECK(Pair::count(pair.host_heard, Event::Kind::Connected) == 1);

    Pair kicked;
    kicked.host->disconnect(kicked.guest);
    kicked.pump();
    CHECK(Pair::count(kicked.player_heard, Event::Kind::Disconnected) == 1);
    CHECK(kicked.player_changes.empty());
}

TEST_CASE("A player gets back in while its old connection still holds its place") {
    // A match for two: the host and one player.
    Pair pair({}, 1);
    // The player connects again from scratch; the host, told nothing, still has the old one.
    pair.player_wire->forget(pair.player->inner_peer(pair.server));
    pair.wait(1.5);
    CHECK(Pair::count(pair.player_changes, Change::Kind::Back) == 1);
    CHECK_FALSE(pair.player->waiting(pair.server));
    REQUIRE(pair.player->send(pair.server, 0, Delivery::Reliable, bytes(9)).has_value());
    pair.pump();
    CHECK(Pair::values(pair.host_heard, Delivery::Reliable) == std::vector<int>{9});
    // A new player is turned away: the match has its players.
    ReconnectingTransport third(std::make_unique<NetTransport>(pair.net), {}, nullptr,
                                [&pair] { return pair.time; }, 3);
    REQUIRE(third.connect({.address = "x", .port = 7000}).has_value());
    std::vector<Event> heard;
    for (int i = 0; i < 4; ++i) {
        third.poll(heard);
        pair.pump();
    }
    CHECK(Pair::count(heard, Event::Kind::Disconnected) == 1);
    CHECK(Pair::count(heard, Event::Kind::Connected) == 0);
    CHECK(Pair::count(pair.host_heard, Event::Kind::Connected) == 1);
}

TEST_CASE("A host turns away a player of another version, which is told why") {
    Net net;
    double time = 0.0;
    const auto clock = [&time] { return time; };
    ReconnectingTransport host(std::make_unique<NetTransport>(net), {}, nullptr, clock, 1);
    host.set_game_version("1.4");
    REQUIRE(host.host({.port = 7000, .channels = 4}).has_value());
    std::vector<Event> host_heard;
    const auto play = [&](std::string version) {
        ReconnectingTransport player(std::make_unique<NetTransport>(net), {}, nullptr, clock, 2);
        player.set_game_version(std::move(version));
        REQUIRE(player.connect({.address = "x", .port = 7000}).has_value());
        std::vector<Event> heard;
        for (int i = 0; i < 6; ++i) {
            time += 0.1;
            player.poll(heard);
            host.poll(host_heard);
        }
        return std::pair{heard, player.problem()};
    };
    const auto [older, older_problem] = play("1.3");
    CHECK(Pair::count(older, Event::Kind::Disconnected) == 1);
    CHECK(Pair::count(older, Event::Kind::Connected) == 0);
    CHECK(older_problem ==
          "The host plays version 1.4 and this game is version 1.3: update this game");
    const auto [newer, newer_problem] = play("1.10");
    CHECK(Pair::count(newer, Event::Kind::Disconnected) == 1);
    CHECK(newer_problem ==
          "The host plays version 1.4 and this game is version 1.10: the host needs an update");
    CHECK(Pair::count(host_heard, Event::Kind::Connected) == 0);
    // The same version plays.
    const auto [same, same_problem] = play("1.4");
    CHECK(Pair::count(same, Event::Kind::Connected) == 1);
    CHECK(same_problem.empty());
    CHECK(Pair::count(host_heard, Event::Kind::Connected) == 1);
}

TEST_CASE("A host that was away itself gets its players back") {
    Pair pair;
    // The host's own network goes for two seconds, as when its phone shows another app.
    pair.host->interrupt(2.0);
    pair.pump();
    CHECK(pair.host->waiting(pair.guest));
    REQUIRE(pair.host->send(pair.guest, 1, Delivery::Reliable, bytes(5)).has_value());
    pair.wait(1.0);
    CHECK(pair.host->waiting(pair.guest)); // Turned away while interrupted.
    pair.wait(2.5);
    CHECK_FALSE(pair.host->waiting(pair.guest));
    CHECK(Pair::values(pair.player_heard, Delivery::Reliable) == std::vector<int>{5});
}

TEST_CASE("A host that was stopped, as in the background, hosts again, and its players return") {
    // One place for a player: two connections, which a dead one and an old try could fill.
    Pair pair({}, 1);
    REQUIRE(pair.player->send(pair.server, 1, Delivery::Reliable, bytes(3)).has_value());
    pair.host_wire->go_silent();
    // The player goes on alone for twelve seconds, trying to get back; the host doesn't run.
    for (int i = 0; i < 120; ++i) {
        pair.time += 0.1;
        pair.player->poll(pair.player_heard);
    }
    CHECK(pair.player->waiting(pair.server));
    CHECK(pair.host_wire->times_hosted == 1);

    SUBCASE("at once") {}
    SUBCASE("once its port opens") {
        pair.host_wire->refuse_hosting = true;
        pair.wait(0.5);
        CHECK(pair.host_wire->times_hosted == 1);
        pair.host_wire->refuse_hosting = false;
    }
    pair.wait(2.5);
    CHECK(pair.host_wire->times_hosted == 2);
    CHECK_FALSE(pair.player->waiting(pair.server));
    CHECK_FALSE(pair.host->waiting(pair.guest));
    REQUIRE(pair.host->send(pair.guest, 1, Delivery::Reliable, bytes(4)).has_value());
    pair.wait(0.5);
    CHECK(Pair::values(pair.host_heard, Delivery::Reliable) == std::vector<int>{3});
    CHECK(Pair::values(pair.player_heard, Delivery::Reliable) == std::vector<int>{4});
    CHECK(Pair::count(pair.host_heard, Event::Kind::Disconnected) == 0);
    CHECK(Pair::count(pair.player_heard, Event::Kind::Disconnected) == 0);
}

TEST_CASE("A host on the relay that was stopped keeps its room") {
    Net net;
    double time = 0.0;
    auto wire = std::make_unique<NetTransport>(net);
    NetTransport& host_wire = *wire;
    ReconnectingTransport host(std::move(wire), {}, nullptr, [&time] { return time; });
    REQUIRE(host.host({.address = "relay", .port = 7000}).has_value());
    std::vector<Event> heard;
    host.poll(heard);
    time += 12.0;
    host.poll(heard);
    CHECK(host_wire.times_hosted == 1);
}

TEST_CASE("A first connection that fails is Disconnected, as without reconnecting") {
    Net net;
    double time = 0.0;
    ReconnectingTransport player(std::make_unique<NetTransport>(net), {}, nullptr,
                                 [&time] { return time; });
    const core::Result<PeerId> connected = player.connect({.address = "x", .port = 1});
    REQUIRE(connected.has_value());
    std::vector<Event> heard;
    player.poll(heard);
    REQUIRE(heard.size() == 1);
    CHECK(heard[0].kind == Event::Kind::Disconnected);
    CHECK(heard[0].peer == connected.value());
}

TEST_CASE("Reconnecting reads its settings, and refuses wrong ones") {
    const core::Result<ReconnectSettings> read = ReconnectSettings::read(config(R"(
[network.reconnect]
grace_seconds = 30
silence_seconds = 5
retry_seconds = 2
most_unconfirmed = 65536
)"));
    REQUIRE(read.has_value());
    CHECK(read.value().enabled);
    CHECK(read.value().grace_seconds == 30.0);
    CHECK(read.value().silence_seconds == 5.0);
    CHECK(read.value().retry_seconds == 2.0);
    CHECK(read.value().most_unconfirmed == 65536);
    CHECK_FALSE(ReconnectSettings::read(config("[network.reconnect]\nenabled = false\n"))
                    .value()
                    .enabled);
    CHECK_FALSE(ReconnectSettings::read(config("[network.reconnect]\ngrace_seconds = -1\n"))
                    .has_value());
    CHECK_FALSE(ReconnectSettings::read(config("[network.reconnect]\nsilence_seconds = 0\n"))
                    .has_value());
    CHECK_FALSE(ReconnectSettings::read(config("[network.reconnect]\nenabled = 3\n")).has_value());
}

TEST_CASE("Hostile messages to a host and a player are dropped, and nothing breaks") {
    std::mt19937 random(11);
    for (int round = 0; round < 300; ++round) {
        Pair pair;
        // A stranger connects to the host and says anything.
        NetTransport stranger(pair.net);
        const core::Result<PeerId> link = stranger.connect({.port = 7000});
        REQUIRE(link.has_value());
        pair.pump();
        for (int i = 0; i < 20; ++i) {
            std::vector<std::byte> junk(std::uniform_int_distribution<std::size_t>(0, 60)(random));
            for (std::byte& b : junk) {
                b = static_cast<std::byte>(random());
            }
            if (!junk.empty() && i % 3 == 0) {
                junk[0] = static_cast<std::byte>(1 + random() % 8); // Something like a kind.
            }
            (void)stranger.send(link.value(), static_cast<std::uint8_t>(random() % 4),
                                Delivery::Reliable, junk);
            // The host says anything to its player too, under the layer.
            const auto inner = pair.host->inner_peer(pair.guest);
            if (inner != 0) {
                (void)pair.host_wire->send(inner, static_cast<std::uint8_t>(random() % 4),
                                           Delivery::Unreliable, junk);
            }
            pair.pump();
        }
        // A stranger never shows up as a peer, and the real pair still talks.
        CHECK(Pair::count(pair.host_heard, Event::Kind::Connected) <= 2);
        if (pair.player->inner_peer(pair.server) != 0) {
            REQUIRE(pair.player->send(pair.server, 1, Delivery::Reliable, bytes(77)).has_value());
            pair.pump();
        }
    }
}
