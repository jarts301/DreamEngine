// No replication (ADR 0115): nothing is kept or sent, so a game can tell, and send its own
// messages or play alone.

#include "dream/core/module_registry.h"
#include "dream/net_replication/net_replication.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace net_replication;

class NullReplication final : public ReplicationBackend {
public:
    bool available() const override {
        return false;
    }
    void host_add_state(const WorldState& /*state*/, std::uint16_t /*tick_rate*/) override {}
    void host_write_state(std::uint32_t /*peer*/, std::vector<std::byte>& message) override {
        message.clear();
    }
    // Sends nothing, so leaves out everything a filter does.
    bool host_filters() const override {
        return true;
    }
    void host_write_filtered_state(std::uint32_t /*peer*/, const PeerFilter& /*filter*/,
                                   std::vector<std::byte>& message) override {
        message.clear();
    }
    void host_read(std::uint32_t /*peer*/, std::span<const std::byte> /*message*/,
                   std::vector<Input>& /*inputs*/) override {}
    void host_applied(std::uint32_t /*peer*/, std::uint32_t /*input_tick*/) override {}
    void host_remove_peer(std::uint32_t /*peer*/) override {}
    void host_restart() override {}
    bool guest_read(std::span<const std::byte> /*message*/) override {
        return false;
    }
    const GuestView* guest_view() const override {
        return nullptr;
    }
    bool guest_sample(double /*tick*/, Sample& /*sample*/) const override {
        return false;
    }
    void guest_write_input(const Input& /*input*/, std::vector<std::byte>& message) override {
        message.clear();
    }
    std::span<const Input> guest_pending_inputs() const override {
        return {};
    }
    void guest_restart() override {}
    Stats stats() const override {
        return {};
    }
};

core::Result<std::unique_ptr<ReplicationBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<ReplicationBackend>{std::make_unique<NullReplication>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_replication_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<ReplicationBackend>{.name = "null", .create = &create});
}

} // namespace dream::modules
