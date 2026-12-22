// The host's world as a guest reads it, and guests' inputs as the host does (ADR 0115).
#include "fuzz.h"

#include "dream/net_replication/net_replication.h"
#include "dream/runtime/network.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/world.h"

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_replication_snapshot(core::ModuleRegistry& registry);
}

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const core::Config config =
        core::Config::parse("[network.limits]\nmessages_per_second = 0\nbytes_per_second = 0\n"
                            "[network.connections]\nattempts_per_minute = 0\n"
                            "[network.reconnect]\nenabled = false\n"
                            "[replication]\nsend_rate = 60\ndelay_ms = 0\n")
            .value();
    fuzz::Input input(data, size);
    const bool hosting = input.u8() % 2 == 0;
    std::vector<net_transport::Event> inbox;
    runtime::Network network;
    runtime::Replication replication;
    if (!network.initialize(config, std::make_unique<fuzz::HostileTransport>(inbox)).has_value() ||
        !replication
             .initialize(config,
                         fuzz::make_module<net_replication::ReplicationBackend>(
                             modules::register_net_replication_snapshot, "snapshot"),
                         network)
             .has_value()) {
        std::abort();
    }
    runtime::World world;
    if (hosting) {
        static_cast<void>(network.host({.port = 1}));
        replication.start_host(60);
        world.registry().emplace<runtime::Replicated>(world.create_entity());
    } else {
        static_cast<void>(network.connect({.address = "host", .port = 1}));
        replication.start_guest(1);
    }
    // Every message is one of peer 1's on the world's channel: the rest is network_fuzzer's.
    inbox.push_back({.kind = net_transport::Event::Kind::Connected, .peer = 1});
    for (int step = 0; step < 64 && !input.empty(); ++step) {
        const std::span<const std::byte> message = input.message();
        inbox.push_back({.kind = net_transport::Event::Kind::Received,
                         .peer = 1,
                         .channel = runtime::Replication::k_channel,
                         .delivery = net_transport::Delivery::Unreliable,
                         .data = {message.begin(), message.end()}});
        network.update();
        replication.update(world, 1.0 / 60.0);
        if (hosting) {
            replication.host_apply_inputs(world);
            replication.host_send_state(world);
        } else {
            replication.guest_step(world, {});
        }
    }
    return 0;
}
