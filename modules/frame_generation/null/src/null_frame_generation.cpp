// Makes no pictures, so only the frames that are drawn are shown.

#include "dream/core/module_registry.h"
#include "dream/frame_generation/frame_generation.h"

#include <memory>
#include <optional>
#include <string_view>

namespace dream::modules {
namespace {

using namespace frame_generation;

class NullFrameGenerator final : public FrameGenerator {
public:
    // An error, so that the renderer doesn't get ready for pictures that never come.
    core::Result<void> start(rhi::Device& /*device*/) override {
        return core::Error{core::ErrorCode::NotFound, "the project's module for it makes none"};
    }
    core::Result<void> load_shaders(const FileReader& /*read_file*/) override {
        return {};
    }
    bool generate(rhi::CommandList& /*commands*/, const Frame& /*frame*/) override {
        return false;
    }
    void draw(rhi::CommandList& /*commands*/,
              std::optional<rhi::TextureFormat> /*target*/) override {}

    std::string_view describe() const override {
        return "none, so only drawn frames are shown";
    }
};

core::Result<std::unique_ptr<FrameGenerator>> create(const core::Config& /*config*/) {
    return std::unique_ptr<FrameGenerator>{std::make_unique<NullFrameGenerator>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_frame_generation_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<FrameGenerator>{.name = "null", .create = &create});
}

} // namespace dream::modules
