#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/light_baker/light_baker.h"

#include <algorithm>
#include <memory>

namespace dream::modules {
namespace {

using core::Vec3;

// Looks at nothing of the place: the light all around it comes to every point alike.
class NullPlace final : public light_baker::LitPlace {
public:
    explicit NullPlace(Vec3 around) : m_around(around) {}

    void gather(std::span<const Vec3> /*points*/, const light_baker::Effort& effort,
                std::span<light_baker::Probe> probes) const override {
        light_baker::Probe probe;
        probe.light[0] = m_around;
        probe.distances.fill({effort.farthest, effort.farthest * effort.farthest});
        std::ranges::fill(probes, probe);
    }
    void look(Vec3 /*from*/, std::span<const Vec3> /*directions*/,
              const light_baker::Effort& /*effort*/, std::span<Vec3> light) const override {
        std::ranges::fill(light, m_around);
    }

private:
    Vec3 m_around;
};

class NullBaker final : public light_baker::LightBaker {
public:
    core::Result<std::unique_ptr<light_baker::LitPlace>> light(light_baker::Place place) override {
        return std::unique_ptr<light_baker::LitPlace>{std::make_unique<NullPlace>(place.around)};
    }
};

core::Result<std::unique_ptr<light_baker::LightBaker>> create(const core::Config& /*config*/) {
    return std::unique_ptr<light_baker::LightBaker>{std::make_unique<NullBaker>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_light_baker_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<light_baker::LightBaker>{.name = "null", .create = &create});
}

} // namespace dream::modules
