#include "dream/core/config.h"
#include "dream/runtime/connection_gate.h"
#include "dream/runtime/network.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <set>
#include <span>
#include <string>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using runtime::ConnectionGate;
using runtime::ConnectionLimits;

namespace {

// A host's transport whose players the test makes up: each arrives from an address of its own.
class Script final : public TransportBackend {
public:
    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        const PeerId peer = next++;
        inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = peer, .address = "host"});
        return peer;
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId /*peer*/, std::uint8_t /*channel*/, Delivery /*delivery*/,
                            std::span<const std::byte> /*data*/) override {
        return {};
    }
    // Its Disconnected comes when the test says, with gone().
    void disconnect(PeerId peer) override {
        disconnected.insert(peer);
    }
    void poll(std::vector<Event>& events) override {
        events.insert(events.end(), inbox.begin(), inbox.end());
        inbox.clear();
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 27015;
    }
    void close() override {}

    // A player connects from `address`.
    PeerId arrive(const std::string& address) {
        const PeerId peer = next++;
        inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = peer, .address = address});
        return peer;
    }
    void gone(PeerId peer) {
        inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
    }
    void say(PeerId peer) {
        inbox.push_back(Event{.kind = Event::Kind::Received, .peer = peer, .data = {std::byte{1}}});
    }

    PeerId next = 1;
    std::vector<Event> inbox;
    std::set<PeerId> disconnected;
};

struct Gate {
    explicit Gate(ConnectionLimits limits) {
        auto owned = std::make_unique<Script>();
        script = owned.get();
        gate =
            std::make_unique<ConnectionGate>(std::move(owned), limits, [this] { return seconds; });
    }

    std::vector<Event> poll() {
        std::vector<Event> events;
        gate->poll(events);
        return events;
    }

    double seconds = 0.0;
    Script* script = nullptr;
    std::unique_ptr<ConnectionGate> gate;
};

std::size_t count(const std::vector<Event>& events, Event::Kind kind) {
    std::size_t found = 0;
    for (const Event& event : events) {
        found += event.kind == kind ? 1 : 0;
    }
    return found;
}

} // namespace

TEST_CASE("A host takes only so many connections a minute from one address") {
    Gate gate(ConnectionLimits{.attempts_per_minute = 3, .handshakes = 0, .handshake_seconds = 0});
    std::vector<PeerId> peers;
    for (int i = 0; i < 5; ++i) {
        peers.push_back(gate.script->arrive("203.0.113.7"));
    }
    const PeerId other = gate.script->arrive("198.51.100.2");
    std::vector<Event> events = gate.poll();
    // Three from the first address and the other's: the rest never reach the game.
    CHECK(count(events, Event::Kind::Connected) == 4);
    CHECK(gate.gate->turned_away() == 2);
    CHECK(gate.script->disconnected == std::set<PeerId>{peers[3], peers[4]});
    // Anything they sent before they went, and their Disconnected, stay below.
    gate.script->say(peers[3]);
    gate.script->gone(peers[3]);
    gate.script->gone(peers[4]);
    events = gate.poll();
    CHECK(events.empty());
    CHECK(gate.script->disconnected.count(other) == 0);

    // A minute's worth comes back with time: one more after 20 seconds.
    gate.seconds = 20.0;
    gate.script->arrive("203.0.113.7");
    gate.script->arrive("203.0.113.7");
    events = gate.poll();
    CHECK(count(events, Event::Kind::Connected) == 1);
    CHECK(gate.gate->turned_away() == 3);
}

TEST_CASE("A host takes only so many players connecting at once, and drops the slow ones") {
    Gate gate(ConnectionLimits{.attempts_per_minute = 0, .handshakes = 2, .handshake_seconds = 10});
    const PeerId first = gate.script->arrive("a");
    const PeerId second = gate.script->arrive("b");
    const PeerId third = gate.script->arrive("c");
    std::vector<Event> events = gate.poll();
    CHECK(count(events, Event::Kind::Connected) == 2);
    CHECK(gate.gate->handshaking() == 2);
    CHECK(gate.script->disconnected.contains(third));

    // One finishes connecting, which makes room for another.
    gate.gate->admit(first);
    const PeerId fourth = gate.script->arrive("d");
    events = gate.poll();
    CHECK(count(events, Event::Kind::Connected) == 1);
    CHECK(gate.gate->handshaking() == 2);

    // The two that never finish are dropped after 10 seconds, and the layers above hear it.
    gate.seconds = 10.5;
    events = gate.poll();
    CHECK(count(events, Event::Kind::Disconnected) == 2);
    CHECK(gate.gate->timed_out() == 2);
    CHECK(gate.script->disconnected.contains(second));
    CHECK(gate.script->disconnected.contains(fourth));
    CHECK_FALSE(gate.script->disconnected.contains(first));
    // The transport's own Disconnected for them stays below: they were reported once.
    gate.script->gone(second);
    gate.script->gone(fourth);
    events = gate.poll();
    CHECK(events.empty());
    CHECK(gate.gate->handshaking() == 0);
}

TEST_CASE("Connections a program opens itself are never limited") {
    Gate gate(ConnectionLimits{.attempts_per_minute = 1, .handshakes = 1, .handshake_seconds = 1});
    for (int i = 0; i < 3; ++i) {
        REQUIRE(gate.gate->connect(ConnectDesc{.address = "host", .port = 27015}).has_value());
    }
    gate.seconds = 5.0;
    const std::vector<Event> events = gate.poll();
    CHECK(count(events, Event::Kind::Connected) == 3);
    CHECK(count(events, Event::Kind::Disconnected) == 0);
    CHECK(gate.gate->turned_away() == 0);
}

TEST_CASE("An IPv6 network counts as one address") {
    Gate gate(ConnectionLimits{.attempts_per_minute = 2, .handshakes = 0, .handshake_seconds = 0});
    // One home network's addresses share their first 64 bits, however they're written.
    gate.script->arrive("2001:db8:5:7::1");
    gate.script->arrive("2001:db8:5:7:abcd::2");
    gate.script->arrive("2001:0db8:0005:0007:ffff:1:2:3");
    gate.script->arrive("2001:db8:5:8::1");
    const std::vector<Event> events = gate.poll();
    CHECK(count(events, Event::Kind::Connected) == 3);
    CHECK(gate.gate->turned_away() == 1);
}

TEST_CASE("Connection limits come from [network.connections]") {
    const core::Result<ConnectionLimits> limits = ConnectionLimits::read(
        core::Config::parse("[network.connections]\nattempts_per_minute = 600\nhandshakes = 256\n")
            .value());
    REQUIRE(limits.has_value());
    CHECK(limits.value().attempts_per_minute == 600.0);
    CHECK(limits.value().handshakes == 256);
    CHECK(limits.value().handshake_seconds == 15.0);

    CHECK_FALSE(ConnectionLimits::read(
                    core::Config::parse("[network.connections]\nhandshake_seconds = -1\n").value())
                    .has_value());
}
