#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/texture_streaming/texture_streaming.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace texture_streaming;

// Every texture loads whole.
class NullTextureStreamer final : public TextureStreamer {
public:
    bool streams() const noexcept override {
        return false;
    }
    TextureId add(const rhi::TextureDesc& /*whole*/, std::uint32_t /*kept_level*/) override {
        return 0;
    }
    void remove(TextureId /*id*/) override {}
    void need(TextureId /*id*/, float /*texels*/, bool /*in_view*/) override {}
    std::span<const Change> update(double /*seconds*/, std::uint64_t /*budget_bytes*/) override {
        return {};
    }
    void arrived(TextureId /*id*/) override {}
    void failed(TextureId /*id*/) override {}
    Report report() const override {
        return {};
    }
};

core::Result<std::unique_ptr<TextureStreamer>> create(const core::Config& /*config*/) {
    return std::unique_ptr<TextureStreamer>{std::make_unique<NullTextureStreamer>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_texture_streaming_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<TextureStreamer>{.name = "null", .create = &create});
}

} // namespace dream::modules
