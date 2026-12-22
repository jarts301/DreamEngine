// The engine's TOML files: settings, scenes and the build's list of assets.
#include "fuzz.h"

#include "dream/core/asset_database.h"
#include "dream/runtime/scene_document.h"

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text = fuzz::as_text(std::as_bytes(std::span(data, size)));
    static_cast<void>(core::Config::parse(text));
    static_cast<void>(core::Config::parse_setting(text));
    static_cast<void>(runtime::SceneDocument::parse(text));
    static_cast<void>(core::AssetDatabase::parse(text));
    return 0;
}
