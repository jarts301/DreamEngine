// No translations (ADR 0098): no files are read, and every key shows as itself, for games in one
// language that write their text in the code.

#include "dream/core/module_registry.h"
#include "dream/localization/localization.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace localization;

class NullFormat final : public CatalogFormat {
public:
    std::string_view file_extension() const override {
        return {};
    }

    core::Result<Catalog> parse(std::string_view /*text*/) const override {
        return Catalog{
            .plural_form = [](std::uint64_t count) -> std::size_t { return count != 1 ? 1 : 0; }};
    }
};

core::Result<std::unique_ptr<CatalogFormat>> create(const core::Config& /*config*/) {
    return std::unique_ptr<CatalogFormat>{std::make_unique<NullFormat>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_localization_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<CatalogFormat>{.name = "null", .create = &create});
}

} // namespace dream::modules
