// Leaves every sound as it is, with no echo.

#include "dream/acoustics/acoustics.h"
#include "dream/core/module_registry.h"

#include <cstddef>
#include <memory>

namespace dream::modules {
namespace {

using namespace acoustics;

class NullAcoustics final : public Acoustics {
public:
    void set_rooms(std::span<const Room> /*rooms*/,
                   std::span<const Opening> /*openings*/) override {}
    Echo update(float /*seconds*/, core::Vec3 /*listener*/, std::span<const Source> sources,
                std::span<Heard> heard, Walls& /*walls*/) override {
        for (std::size_t i = 0; i < sources.size(); ++i) {
            heard[i] = Heard{.position = sources[i].position};
        }
        return {};
    }
    [[nodiscard]] Heard hear(core::Vec3 /*listener*/, core::Vec3 source,
                             Walls& /*walls*/) override {
        return {.position = source};
    }
};

core::Result<std::unique_ptr<Acoustics>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Acoustics>{std::make_unique<NullAcoustics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_acoustics_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Acoustics>{.name = "null", .create = &create});
}

} // namespace dream::modules
