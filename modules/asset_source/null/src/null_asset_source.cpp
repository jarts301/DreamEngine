// No assets: nothing under assets:/ can be read, for a program that needs none and for tests of
// what a game does without them. Bundles are always mounted, so a game that mounts them runs too.

#include "dream/asset_source/asset_source.h"
#include "dream/core/module_registry.h"

#include <format>
#include <memory>

namespace dream::modules {
namespace {

using namespace asset_source;

class NullAssetSource final : public AssetSource {
public:
    core::Result<void> initialize(platform::Platform& /*platform*/,
                                  const core::AssetDatabase& /*database*/) override {
        return {};
    }
    core::Result<std::vector<std::byte>> read(std::string_view path) override {
        return core::Error{
            core::ErrorCode::NotFound,
            std::format("'assets:/{}' can't be read: the null asset source has no assets", path)};
    }
    std::optional<std::int64_t> version(std::string_view /*path*/) override {
        return std::nullopt;
    }
    core::Result<void> mount(std::string_view /*bundle*/) override {
        return {};
    }
    void unmount(std::string_view /*bundle*/) override {}
    bool mounted(std::string_view /*bundle*/) const override {
        return true;
    }
};

core::Result<std::unique_ptr<AssetSource>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AssetSource>{std::make_unique<NullAssetSource>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_asset_source_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<AssetSource>{.name = "null", .create = &create});
}

} // namespace dream::modules
