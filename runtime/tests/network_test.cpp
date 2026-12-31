#include "dream/core/config.h"
#include "dream/runtime/network.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using runtime::NetworkConditions;
using runtime::SimulatedTransport;

namespace {

// What the simulated transport sent, and what it will hear on its next poll.
struct Wire {
    struct Sent {
        PeerId peer = 0;
        Delivery delivery = Delivery::Reliable;
        std::vector<std::byte> data;
    };
    std::vector<Sent> sent;
    std::vector<Event> to_hear;
};

class FakeTransport final : public TransportBackend {
public:
    explicit FakeTransport(Wire& wire) : m_wire(wire) {}

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        return PeerId{1};
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId peer, std::uint8_t /*channel*/, Delivery delivery,
                            std::span<const std::byte> data) override {
        m_wire.sent.push_back({peer, delivery, {data.begin(), data.end()}});
        return {};
    }
    void disconnect(PeerId /*peer*/) override {}
    void poll(std::vector<Event>& events) override {
        for (Event& event : m_wire.to_hear) {
            events.push_back(std::move(event));
        }
        m_wire.to_hear.clear();
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return PeerStats{.round_trip_ms = 2.0};
    }
    std::uint16_t port() const override {
        return 0;
    }
    void close() override {}

private:
    Wire& m_wire;
};

std::vector<std::byte> number(int value) {
    return {static_cast<std::byte>(value & 0xff), static_cast<std::byte>(value >> 8)};
}

int number_of(const std::vector<std::byte>& data) {
    return static_cast<int>(data[0]) | (static_cast<int>(data[1]) << 8);
}

Event received(int value, Delivery delivery = Delivery::Reliable) {
    return Event{.kind = Event::Kind::Received, .peer = 1, .delivery = delivery, .data = number(value)};
}

struct Simulated {
    Wire wire;
    double time = 0.0;
    std::unique_ptr<SimulatedTransport> transport;
    std::vector<Event> heard;

    explicit Simulated(NetworkConditions conditions) {
        transport = std::make_unique<SimulatedTransport>(std::make_unique<FakeTransport>(wire),
                                                         conditions, 7, [this] { return time; });
        // Peer 1 connects at time 0, and is let in half the latency later.
        wire.to_hear.push_back(Event{.kind = Event::Kind::Connected, .peer = 1});
        transport->poll(heard);
    }

    void at(double milliseconds) {
        time = milliseconds;
        transport->poll(heard);
    }
};

} // namespace

TEST_CASE("A simulated network holds messages back by half the latency each way") {
    Simulated network(NetworkConditions{.latency_ms = 100.0});
    CHECK(network.heard.empty());
    network.at(49.0);
    CHECK(network.heard.empty());
    // Heard at 50, so let through at 100.
    network.wire.to_hear.push_back(received(6));
    network.at(50.0);
    REQUIRE(network.heard.size() == 1);
    CHECK(network.heard[0].kind == Event::Kind::Connected);

    // Sent at 50, so it reaches the transport at 100.
    REQUIRE(network.transport->send(1, 0, Delivery::Reliable, number(5)).has_value());
    network.at(99.0);
    CHECK(network.wire.sent.empty());
    CHECK(network.heard.size() == 1);
    network.at(100.0);
    REQUIRE(network.wire.sent.size() == 1);
    CHECK(number_of(network.wire.sent[0].data) == 5);
    REQUIRE(network.heard.size() == 2);
    CHECK(number_of(network.heard[1].data) == 6);
    CHECK(network.transport->stats(1).round_trip_ms == doctest::Approx(102.0));
}

TEST_CASE("Reliable messages keep their order through jitter and loss") {
    Simulated network(NetworkConditions{.latency_ms = 100.0, .jitter_ms = 40.0, .loss = 0.3});
    for (int i = 0; i < 200; ++i) {
        REQUIRE(network.transport->send(1, 0, Delivery::Reliable, number(i)).has_value());
        network.wire.to_hear.push_back(received(i));
        network.at(network.time + 1.0);
    }
    network.at(100000.0);
    REQUIRE(network.wire.sent.size() == 200);
    for (int i = 0; i < 200; ++i) {
        CHECK(number_of(network.wire.sent[static_cast<std::size_t>(i)].data) == i);
    }
    // The first is Connected.
    REQUIRE(network.heard.size() == 201);
    for (int i = 0; i < 200; ++i) {
        CHECK(number_of(network.heard[static_cast<std::size_t>(i) + 1].data) == i);
    }
}

