#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/shape_keys/shape_keys.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace shape_keys;

// Leaves every mesh as it was modeled.
class NullShapeKeys final : public ShapeKeys {
public:
    [[nodiscard]] bool shape(const Layout& /*layout*/, std::span<const std::byte> /*rest*/,
                             std::span<const Key> /*keys*/,
                             std::span<std::byte> /*shaped*/) const override {
        return false;
    }
};

core::Result<std::unique_ptr<ShapeKeys>> create(const core::Config& /*config*/) {
    return std::unique_ptr<ShapeKeys>{std::make_unique<NullShapeKeys>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_shape_keys_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<ShapeKeys>{.name = "null", .create = &create});
}

} // namespace dream::modules
