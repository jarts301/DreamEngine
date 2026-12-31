#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "net_transport/tests/transport_checks.h"

#include <doctest/doctest.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_transport_enet(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::net_transport;

namespace {

std::unique_ptr<TransportBackend> make() {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_net_transport_enet(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<TransportBackend>(std::vector<std::string>{"enet"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

} // namespace

// On 127.0.0.1 alone, so Windows asks no one to let the ports through its firewall.
TEST_CASE("The ENet transport does what every transport does") {
    checks::run(&make, 40310);
}

TEST_CASE("Messages report how they were sent") {
    PeerId to_host = 0;
    checks::Pair pair = checks::connected(&make, 40320, to_host);
    REQUIRE(pair.guest->send(to_host, 0, Delivery::Reliable, checks::bytes({1})).has_value());
    REQUIRE(pair.guest->send(to_host, 1, Delivery::Unreliable, checks::bytes({2})).has_value());
    REQUIRE(pair.pump([&] { return checks::count(pair.host_heard, Event::Kind::Received) == 2; }));
    for (const Event& event : pair.host_heard) {
        if (event.kind == Event::Kind::Received) {
            CHECK(event.delivery ==
                  (event.channel == 0 ? Delivery::Reliable : Delivery::Unreliable));
        }
    }
    CHECK(pair.guest->stats(to_host).round_trip_ms >= 0.0);
}

TEST_CASE("What is sent right before closing arrives, before Disconnected") {
    PeerId to_host = 0;
    checks::Pair pair = checks::connected(&make, 40325, to_host);
    // As another program would be: it goes on while this end closes, and reads what came every few
    // milliseconds, so the message and the end of the connection come together.
    std::thread host([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline &&
               checks::count(pair.host_heard, Event::Kind::Disconnected) == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            pair.host->poll(pair.host_heard);
        }
    });
    CHECK(pair.guest->send(to_host, 0, Delivery::Reliable, checks::bytes({9})).has_value());
    pair.guest->close();
    host.join();
    REQUIRE(checks::count(pair.host_heard, Event::Kind::Received) == 1);
    CHECK(pair.host_heard[pair.host_heard.size() - 2].data == checks::bytes({9}));
    CHECK(pair.host_heard.back().kind == Event::Kind::Disconnected);
}

TEST_CASE("Closing doesn't wait long for an end that doesn't answer") {
    PeerId to_host = 0;
    checks::Pair pair = checks::connected(&make, 40328, to_host);
    CHECK(pair.guest->send(to_host, 0, Delivery::Reliable, checks::bytes({9})).has_value());
    const auto start = std::chrono::steady_clock::now();
    pair.guest->close();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

TEST_CASE("An address the network doesn't know is refused") {
    const std::unique_ptr<TransportBackend> transport = make();
    CHECK_FALSE(transport->connect(ConnectDesc{.address = "no.such.host.invalid", .port = 40330})
                    .has_value());
    CHECK_FALSE(transport->host(HostDesc{.address = "not an address", .port = 40330}).has_value());
}

namespace {

// A host on `host_address` and a guest connecting to `guest_address`, which exchange a message.
void check_reaches(const std::string& host_address, const std::string& guest_address,
                   std::uint16_t port) {
    checks::Pair pair{.host = make(), .guest = make()};
    REQUIRE(pair.host->host(HostDesc{.address = host_address, .port = port}).has_value());
    const core::Result<PeerId> peer =
        pair.guest->connect(ConnectDesc{.address = guest_address, .port = port});
    REQUIRE(peer.has_value());
    REQUIRE(pair.pump([&] {
        return checks::count(pair.host_heard, Event::Kind::Connected) == 1 &&
               checks::count(pair.guest_heard, Event::Kind::Connected) == 1;
    }));
    REQUIRE(pair.guest->send(peer.value(), 0, Delivery::Reliable, checks::bytes({7})).has_value());
    REQUIRE(pair.pump(
        [&] { return checks::count(pair.host_heard, Event::Kind::Received) == 1; }));
}

} // namespace

// ENet gives the place of a try that never connected to the next one: giving up the old try again,
// as the encryption does when its time runs out, must leave the new connection alone.
TEST_CASE("A try given up before it connected is Disconnected, and its number leads nowhere") {
    checks::Pair pair{.host = make(), .guest = make()};
    const core::Result<PeerId> given_up =
        pair.guest->connect(ConnectDesc{.address = "127.0.0.1", .port = 40391});
    REQUIRE(given_up.has_value());
    pair.guest->disconnect(given_up.value());
    REQUIRE(pair.host->host(HostDesc{.address = "127.0.0.1", .port = 40390}).has_value());
    const core::Result<PeerId> peer =
        pair.guest->connect(ConnectDesc{.address = "127.0.0.1", .port = 40390});
    REQUIRE(peer.has_value());
    REQUIRE(pair.pump([&] {
        return checks::count(pair.guest_heard, Event::Kind::Connected) == 1 &&
               checks::count(pair.guest_heard, Event::Kind::Disconnected) == 1;
    }));
    pair.guest->disconnect(given_up.value());
    REQUIRE(pair.guest->send(peer.value(), 0, Delivery::Reliable, checks::bytes({7})).has_value());
    REQUIRE(pair.pump(
        [&] { return checks::count(pair.host_heard, Event::Kind::Received) == 1; }));
    CHECK(checks::count(pair.guest_heard, Event::Kind::Disconnected) == 1);
    CHECK(checks::count(pair.host_heard, Event::Kind::Disconnected) == 0);
}

// Apple reviews iPhone games on an IPv6-only network (ADR 0125).
TEST_CASE("A host on IPv6 takes guests over IPv6") {
    check_reaches("::1", "::1", 40340);
}

// localhost names ::1 and 127.0.0.1: IPv4 is taken where there is IPv4, so a server whose IPv6
// isn't forwarded is still reached.
TEST_CASE("A name with both kinds of address reaches a host on IPv4") {
    check_reaches("127.0.0.1", "localhost", 40345);
}

TEST_CASE("An IPv4 end can't reach an IPv6 address, and says so") {
    const std::unique_ptr<TransportBackend> transport = make();
    REQUIRE(transport->host(HostDesc{.address = "127.0.0.1", .port = 40350}).has_value());
    const core::Result<PeerId> peer = transport->connect(ConnectDesc{.address = "::1", .port = 40351});
    REQUIRE_FALSE(peer.has_value());
    CHECK(peer.error().message.find("IPv6") != std::string::npos);
}

// Hosting on every network opens the firewall's question on Windows, so only elsewhere.
#if !defined(_WIN32)
TEST_CASE("A host on every network takes guests over IPv4 and IPv6 at once") {
    checks::Pair pair{.host = make(), .guest = make()};
    const std::unique_ptr<TransportBackend> second_guest = make();
    std::vector<Event> second_heard;
    REQUIRE(pair.host->host(HostDesc{.address = "", .port = 40360}).has_value());
    REQUIRE(pair.guest->connect(ConnectDesc{.address = "127.0.0.1", .port = 40360}).has_value());
    REQUIRE(second_guest->connect(ConnectDesc{.address = "::1", .port = 40360}).has_value());
    REQUIRE(pair.pump([&] {
        second_guest->poll(second_heard);
        return checks::count(pair.host_heard, Event::Kind::Connected) == 2 &&
               checks::count(pair.guest_heard, Event::Kind::Connected) == 1 &&
               checks::count(second_heard, Event::Kind::Connected) == 1;
    }));
}

TEST_CASE("A search finds a host on every network, by its IPv4 address") {
    checks::Pair pair{.host = make(), .guest = make()};
    REQUIRE(pair.host->host(HostDesc{.address = "", .port = 40370, .game = "check"}).has_value());
    REQUIRE(pair.guest->search(SearchDesc{.port = 40370, .game = "check"}).has_value());
    REQUIRE(pair.pump([&] {
        return std::ranges::any_of(pair.guest_heard, [](const Event& event) {
            return event.kind == Event::Kind::Found && event.address == "127.0.0.1" &&
                   event.port == 40370;
        });
    }));
}
#endif

// On Linux every 127.x.x.x address is this machine's: a guest joining 127.0.0.2 sends from
// 127.0.0.1, so a host on every network would answer from 127.0.0.1, the address its routes send
// by, and the guest, which ignores answers from an address it didn't connect to, would never join.
// So it answers from the address it was reached at, as a machine on Wi-Fi and Ethernet must
// (ADR 0127).
#if defined(__linux__)
TEST_CASE("A host on every network answers from the address a guest reached") {
    check_reaches("", "127.0.0.2", 40380);
}
#endif
