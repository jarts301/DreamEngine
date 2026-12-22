// Tile maps and tilesets from the Tiled editor.
#include "fuzz.h"

#include "dream/tile_map_format/tile_map_format.h"

namespace dream::modules {
[[nodiscard]] core::Result<void> register_tile_map_format_tiled(core::ModuleRegistry& registry);
}

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const auto format = fuzz::make_module<tile_map_format::TileMapFormat>(
        modules::register_tile_map_format_tiled, "tiled");
    const auto file = std::as_bytes(std::span(data, size));
    static_cast<void>(format->read_map(file, "assets:/maps/level.tmj"));
    static_cast<void>(format->read_tileset(file, "assets:/maps/props.tsj"));
    return 0;
}
