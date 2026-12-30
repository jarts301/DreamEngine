#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/sky/sky.h"

#include <algorithm>
#include <memory>

namespace dream::modules {
namespace {

using core::Vec3;

// A sky of one gray, whatever the sun does, and a sun that is always white.
class NullSky final : public sky::Sky {
public:
    void look(Vec3 /*to_sun*/, std::span<const Vec3> /*directions*/,
              std::span<Vec3> light) const override {
        std::ranges::fill(light, Vec3{0.3f, 0.3f, 0.3f});
    }
    [[nodiscard]] Vec3 sunlight(Vec3 /*to_sun*/) const override {
        return {1.0f, 1.0f, 1.0f};
    }
};

class NullSkies final : public sky::Skies {
public:
    core::Result<std::unique_ptr<sky::Sky>> create(const sky::Air& /*air*/) override {
        return std::unique_ptr<sky::Sky>{std::make_unique<NullSky>()};
    }
};

core::Result<std::unique_ptr<sky::Skies>> create(const core::Config& /*config*/) {
    return std::unique_ptr<sky::Skies>{std::make_unique<NullSkies>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_sky_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<sky::Skies>{.name = "null", .create = &create});
}

} // namespace dream::modules
