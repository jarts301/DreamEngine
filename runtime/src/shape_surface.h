#pragma once

#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/navigation/navigation.h"
#include "dream/physics3d/physics3d.h"

namespace dream::runtime {

// The triangles around a body's shape where it stands in the world. Round shapes get a few sides.
[[nodiscard]] navigation::Surface surface_of(const physics3d::Shape& shape, core::Vec3 position,
                                             core::Quat rotation);

} // namespace dream::runtime
