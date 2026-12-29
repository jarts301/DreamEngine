// Takes any plan and never does anything, such as for a check or a level viewer.

#include "dream/behavior/behavior.h"
#include "dream/core/module_registry.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace behavior;

class NullBehaviors final : public Behaviors {
public:
    [[nodiscard]] core::Result<PlanHandle> create_plan(std::string_view /*text*/) override {
        return PlanHandle{.index = 0, .generation = 1};
    }
    [[nodiscard]] std::span<const Action> actions(PlanHandle /*plan*/) const override {
        return {};
    }
    [[nodiscard]] core::Result<MindHandle> create_mind(PlanHandle /*plan*/,
                                                       std::uint32_t /*seed*/) override {
        return MindHandle{.index = 0, .generation = 1};
    }
    void destroy_plan(PlanHandle /*plan*/) override {}
    void destroy_mind(MindHandle /*mind*/) override {}
    bool set(MindHandle /*mind*/, std::string_view /*name*/, float /*value*/) override {
        return true;
    }
    void update(MindHandle /*mind*/, float /*seconds*/, Actor& /*actor*/) override {}
    void reset(MindHandle /*mind*/, Actor& /*actor*/) override {}
    [[nodiscard]] std::string describe(MindHandle /*mind*/) const override {
        return {};
    }
};

core::Result<std::unique_ptr<Behaviors>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Behaviors>{std::make_unique<NullBehaviors>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_behavior_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Behaviors>{.name = "null", .create = &create});
}

} // namespace dream::modules
