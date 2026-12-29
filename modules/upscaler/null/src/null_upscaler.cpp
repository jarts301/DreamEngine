// Leaves the picture to the renderer, which stretches it.

#include "dream/core/module_registry.h"
#include "dream/upscaler/upscaler.h"

#include <memory>
#include <optional>
#include <string_view>

namespace dream::modules {
namespace {

using namespace upscaler;

class NullUpscaler final : public Upscaler {
public:
    core::Result<void> start(rhi::Device& /*device*/) override {
        return {};
    }
    core::Result<void> load_shaders(const FileReader& /*read_file*/) override {
        return {};
    }
    bool upscale(rhi::CommandList& /*commands*/, const Picture& /*picture*/,
                 platform::SurfaceSize /*output*/) override {
        return false;
    }
    void draw(rhi::CommandList& /*commands*/,
              std::optional<rhi::TextureFormat> /*target*/) override {}

    std::string_view describe() const override {
        return "none, so smaller pictures are stretched";
    }
};

core::Result<std::unique_ptr<Upscaler>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Upscaler>{std::make_unique<NullUpscaler>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_upscaler_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Upscaler>{.name = "null", .create = &create});
}

} // namespace dream::modules
