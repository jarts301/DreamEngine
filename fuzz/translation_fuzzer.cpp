// Translations: gettext's .po files, with their plural rules.
#include "fuzz.h"

#include "dream/localization/localization.h"

namespace dream::modules {
[[nodiscard]] core::Result<void> register_localization_po(core::ModuleRegistry& registry);
}

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const auto format =
        fuzz::make_module<localization::CatalogFormat>(modules::register_localization_po, "po");
    const auto catalog = format->parse(fuzz::as_text(std::as_bytes(std::span(data, size))));
    if (catalog.has_value() && catalog.value().plural_form) {
        for (const std::uint64_t count :
             {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{22}, ~std::uint64_t{0}}) {
            static_cast<void>(catalog.value().plural_form(count));
        }
    }
    return 0;
}
