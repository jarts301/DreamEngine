#pragma once

#include "dream/core/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace dream::shape_keys {

// How far a shape key moves one vertex when it shows in full.
struct Move {
    std::uint32_t vertex = 0;
    core::Vec3 position;
    core::Vec3 normal;
    core::Vec3 tangent;
};

struct Key {
    // Only the vertices that it moves.
    std::span<const Move> moves;
    // 0 for none of it, and 1 for all. Less and more go on the same way.
    float weight = 0.0f;
};

// Vertices that are `stride` bytes apart. Each has a position, a normal and a tangent of three
// floats, at these offsets in it.
struct Layout {
    std::size_t stride = 0;
    std::size_t position = 0;
    std::size_t normal = 0;
    std::size_t tangent = 0;
};

// Gives a mesh a new shape from shape keys, such as a face that smiles (ADR 0198). Keeps nothing
// between calls, which may come from any thread.
class ShapeKeys {
public:
    static constexpr std::string_view k_module_interface = "shape_keys";

    virtual ~ShapeKeys() = default;

    // Writes `rest` to `shaped`, which is as large, with the keys' moves added. A move of a vertex
    // that isn't there does nothing. Returns false, writing nothing, if the mesh keeps the shape
    // that it has, such as for a module that has none.
    [[nodiscard]] virtual bool shape(const Layout& layout, std::span<const std::byte> rest,
                                     std::span<const Key> keys,
                                     std::span<std::byte> shaped) const = 0;
};

} // namespace dream::shape_keys
