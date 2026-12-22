// The relay, a server on the internet that anyone can write to, and the tickets it checks.
#include "fuzz.h"

#include "dream/runtime/network.h"
#include "dream/runtime/relay.h"

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const core::Config config =
        core::Config::parse("[network.limits]\nmessages_per_second = 0\nbytes_per_second = 0\n"
                            "[network.connections]\nattempts_per_minute = 0\n"
                            "[network.reconnect]\nenabled = false\n")
            .value();
    static_cast<void>(runtime::relay::check_ticket(
        fuzz::as_text(std::as_bytes(std::span(data, size))), "secret", 0));

    std::vector<net_transport::Event> inbox;
    runtime::Network network;
    if (!network.initialize(config, std::make_unique<fuzz::HostileTransport>(inbox)).has_value() ||
        !network.host({.port = 1, .max_peers = 64, .channels = 16}).has_value()) {
        std::abort();
    }
    // Without a secret it asks for no ticket, which these bytes couldn't sign.
    double now = 0.0;
    runtime::RelayServer relay(network, {.max_rooms = 4, .max_guests = 2}, [&] { return now; });
    fuzz::Input input(data, size);
    for (int step = 0; step < 64 && !input.empty(); ++step) {
        inbox.push_back(fuzz::next_event(input));
        network.update();
        relay.update();
        now += 0.5;
    }
    return 0;
}
