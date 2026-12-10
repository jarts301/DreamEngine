// No presence (ADR 0096): nothing is shown and nothing answers, for platforms without a friends
// list to show it in.

#include "dream/core/module_registry.h"
#include "dream/presence/presence.h"

#include <memory>
#include <vector>

namespace dream::modules {
namespace {

using namespace presence;

class NullPresence final : public PresenceService {
public:
    bool available() const override {
        return false;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void set_status(const Status& /*status*/) override {}

    void clear() override {}

    void poll(std::vector<Event>& /*events*/) override {}
};

core::Result<std::unique_ptr<PresenceService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<PresenceService>{std::make_unique<NullPresence>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_presence_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<PresenceService>{.name = "null", .create = &create});
}

} // namespace dream::modules
