#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/water/water.h"

#include <memory>
#include <vector>

namespace dream::modules {
namespace {

// Water as still as a mirror, whatever the weather.
class NullWaves final : public water::Waves {
public:
    core::Result<std::vector<water::Wave>> raise(const water::Weather& /*weather*/) override {
        return std::vector<water::Wave>{};
    }
};

core::Result<std::unique_ptr<water::Waves>> create(const core::Config& /*config*/) {
    return std::unique_ptr<water::Waves>{std::make_unique<NullWaves>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_water_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<water::Waves>{.name = "null", .create = &create});
}

} // namespace dream::modules
