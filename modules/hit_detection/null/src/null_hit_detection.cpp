// Nothing ever hits, for projects without fights.

#include "dream/core/module_registry.h"
#include "dream/hit_detection/hit_detection.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace hit_detection;

class NullHitDetection final : public HitDetection {
public:
    void find(std::span<const Strike> /*strikes*/, std::span<const Target> /*targets*/,
              std::vector<Hit>& hits) override {
        hits.clear();
    }
};

core::Result<std::unique_ptr<HitDetection>> create(const core::Config& /*config*/) {
    return std::unique_ptr<HitDetection>{std::make_unique<NullHitDetection>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_hit_detection_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<HitDetection>{.name = "null", .create = &create});
}

} // namespace dream::modules