TEST_CASE("Unreliable messages are lost as often as the loss says, each way") {
    Simulated network(NetworkConditions{.loss = 0.25});
    for (int i = 0; i < 2000; ++i) {
        REQUIRE(network.transport->send(1, 1, Delivery::Unreliable, number(i)).has_value());
        network.wire.to_hear.push_back(received(i, Delivery::Unreliable));
    }
    network.at(1.0);
    CHECK(network.wire.sent.size() > 1300);
    CHECK(network.wire.sent.size() < 1700);
    const auto heard = std::ranges::count_if(
        network.heard, [](const Event& event) { return event.kind == Event::Kind::Received; });
    CHECK(heard > 1300);
    CHECK(heard < 1700);
    CHECK(network.transport->dropped() == 4000 - network.wire.sent.size() -
                                              static_cast<std::size_t>(heard));
}

TEST_CASE("Nothing from a peer comes after it disconnects") {
    Simulated network(NetworkConditions{.latency_ms = 100.0, .loss = 0.5});
    network.at(50.0);
    network.heard.clear();
    for (int i = 0; i < 20; ++i) {
        network.wire.to_hear.push_back(received(i));
    }
    network.wire.to_hear.push_back(Event{.kind = Event::Kind::Disconnected, .peer = 1});
    network.at(60.0);
    network.at(100000.0);
    REQUIRE(network.heard.size() == 21);
    CHECK(network.heard.back().kind == Event::Kind::Disconnected);
    // And it can't be sent to.
    CHECK_FALSE(network.transport->send(1, 0, Delivery::Reliable, number(1)).has_value());
}

TEST_CASE("Closing sends what a simulated network still holds") {
    Simulated network(NetworkConditions{.latency_ms = 100.0});
    network.at(60.0);
    REQUIRE(network.transport->send(1, 0, Delivery::Reliable, number(5)).has_value());
    CHECK(network.wire.sent.empty());
    network.transport->close();
    REQUIRE(network.wire.sent.size() == 1);
    CHECK(number_of(network.wire.sent[0].data) == 5);
}

TEST_CASE("The network reads its simulated conditions, and refuses wrong ones") {
    const core::Config config =
        core::Config::parse("[network.simulate]\nlatency_ms = 150\njitter_ms = 20\nloss = 0.05\n")
            .value();
    const core::Result<NetworkConditions> conditions = runtime::Network::read_conditions(config);
    REQUIRE(conditions.has_value());
    CHECK(conditions.value().latency_ms == 150.0);
    CHECK(conditions.value().jitter_ms == 20.0);
    CHECK(conditions.value().loss == doctest::Approx(0.05));
    CHECK_FALSE(runtime::Network::read_conditions(
                    core::Config::parse("[network.simulate]\nloss = 1.5\n").value())
                    .has_value());
    CHECK_FALSE(runtime::Network::read_conditions(core::Config::parse("").value())
                    .value()
                    .any());
}

TEST_CASE("Without a backend the network has none, and says so") {
    runtime::Network network;
    CHECK_FALSE(network.available());
    CHECK_FALSE(network.host(HostDesc{}).has_value());
    network.update();
    CHECK(network.events().empty());

    Wire wire;
    REQUIRE(network
                .initialize(core::Config::parse("[network.reconnect]\nenabled = false\n").value(),
                            std::make_unique<FakeTransport>(wire))
                .has_value());
    CHECK(network.available());
    wire.to_hear.push_back(Event{.kind = Event::Kind::Connected, .peer = 1});
    network.update();
    REQUIRE(network.peers().size() == 1);
    network.send_to_all(0, Delivery::Reliable, number(3));
    CHECK(wire.sent.size() == 1);
    wire.to_hear.push_back(Event{.kind = Event::Kind::Disconnected, .peer = 1});
    network.update();
    CHECK(network.peers().empty());
}
