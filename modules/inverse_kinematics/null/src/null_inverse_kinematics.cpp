#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/inverse_kinematics/inverse_kinematics.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace inverse_kinematics;

// Leaves every pose as its clips made it.
class NullInverseKinematics final : public InverseKinematics {
public:
    void reach(std::span<const std::int32_t> /*parents*/, const ReachGoal& /*goal*/,
               std::span<core::Mat4> /*pose*/) const override {}
    void aim(std::span<const std::int32_t> /*parents*/, const AimGoal& /*goal*/,
             std::span<core::Mat4> /*pose*/) const override {}
};

core::Result<std::unique_ptr<InverseKinematics>> create(const core::Config& /*config*/) {
    return std::unique_ptr<InverseKinematics>{std::make_unique<NullInverseKinematics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_inverse_kinematics_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<InverseKinematics>{.name = "null", .create = &create});
}

} // namespace dream::modules
