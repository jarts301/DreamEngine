#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/vector.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace dream::acoustics {

// Decides how each sound reaches the listener (ADR 0181): straight, through a door, or through a
// wall, and how the place that the listener is in echoes. It only decides: runtime::Acoustics tells
// the audio module.

struct Room {
    core::Aabb bounds;
    // How much it echoes, from 0 to 1, for how many seconds, and how dull, from 0 to 1.
    float echo = 0.3f;
    float seconds = 1.0f;
    float softness = 0.5f;
};

// Everything that is in no room, such as the open air, which doesn't echo.
inline constexpr std::uint32_t k_outside = 0xFFFF'FFFF;

// A hole between two rooms, such as a doorway or a window.
struct Opening {
    // By their place in the list, or k_outside.
    std::uint32_t from = k_outside;
    std::uint32_t to = k_outside;
    core::Aabb bounds;
    // From 0, for a closed door, to 1.
    float open = 1.0f;
};

struct Source {
    // The same in every update, and never used again for another one.
    std::uint64_t id = 0;
    core::Vec3 position;
};

struct Heard {
    // Where it seems to come from, such as the door it comes through, as far away as its way is.
    core::Vec3 position;
    // On top of its own.
    float volume = 1.0f;
    // Muffled above this, in hertz, or not at all at 0.
    float low_pass = 0.0f;
    // How much of it echoes.
    float echo = 0.0f;
};

struct Echo {
    float seconds = 1.0f;
    float softness = 0.5f;
};

// Whether a wall is in the way, which the caller knows.
class Walls {
public:
    virtual ~Walls() = default;
    [[nodiscard]] virtual bool clear(core::Vec3 from, core::Vec3 to) = 0;
};

class Acoustics {
public:
    static constexpr std::string_view k_module_interface = "acoustics";

    virtual ~Acoustics() = default;

    // In place of those before, which it may be called with each frame.
    virtual void set_rooms(std::span<const Room> rooms, std::span<const Opening> openings) = 0;

    // Fills in one of `heard` for each source, in their order. What changes does so over a moment,
    // for which it takes the seconds since the last update. A source it hasn't met starts as it is.
    virtual Echo update(float seconds, core::Vec3 listener, std::span<const Source> sources,
                        std::span<Heard> heard, Walls& walls) = 0;

    // How a sound that starts now at `source` would be heard, before the next update has it.
    [[nodiscard]] virtual Heard hear(core::Vec3 listener, core::Vec3 source, Walls& walls) = 0;
};

} // namespace dream::acoustics
