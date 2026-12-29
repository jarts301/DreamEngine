#include "dream/core/config.h"
#include "dream/core/numbers.h"
#include "tree.h"

#include <algorithm>
#include <array>
#include <format>
#include <initializer_list>
#include <utility>

namespace dream::modules {
namespace {

using namespace behavior;

constexpr std::size_t k_most_nodes = 1000;
constexpr std::array<std::string_view, 5> k_kinds{"do", "first", "steps", "together", "random"};
constexpr std::array<std::string_view, 6> k_settings{"when",    "keep",   "cooldown",
                                                     "at_most", "repeat", "result"};

std::string_view trimmed(std::string_view part) {
    const std::size_t first = part.find_first_not_of(' ');
    return first == std::string_view::npos
               ? std::string_view{}
               : part.substr(first, part.find_last_not_of(' ') - first + 1);
}

// Reads a tree's file, keeping the first mistake.
class Reader {
public:
    explicit Reader(const core::Config& config) : m_config(config) {}

    core::Result<Tree> read() {
        for (const std::string_view key : m_config.keys_in("")) {
            fail(std::format("'{}' isn't a setting", key));
        }
        for (const std::string_view table : m_config.tables_in("")) {
            if (table != "values" && table != "tree" && table != "nodes") {
                fail(std::format("'{}' isn't a table of a behavior: there are values, tree and "
                                 "nodes",
                                 table));
            }
        }
        for (const std::string_view key : m_config.keys_in("tree")) {
            if (key != "start") {
                fail(std::format("'tree.{}' isn't a setting", key));
            }
        }
        for (const std::string_view key : m_config.keys_in("nodes")) {
            fail(std::format("'nodes.{}' must be a table", key));
        }
        read_values();
        const auto start = m_config.get_string("tree.start");
        if (!start.has_value()) {
            fail("A behavior needs [tree] with start = \"...\", the node it begins with");
        } else {
            read_node(std::string(*start), "tree.start");
        }
        // Read from the start, so one that nothing leads to is most often a misspelled name.
        for (const std::string_view node : m_config.tables_in("nodes")) {
            if (std::ranges::none_of(m_tree.nodes,
                                     [&](const TreeNode& used) { return used.name == node; })) {
                fail(std::format("Nothing leads to 'nodes.{}'", node));
            }
        }
        if (m_failed.has_value()) {
            return *m_failed;
        }
        return std::move(m_tree);
    }

private:
    void fail(std::string message) {
        if (!m_failed.has_value()) {
            m_failed = core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
        }
    }

    void read_values() {
        for (const std::string_view name : m_config.keys_in("values")) {
            const std::string key = std::format("values.{}", name);
            float value = 0.0f;
            bool is_flag = false;
            if (const auto flag = m_config.get_bool(key)) {
                value = *flag ? 1.0f : 0.0f;
                is_flag = true;
            } else if (const auto number = m_config.get_float(key)) {
                value = static_cast<float>(*number);
            } else {
                fail(std::format("'{}' must be a number, true or false", key));
            }
            m_tree.names.emplace(std::string(name), m_tree.values.size());
            m_tree.values.push_back(value);
            m_flags.push_back(is_flag);
        }
    }

    // Adds it and all inside it, and returns where it is.
    std::size_t read_node(const std::string& name, const std::string& from) {
        const std::string key = "nodes." + name;
        if (!m_config.has_table(key)) {
            fail(std::format("'{}': there is no 'nodes.{}'", from, name));
            return 0;
        }
        if (std::ranges::find(m_above, name) != m_above.end()) {
            fail(std::format("'{}' leads back to '{}', which it is inside of", from, name));
            return 0;
        }
        if (m_tree.nodes.size() >= k_most_nodes) {
            fail(std::format("A behavior can have {} nodes, each as often as it is used",
                             k_most_nodes));
            return 0;
        }
        const std::size_t index = m_tree.nodes.size();
        m_tree.nodes.push_back({.name = name});
        TreeNode node = read_settings(name, key);

        std::vector<std::string_view> kinds;
        for (const std::string_view kind : k_kinds) {
            if (m_config.contains(std::format("{}.{}", key, kind))) {
                kinds.push_back(kind);
            }
        }
        if (kinds.size() != 1) {
            fail(std::format("'{}' needs one of do, first, steps, together and random", key));
            return index;
        }
        for (const std::string_view table : m_config.tables_in(key)) {
            fail(std::format("'{}.{}' can't be a table", key, table));
        }
        if (kinds.front() == "do") {
            read_action(node, key);
        } else {
            read_inside(node, name, key, kinds.front());
        }
        m_tree.nodes[index] = std::move(node);
        return index;
    }

    void read_inside(TreeNode& node, const std::string& name, const std::string& key,
                     std::string_view kind) {
        node.kind = kind == "first"      ? TreeNode::Kind::First
                    : kind == "steps"    ? TreeNode::Kind::Steps
                    : kind == "together" ? TreeNode::Kind::Together
                                         : TreeNode::Kind::Random;
        for (const std::string_view setting : m_config.keys_in(key)) {
            if (setting != kind && std::ranges::find(k_settings, setting) == k_settings.end()) {
                fail(std::format("'{}.{}' isn't a setting", key, setting));
            }
        }
        const std::string list = std::format("{}.{}", key, kind);
        const auto names = m_config.get_string_list(list);
        if (!names.has_value() || names->empty()) {
            fail(std::format("'{}' must be a list of nodes' names", list));
            return;
        }
        m_above.push_back(name);
        for (const std::string& inside : *names) {
            if (m_failed.has_value()) {
                break;
            }
            node.inside.push_back(read_node(inside, list));
        }
        m_above.pop_back();
    }

