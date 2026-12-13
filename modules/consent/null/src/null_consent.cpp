// No form but the game's own (ADR 0108): it covers no purpose, so the game's screen and the
// settings menu give every answer.

#include "dream/consent/consent.h"
#include "dream/core/module_registry.h"

#include <memory>
#include <vector>

namespace dream::modules {
namespace {

using namespace consent;

class NullConsent final : public ConsentService {
public:
    bool covers(Purpose /*purpose*/) const override {
        return false;
    }
    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }
    void request() override {}
    void review() override {}
    void poll(std::vector<Event>& /*events*/) override {}
};

core::Result<std::unique_ptr<ConsentService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<ConsentService>{std::make_unique<NullConsent>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_consent_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<ConsentService>{.name = "null", .create = &create});
}

} // namespace dream::modules
