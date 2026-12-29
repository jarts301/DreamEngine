#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/navigation/navigation.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace dream::modules {

// A piece of the level as the thread that builds tiles sees it.
struct LevelPiece {
    navigation::Surface surface;
    core::Vec3 min;
    core::Vec3 max;
};

struct TileSizes {
    // How fine the level is looked at, in meters.
    float cell = 0.15f;
    float cell_height = 0.1f;
    // A tile's sides, in cells.
    int cells = 64;

    [[nodiscard]] float side() const noexcept {
        return cell * static_cast<float>(cells);
    }
    // How far around a tile the level matters to it.
    [[nodiscard]] int border(const navigation::WalkerKind& kind) const noexcept;
};

struct TileJob {
    navigation::WalkerKind walker;
    std::uint32_t kind = 0;
    int x = 0;
    int z = 0;
    // Later ones replace earlier ones of the same place.
    std::uint64_t serial = 0;
    std::vector<std::shared_ptr<const LevelPiece>> pieces;
};

struct FreeDetour {
    void operator()(unsigned char* data) const noexcept;
};

struct BuiltTile {
    // Without data, nobody can stand there.
    std::unique_ptr<unsigned char, FreeDetour> data;
    int size = 0;
};

// Works out where the walker can stand in one square of the level. Any thread may call it.
[[nodiscard]] core::Result<BuiltTile> build_tile(const TileJob& job, const TileSizes& sizes);

} // namespace dream::modules
