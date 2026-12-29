#pragma once

#include "dream/behavior/behavior.h"
#include "dream/core/result.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {

struct TreeCondition {
    enum class Test : std::uint8_t { On, Off, Above, AtLeast, Below, AtMost };
    std::size_t value = 0;
    Test test = Test::On;
    float than = 0.0f;

    [[nodiscard]] bool holds(const std::vector<float>& values) const;
};

struct TreeNode {
    enum class Kind : std::uint8_t {
        Do,       // An action.
        First,    // The first inside that can be done, and that one alone.
        Steps,    // Those inside, one after the other.
        Together, // Those inside at once, until the first of them ends.
        Random,   // One of those inside, by chance.
    };

    std::string name;
    Kind kind = Kind::Do;
    // Into Tree::nodes, always after this one.
    std::vector<std::size_t> inside;
    // Into Tree::actions.
    std::size_t action = 0;

    // All must hold to begin, and to go on unless `keep`.
    std::vector<TreeCondition> when;
    bool keep = false;
    // In seconds: after it ends, how long until it can begin again, and the longest it may take.
    float cooldown = 0.0f;
    std::optional<float> at_most;
    // How often it is done before it counts as done, or nothing for on and on.
    std::optional<std::int64_t> repeat = 1;
    // How it counts once it ended, whatever it was.
    std::optional<behavior::Status> result;
};

struct Tree {
    std::map<std::string, std::size_t, std::less<>> names;
    std::vector<float> values;
    // The first is where it starts. One used in several places is there once for each.
    std::vector<TreeNode> nodes;
    std::vector<behavior::Action> actions;
};

[[nodiscard]] core::Result<Tree> read_tree(std::string_view text);

} // namespace dream::modules
