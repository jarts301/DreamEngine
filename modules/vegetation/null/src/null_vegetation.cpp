#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/vegetation/vegetation.h"

#include <memory>

namespace dream::modules {
namespace {

// Nothing grows.
class NullVegetation final : public vegetation::Vegetation {
public:
    core::Result<vegetation::Grown> grow(const vegetation::Planting& /*planting*/,
                                         const vegetation::Ground& /*ground*/) override {
        return vegetation::Grown{};
    }
};

core::Result<std::unique_ptr<vegetation::Vegetation>> create(const core::Config& /*config*/) {
    return std::unique_ptr<vegetation::Vegetation>{std::make_unique<NullVegetation>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_vegetation_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<vegetation::Vegetation>{.name = "null", .create = &create});
}

} // namespace dream::modules
