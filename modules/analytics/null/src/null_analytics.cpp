// No analytics (ADR 0108): no events are gathered, whatever the player answered.

#include "dream/analytics/analytics.h"
#include "dream/core/module_registry.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace analytics;

class NullAnalytics final : public AnalyticsBackend {
public:
    bool available() const override {
        return false;
    }
    core::Result<void> deliver(std::span<const Event> /*events*/, const Context& /*context*/,
                               const Sender& /*send*/) override {
        return {};
    }
};

core::Result<std::unique_ptr<AnalyticsBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AnalyticsBackend>{std::make_unique<NullAnalytics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_analytics_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AnalyticsBackend>{.name = "null", .create = &create});
}

} // namespace dream::modules
