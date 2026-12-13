// Analytics events written to the game's log (ADR 0108), to see what a game would send before it
// sends anything. Nothing leaves the device.

#include "dream/analytics/analytics.h"
#include "dream/core/json_text.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"

#include <format>
#include <memory>
#include <string>
#include <type_traits>
#include <variant>

namespace dream::modules {
namespace {

using namespace analytics;

std::string describe(const Event& event) {
    std::string text = event.name;
    for (const Property& property : event.properties) {
        text += std::format(" {}=", property.name);
        std::visit(
            [&](const auto& value) {
                if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>) {
                    text += core::json_string(value);
                } else {
                    text += std::format("{}", value);
                }
            },
            property.value);
    }
    return text;
}

class LocalLogAnalytics final : public AnalyticsBackend {
public:
    bool available() const override {
        return true;
    }
    core::Result<void> deliver(std::span<const Event> events, const Context& /*context*/,
                               const Sender& /*send*/) override {
        for (const Event& event : events) {
            DREAM_LOG_INFO("Analytics: {}", describe(event));
        }
        return {};
    }
};

core::Result<std::unique_ptr<AnalyticsBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AnalyticsBackend>{std::make_unique<LocalLogAnalytics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_analytics_local_log(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AnalyticsBackend>{.name = "local_log", .create = &create});
}

} // namespace dream::modules
