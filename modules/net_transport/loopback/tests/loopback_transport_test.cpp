#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "net_transport/tests/transport_checks.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_transport_loopback(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::net_transport;

namespace {

std::unique_ptr<TransportBackend> make() {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_net_transport_loopback(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<TransportBackend>(std::vector<std::string>{"loopback"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

} // namespace

TEST_CASE("The loopback transport does what every transport does") {
    checks::run(&make, 40100);
}

TEST_CASE("Connecting where no one hosts, or to a full host, is answered with Disconnected") {
    const std::unique_ptr<TransportBackend> host = make();
    const std::unique_ptr<TransportBackend> first = make();
    const std::unique_ptr<TransportBackend> second = make();
    std::vector<Event> heard;

    const core::Result<PeerId> nobody = first->connect(ConnectDesc{.port = 40200});
    REQUIRE(nobody.has_value());
    first->poll(heard);
    REQUIRE(heard.size() == 1);
    CHECK(heard[0].kind == Event::Kind::Disconnected);
    CHECK(heard[0].peer == nobody.value());

    REQUIRE(host->host(HostDesc{.port = 40200, .max_peers = 1}).has_value());
    REQUIRE(first->connect(ConnectDesc{.port = 40200}).has_value());
    const core::Result<PeerId> refused = second->connect(ConnectDesc{.port = 40200});
    REQUIRE(refused.has_value());
    heard.clear();
    second->poll(heard);
    REQUIRE(heard.size() == 1);
    CHECK(heard[0].kind == Event::Kind::Disconnected);
}

TEST_CASE("A host on port 0 is given a free one") {
    const std::unique_ptr<TransportBackend> a = make();
    const std::unique_ptr<TransportBackend> b = make();
    REQUIRE(a->host(HostDesc{}).has_value());
    REQUIRE(b->host(HostDesc{}).has_value());
    CHECK(a->port() != 0);
    CHECK(b->port() != 0);
    CHECK(a->port() != b->port());
}
