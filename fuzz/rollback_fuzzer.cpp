// The other player's messages in a rollback match (ADR 0120).
#include "fuzz.h"

#include "dream/net_rollback/net_rollback.h"

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_rollback_inputs(core::ModuleRegistry& registry);
}

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const auto rollback = fuzz::make_module<net_rollback::RollbackBackend>(
        modules::register_net_rollback_inputs, "inputs");
    rollback->start({.players = 2, .local = 0});
    fuzz::Input input(data, size);
    std::vector<net_rollback::Request> requests;
    std::vector<std::byte> message;
    for (int step = 0; step < 64 && !input.empty(); ++step) {
        rollback->read(1, input.message());
        if (rollback->can_advance()) {
            requests.clear();
            rollback->advance(std::as_bytes(std::span("i", 1)), requests);
            rollback->saved(rollback->frame(), 1);
        }
        rollback->write(1, message);
    }
    static_cast<void>(rollback->stats());
    return 0;
}
