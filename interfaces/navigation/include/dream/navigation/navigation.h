#pragma once

#include "dream/core/handle.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::navigation {

// Finds ways through a level for those who walk by themselves, such as enemies (ADR 0177). It is
// given the level's surfaces, and works out where each kind of walker can go. It moves nobody:
// runtime::Navigation does, with what it finds. Meters, with +Y up.

// How big a kind of walker is and what it can climb, as a character of physics3d has it.
struct WalkerKind {
    std::string name;
    float radius = 0.35f;
    float height = 1.8f;
    float step_height = 0.4f;
    float max_slope_radians = 0.78f;
};

struct PieceTag;
// One piece of the level, such as a floor, a wall or a closed door.
using PieceHandle = core::Handle<PieceTag>;

// Triangles in the world, three indices each, counterclockwise as seen from outside.
struct Surface {
    std::vector<core::Vec3> vertices;
    std::vector<std::uint32_t> indices;
};

enum class Found : std::uint8_t {
    // There is no way at all, or one of the ends is nowhere near where the kind can stand.
    Nothing,
    // As near as one can get, such as to someone on the other side of a closed door.
    Part,
    Whole,
};

// Someone walking, for steer.
struct Mover {
    core::Vec3 position;
    core::Vec3 velocity;
    // Where it wants to go, in meters per second, along the ground.
    core::Vec3 wanted;
    float radius = 0.35f;
    // Into the kinds.
    std::uint32_t kind = 0;
    // Whether it goes where it likes, as the player does, so that others go around it.
    bool steers = true;
};

// Not thread-safe: call everything from one thread. A module may work on threads of its own.
class Navigation {
public:
    static constexpr std::string_view k_module_interface = "navigation";

    virtual ~Navigation() = default;

    // Who walks here. Call it first, and once. Fails for sizes that make no sense.
    [[nodiscard]] virtual core::Result<void> set_kinds(std::span<const WalkerKind> kinds) = 0;

    // The ways around what is added or removed change some time later, during an update.
    virtual PieceHandle add_piece(Surface surface) = 0;
    virtual void remove_piece(PieceHandle piece) = 0;

    // Takes in what has been worked out since the last call. Call it each frame.
    virtual void update() = 0;
    // Waits until every change so far has been worked out, such as as a level starts.
    virtual void finish() = 0;
    // Goes up whenever ways change, so that who is on one can look again.
    [[nodiscard]] virtual std::uint64_t version() const = 0;

    // The nearest place that this kind can stand, no farther than `reach` to any side, and up or
    // down.
    [[nodiscard]] virtual std::optional<core::Vec3> nearest(std::uint32_t kind, core::Vec3 point,
                                                            float reach) const = 0;

    // Replaces `corners` with where to walk in straight lines, one after the other, from the start
    // to the end or the nearest place to it that can be reached. Empty for Found::Nothing.
    virtual Found find_path(std::uint32_t kind, core::Vec3 from, core::Vec3 to,
                            std::vector<core::Vec3>& corners) const = 0;

    // A place that can be walked to from `around`, up to about `radius` away, such as to look for
    // someone. The same `seed` gives the same place while the ways don't change.
    [[nodiscard]] virtual std::optional<core::Vec3>
    random_place(std::uint32_t kind, core::Vec3 around, float radius, std::uint32_t seed) const = 0;

    // Changes what each that steers wants, so that they go around each other. A module without
    // this leaves them as they are.
    virtual void steer(std::span<Mover> /*movers*/) const {}

    // Replaces `edges` with pairs of points, for lines that show where a kind can go.
    virtual void outline(std::uint32_t /*kind*/, std::vector<core::Vec3>& edges) const {
        edges.clear();
    }
};

// The rules every module applies in set_kinds.
[[nodiscard]] inline core::Result<void> validate(std::span<const WalkerKind> kinds) {
    if (kinds.empty()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Navigation needs at least one kind of walker"};
    }
    for (const WalkerKind& kind : kinds) {
        if (!(kind.radius > 0.0f && kind.radius <= 20.0f) ||
            !(kind.height > 0.0f && kind.height <= 50.0f) ||
            !(kind.step_height >= 0.0f && kind.step_height < kind.height) ||
            !(kind.max_slope_radians >= 0.0f && kind.max_slope_radians < 1.55f)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The walker '" + kind.name +
                                   "' needs a radius and a height above 0, a step lower than its "
                                   "height, and a slope below 89 degrees"};
        }
    }
    return {};
}

} // namespace dream::navigation
