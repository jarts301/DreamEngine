#pragma once

#include "dream/core/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace dream::interaction {

// Decides which of the things around the player they would use now (ADR 0174), such as a door, a
// lever or a key on a table. It only decides: runtime::Interactions finds them and uses them.

struct Player {
    // Where the player reaches from, such as the chest.
    core::Vec3 position;
    // The way they look. Unit length.
    core::Vec3 forward{0.0f, 0.0f, -1.0f};
};

// Something the player could use: near enough, and with nothing in the way.
struct Candidate {
    // The same from one call to the next.
    std::uint64_t id = 0;
    core::Vec3 position;
    // From how far it can be used, in meters.
    float reach = 1.5f;
    // Higher ones go first, wherever they are.
    std::int32_t priority = 0;
};

class Interaction {
public:
    static constexpr std::string_view k_module_interface = "interaction";

    virtual ~Interaction() = default;

    // The place in `candidates` of the one to use, or nothing. `current` is the id of the one
    // chosen before, if any, for a module that doesn't want to go back and forth between two.
    [[nodiscard]] virtual std::optional<std::size_t>
    choose(const Player& player, std::span<const Candidate> candidates,
           std::optional<std::uint64_t> current) const = 0;
};

} // namespace dream::interaction
