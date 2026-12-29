#pragma once

#include "dream/core/result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dream::world_state {

// What a game remembers of its world (ADR 0173), such as which chests are open and where a crate
// was left, while the places they are in come and go. It only keeps values by name:
// runtime::WorldMemory puts them back.

using Value = std::variant<bool, std::int64_t, double, std::string, std::vector<double>>;

class WorldState {
public:
    static constexpr std::string_view k_module_interface = "world_state";

    virtual ~WorldState() = default;

    // Keeps `value` under `key`, in place of the one before. A key is any text, such as
    // "house/hall/chest/open".
    virtual void set(std::string_view key, Value value) = 0;

    [[nodiscard]] virtual std::optional<Value> get(std::string_view key) const = 0;

    virtual void erase(std::string_view key) = 0;

    // Forgets everything, as when a new game begins.
    virtual void clear() = 0;

    // All of it as text, for the game to put in its save, the same for the same values.
    [[nodiscard]] virtual std::string write() const = 0;

    // Replaces everything with what write gave. Fails, changing nothing, when it is damaged.
    [[nodiscard]] virtual core::Result<void> read(std::string_view text) = 0;
};

} // namespace dream::world_state
