// Notices nobody, such as for a check or a level viewer.

#include "dream/core/module_registry.h"
#include "dream/perception/perception.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace perception;

class NullPerception final : public Perception {
public:
    void update(float /*seconds*/, std::span<const Watcher> /*watchers*/,
                std::span<const Subject> /*subjects*/, std::span<const Noise> /*noises*/,
                Sight& /*sight*/) override {}
    [[nodiscard]] std::span<const Awareness> known(std::uint64_t /*watcher*/) const override {
        return {};
    }
    void tell(std::uint64_t /*watcher*/, std::uint64_t /*subject*/,
              core::Vec3 /*position*/) override {}
    void forget(std::uint64_t /*watcher*/) override {}
};

core::Result<std::unique_ptr<Perception>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Perception>{std::make_unique<NullPerception>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_perception_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Perception>{.name = "null", .create = &create});
}

} // namespace dream::modules