    void read_action(TreeNode& node, const std::string& key) {
        Action action;
        const auto name = m_config.get_string(key + ".do");
        if (!name.has_value() || name->empty()) {
            fail(std::format("'{}.do' must be an action's name", key));
            return;
        }
        action.name = std::string(*name);
        for (const std::string_view setting : m_config.keys_in(key)) {
            if (setting != "do" && std::ranges::find(k_settings, setting) == k_settings.end()) {
                action.settings.emplace_back(std::string(setting),
                                             *m_config.value(std::format("{}.{}", key, setting)));
            }
        }
        action.id = static_cast<std::uint32_t>(m_tree.actions.size());
        node.action = m_tree.actions.size();
        m_tree.actions.push_back(std::move(action));
    }

    TreeNode read_settings(const std::string& name, const std::string& key) {
        TreeNode node{.name = name};
        const auto seconds = [&](const char* setting) -> std::optional<float> {
            const std::string full = std::format("{}.{}", key, setting);
            if (!m_config.contains(full)) {
                return std::nullopt;
            }
            const auto value = m_config.get_float(full);
            if (!value.has_value() || !(*value >= 0.0) || !(*value <= 1e6)) {
                fail(std::format("'{}' must be a number of seconds", full));
                return std::nullopt;
            }
            return static_cast<float>(*value);
        };
        node.cooldown = seconds("cooldown").value_or(0.0f);
        node.at_most = seconds("at_most");

        if (const std::string when = key + ".when"; m_config.contains(when)) {
            if (const auto one = m_config.get_string(when)) {
                node.when.push_back(read_condition(*one, when));
            } else if (const auto all = m_config.get_string_list(when)) {
                for (const std::string& condition : *all) {
                    node.when.push_back(read_condition(condition, when));
                }
            } else {
                fail(std::format("'{}' must be a condition or a list of them", when));
            }
        }
        if (const std::string keep = key + ".keep"; m_config.contains(keep)) {
            const auto value = m_config.get_bool(keep);
            if (!value.has_value()) {
                fail(std::format("'{}' must be true or false", keep));
            }
            node.keep = value.value_or(false);
        }
        if (const std::string repeat = key + ".repeat"; m_config.contains(repeat)) {
            const auto count = m_config.get_int(repeat);
            if (m_config.get_bool(repeat) == true) {
                node.repeat = std::nullopt;
            } else if (count.has_value() && *count >= 1) {
                node.repeat = *count;
            } else {
                fail(std::format("'{}' must be true, for on and on, or how often", repeat));
            }
        }
        if (const std::string result = key + ".result"; m_config.contains(result)) {
            const auto value = m_config.get_string(result);
            if (value == "done") {
                node.result = Status::Done;
            } else if (value == "failed") {
                node.result = Status::Failed;
            } else {
                fail(std::format("'{}' must be \"done\" or \"failed\"", result));
            }
        }
        return node;
    }

    TreeCondition read_condition(std::string_view text, const std::string& key) {
        TreeCondition condition;
        text = trimmed(text);
        const std::size_t sign = text.find_first_of("<>");
        std::string_view name = trimmed(text.substr(0, sign));
        if (sign == std::string_view::npos && name.starts_with('!')) {
            condition.test = TreeCondition::Test::Off;
            name = trimmed(name.substr(1));
        }
        const auto found = m_tree.names.find(name);
        if (found == m_tree.names.end()) {
            fail(std::format("'{}': there is no value '{}' in [values]", key, name));
            return condition;
        }
        condition.value = found->second;
        if (m_flags[found->second] != (sign == std::string_view::npos)) {
            fail(
                m_flags[found->second]
                    ? std::format("'{}': '{}' is true or false, so it can't be compared", key, name)
                    : std::format("'{}': compare the number '{}' with < or >", key, name));
            return condition;
        }
        if (sign == std::string_view::npos) {
            return condition;
        }
        const bool equal = text.substr(sign + 1).starts_with('=');
        if (text[sign] == '>') {
            condition.test = equal ? TreeCondition::Test::AtLeast : TreeCondition::Test::Above;
        } else {
            condition.test = equal ? TreeCondition::Test::AtMost : TreeCondition::Test::Below;
        }
        const std::string_view number = trimmed(text.substr(sign + (equal ? 2 : 1)));
        const auto [end, error] =
            core::parse_number(number.data(), number.data() + number.size(), condition.than);
        if (number.empty() || error != std::errc{} || end != number.data() + number.size()) {
            fail(std::format("'{}': '{}' isn't a number", key, number));
        }
        return condition;
    }

    const core::Config& m_config;
    Tree m_tree;
    // Which of the values are true or false.
    std::vector<bool> m_flags;
    // The nodes that the one being read is inside of.
    std::vector<std::string> m_above;
    std::optional<core::Error> m_failed;
};

} // namespace

bool TreeCondition::holds(const std::vector<float>& values) const {
    const float now = values[value];
    switch (test) {
    case Test::On:
        return now != 0.0f;
    case Test::Off:
        return now == 0.0f;
    case Test::Above:
        return now > than;
    case Test::AtLeast:
        return now >= than;
    case Test::Below:
        return now < than;
    case Test::AtMost:
        return now <= than;
    }
    return false;
}

core::Result<Tree> read_tree(std::string_view text) {
    const core::Result<core::Config> config = core::Config::parse(text);
    if (!config.has_value()) {
        return config.error();
    }
    return Reader(config.value()).read();
}

} // namespace dream::modules
