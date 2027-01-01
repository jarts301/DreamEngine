#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/shape_keys/shape_keys.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>

namespace dream::modules {
namespace {

using namespace shape_keys;
using core::Vec3;

// Less of a key than this can't be seen.
constexpr float k_least = 1e-4f;

Vec3 read(const std::byte* at) {
    Vec3 value;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

void write(std::byte* at, const Vec3& value) {
    std::memcpy(at, &value, sizeof(value));
}

void unify(std::byte* at) {
    const Vec3 value = read(at);
    const float length = core::length(value);
    if (length > 1e-6f) {
        write(at, value / length);
    }
}

// Adds the moves of each key that shows, and touches no other vertex: a smile moves a few hundred
// of a head's thousands.
class SparseShapeKeys final : public ShapeKeys {
public:
    [[nodiscard]] bool shape(const Layout& layout, std::span<const std::byte> rest,
                             std::span<const Key> keys,
                             std::span<std::byte> shaped) const override {
        if (layout.stride == 0 || shaped.size() != rest.size()) {
            return false;
        }
        std::ranges::copy(rest, shaped.begin());
        const std::size_t count = rest.size() / layout.stride;
        for (const Key& key : keys) {
            if (std::abs(key.weight) < k_least) {
                continue;
            }
            for (const Move& move : key.moves) {
                if (move.vertex >= count) {
                    continue;
                }
                std::byte* const vertex = shaped.data() + move.vertex * layout.stride;
                const auto add = [&](std::size_t offset, const Vec3& most) {
                    write(vertex + offset, read(vertex + offset) + most * key.weight);
                };
                add(layout.position, move.position);
                add(layout.normal, move.normal);
                add(layout.tangent, move.tangent);
            }
        }
        // Once all are added. A vertex that several move is done again, which changes nothing.
        for (const Key& key : keys) {
            if (std::abs(key.weight) < k_least) {
                continue;
            }
            for (const Move& move : key.moves) {
                if (move.vertex < count) {
                    std::byte* const vertex = shaped.data() + move.vertex * layout.stride;
                    unify(vertex + layout.normal);
                    unify(vertex + layout.tangent);
                }
            }
        }
        return true;
    }
};

core::Result<std::unique_ptr<ShapeKeys>> create(const core::Config& /*config*/) {
    return std::unique_ptr<ShapeKeys>{std::make_unique<SparseShapeKeys>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_shape_keys_sparse(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<ShapeKeys>{.name = "sparse", .create = &create});
}

} // namespace dream::modules
