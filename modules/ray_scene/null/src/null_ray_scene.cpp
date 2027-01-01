// Has no scene, so renderers draw without rays.

#include "dream/core/module_registry.h"
#include "dream/ray_scene/ray_scene.h"

#include <algorithm>
#include <memory>
#include <string_view>

namespace dream::modules {
namespace {

using namespace ray_scene;

class NullRayScene final : public RayScene {
public:
    core::Result<void> start(rhi::Device& /*device*/) override {
        return {};
    }

    bool build(rhi::CommandList& /*commands*/, std::span<const Solid> /*solids*/,
               std::span<std::uint8_t> included) override {
        std::ranges::fill(included, std::uint8_t{0});
        return false;
    }

    std::string_view describe() const override {
        return "none, so nothing is traced";
    }
};

core::Result<std::unique_ptr<RayScene>> create(const core::Config& /*config*/) {
    return std::unique_ptr<RayScene>{std::make_unique<NullRayScene>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_ray_scene_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<RayScene>{.name = "null", .create = &create});
}

} // namespace dream::modules
