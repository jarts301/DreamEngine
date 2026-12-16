// No online services (ADR 0119): every request is answered with Failed.

#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <memory>
#include <utility>

namespace dream::modules {
namespace {

using namespace online_services;

class NullOnline final : public OnlineService {
public:
    bool available() const override {
        return false;
    }
    core::Result<void> start(const Context& /*context*/) override {
        return {};
    }
    void sign_in() override {
        fail();
    }
    void find_match(std::string_view /*mode*/) override {
        fail();
    }
    void cancel_match() override {}
    void offer_server(const Server& /*server*/) override {
        fail();
    }
    void set_server_players(std::uint32_t /*players*/) override {}
    void poll(std::vector<Event>& events) override {
        for (Event& event : m_pending) {
            events.push_back(std::move(event));
        }
        m_pending.clear();
    }

private:
    void fail() {
        m_pending.push_back(
            Event{.kind = EventKind::Failed, .message = "This game has no online services"});
    }

    std::vector<Event> m_pending;
};

core::Result<std::unique_ptr<OnlineService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<OnlineService>{std::make_unique<NullOnline>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_online_services_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<OnlineService>{.name = "null", .create = &create});
}

} // namespace dream::modules
