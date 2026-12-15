#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "net_transport/tests/transport_checks.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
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

TEST_CASE("An address the network doesn't know is refused") {
    const std::unique_ptr<TransportBackend> transport = make();
    CHECK_FALSE(transport->connect(ConnectDesc{.address = "no.such.host.invalid", .port = 40330})
                    .has_value());
    CHECK_FALSE(transport->host(HostDesc{.address = "not an address", .port = 40330}).has_value());
}
