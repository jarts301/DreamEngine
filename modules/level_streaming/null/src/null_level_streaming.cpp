// Loads every area and keeps them, for small levels, and to tell whether a problem comes from
// loading them one by one.

#include "dream/core/module_registry.h"
#include "dream/level_streaming/level_streaming.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace level_streaming;

class NullLevelStreaming final : public LevelStreaming {
public:
    void set_areas(std::vector<Area> /*areas*/) override {}

    void update(core::Vec3 /*viewer*/, float /*seconds*/, std::span<AreaWish> wishes) override {
        for (AreaWish& wish : wishes) {
            wish = AreaWish{.wish = Wish::Load};
        }
    }
};

core::Result<std::unique_ptr<LevelStreaming>> create(const core::Config& /*config*/) {
    return std::unique_ptr<LevelStreaming>{std::make_unique<NullLevelStreaming>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_level_streaming_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<LevelStreaming>{.name = "null", .create = &create});
}

} // namespace dream::modules
