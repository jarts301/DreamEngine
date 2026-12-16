// No rollback (ADR 0120): nothing is played or sent, so a game can tell, and play alone.

#include "dream/core/module_registry.h"
#include "dream/net_rollback/net_rollback.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace net_rollback;

class NullRollback final : public RollbackBackend {
public:
    bool available() const override {
        return false;
    }
    void start(const SessionDesc& /*desc*/) override {}
    void stop() override {}
    std::uint32_t frame() const override {
        return 0;
    }
    bool can_advance() const override {
        return false;
    }
    void advance(std::span<const std::byte> /*local_input*/,
                 std::vector<Request>& /*requests*/) override {}
    void saved(std::uint32_t /*frame*/, std::uint64_t /*checksum*/) override {}
    void read(std::uint8_t /*player*/, std::span<const std::byte> /*message*/) override {}
    void write(std::uint8_t /*player*/, std::vector<std::byte>& message) override {
        message.clear();
    }
    float frames_ahead(std::uint8_t /*player*/) const override {
        return 0.0f;
    }
    std::optional<std::uint64_t> confirmed_checksum(std::uint32_t /*frame*/) const override {
        return std::nullopt;
    }
    std::optional<std::uint32_t> confirmed_frame() const override {
        return std::nullopt;
    }
    Stats stats() const override {
        return {};
    }
};

core::Result<std::unique_ptr<RollbackBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<RollbackBackend>{std::make_unique<NullRollback>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_rollback_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<RollbackBackend>{.name = "null", .create = &create});
}

} // namespace dream::modules
