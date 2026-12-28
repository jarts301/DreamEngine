// No vibration, ever, for computers and for projects without it.

#include "dream/core/module_registry.h"
#include "dream/vibration/vibration.h"

#include <cstdint>
#include <memory>

namespace dream::modules {
namespace {

using namespace vibration;

class NullVibration final : public Vibration {
public:
    bool available() const override {
        return false;
    }

    bool vibrate(float /*strength*/, std::uint32_t /*milliseconds*/) override {
        return false;
    }
};

core::Result<std::unique_ptr<Vibration>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Vibration>{std::make_unique<NullVibration>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_vibration_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Vibration>{.name = "null", .create = &create});
}

} // namespace dream::modules
