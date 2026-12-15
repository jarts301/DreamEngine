// No network (ADR 0114): hosting, connecting and searching fail, so a game can tell and play alone.

#include "dream/core/module_registry.h"
#include "dream/net_transport/net_transport.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace net_transport;

core::Error no_network() {
    return core::Error{core::ErrorCode::NotFound, "This project has no network module"};
}

class NullTransport final : public TransportBackend {
public:
    bool available() const override {
        return false;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return no_network();
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        return no_network();
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return no_network();
    }
    core::Result<void> send(PeerId /*peer*/, std::uint8_t /*channel*/, Delivery /*delivery*/,
                            std::span<const std::byte> /*data*/) override {
        return no_network();
    }
    void disconnect(PeerId /*peer*/) override {}
    void poll(std::vector<Event>& /*events*/) override {}
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 0;
    }
    void close() override {}
};

core::Result<std::unique_ptr<TransportBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<TransportBackend>{std::make_unique<NullTransport>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_transport_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<TransportBackend>{.name = "null", .create = &create});
}

} // namespace dream::modules
