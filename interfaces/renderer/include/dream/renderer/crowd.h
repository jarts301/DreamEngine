#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/vector.h"
#include "dream/rhi/rhi.h"

#include <cstdint>
#include <span>

namespace dream::renderer {

// Where one copy of a crowd is, as its storage buffer holds it, two elements each.
struct CrowdCopy {
    core::Vec3 position;
    float scale = 1.0f;
    // Its turn, as a quaternion's x, y and z, whose w is never negative and so follows from them.
    core::Vec3 turn{0.0f, 0.0f, 0.0f};
    // Multiplies its color, so that copies differ.
    float shade = 1.0f;
};
static_assert(sizeof(CrowdCopy) == 2 * rhi::k_storage_element_size);

// Copies beside each other, which are left out together when they are out of view.
struct CrowdCell {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    // Around the copies whole, what a material shader moves included.
    core::Aabb bounds;
    float smallest_scale = 1.0f;
    float largest_scale = 1.0f;
};

} // namespace dream::renderer
