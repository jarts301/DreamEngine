#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace dream::visibility {

// Decides which places of a level the camera can see, so that what is behind their walls isn't
// drawn (ADR 0172). It only decides: runtime::Sight tells the renderer.

// A hole between two places, such as a doorway or a window, seen through from both sides.
struct Opening {
    // By their place in the list.
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    // Around the hole, in the world. It may be flat. Empty when unknown: then whoever sees one
    // place sees all of the other.
    core::Aabb bounds;
};

struct View {
    core::Mat4 view_projection;
    core::Vec3 eye;
};

struct SeenPlace {
    bool seen = false;
    // What the camera sees of it, through all the openings that show it. Whatever is outside of
    // this isn't in view.
    core::Frustum through;
};

class Visibility {
public:
    static constexpr std::string_view k_module_interface = "visibility";

    virtual ~Visibility() = default;

    // Another level's places, each a box that holds all that is in it, and the openings between
    // them, which all start open.
    virtual void set_places(std::vector<core::Aabb> places, std::vector<Opening> openings) = 0;

    // Whether one can see through an opening, such as while its door is open.
    virtual void set_open(std::uint32_t opening, bool open) = 0;

    // What `view` sees. `seen` has one for each place, in their order. It may say that a place is
    // seen when it isn't, which only costs drawing it, and never the other way.
    virtual void find(const View& view, std::span<SeenPlace> seen) = 0;
};

} // namespace dream::visibility
