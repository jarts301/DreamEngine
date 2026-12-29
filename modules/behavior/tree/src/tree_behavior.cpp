// Behavior trees from TOML files (ADR 0179). docs/guides/enemies.md describes the file.

#include "dream/behavior/behavior.h"
#include "dream/core/module_registry.h"
#include "tree.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace behavior;

// What interrupted another and then couldn't be done isn't tried again for this long, or the two
// would take turns each frame.
constexpr double k_retry_seconds = 0.5;
constexpr std::size_t k_none = static_cast<std::size_t>(-1);

template <typename To, typename From> core::Handle<To> retag(core::Handle<From> handle) {
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

struct NodeState {
    bool running = false;
    // Whether it has yet to begin what it does, as when it repeats.
    bool fresh = true;
    // Which of those inside it is at.
    std::size_t at = k_none;
    float elapsed = 0.0f;
    std::int64_t done = 0;
    // By the mind's own clock.
    double rests_until = 0.0;
    double refused_until = 0.0;
};

struct Mind {
    PlanHandle plan;
    std::vector<float> values;
    std::vector<NodeState> states;
    double clock = 0.0;
    std::uint32_t random = 1;
};

// One update of one mind.
class Turn {
public:
    Turn(const Tree& tree, Mind& mind, Actor& actor, float seconds)
        : m_tree(tree), m_mind(mind), m_actor(actor), m_seconds(seconds) {}

    Status go_on(std::size_t index) {
        const TreeNode& node = m_tree.nodes[index];
        NodeState& state = m_mind.states[index];
        if (!state.running) {
            if (!can_begin(index)) {
                return Status::Failed;
            }
            state.running = true;
            state.fresh = true;
            state.elapsed = 0.0f;
            state.done = 0;
        } else {
            state.elapsed += m_seconds;
            if ((!node.keep && !holds(node)) ||
                (node.at_most.has_value() && state.elapsed >= *node.at_most)) {
                stop(index);
                return node.result.value_or(Status::Failed);
            }
        }
        Status status = work(node, state);
        if (status == Status::Running) {
            return status;
        }
        state.fresh = true;
        state.at = k_none;
        if (status == Status::Done && (!node.repeat.has_value() || ++state.done < *node.repeat)) {
            // Again from the next update on, so that one that ends at once doesn't go on forever.
            return Status::Running;
        }
        end(node, state);
        return node.result.value_or(status);
    }

    void stop(std::size_t index) {
        const TreeNode& node = m_tree.nodes[index];
        NodeState& state = m_mind.states[index];
        if (!state.running) {
            return;
        }
        for (const std::size_t inside : node.inside) {
            stop(inside);
        }
        if (node.kind == TreeNode::Kind::Do && !state.fresh) {
            m_actor.stop(m_tree.actions[node.action]);
        }
        end(node, state);
    }

private:
    void end(const TreeNode& node, NodeState& state) {
        state.running = false;
        state.fresh = true;
        state.at = k_none;
        state.rests_until = m_mind.clock + static_cast<double>(node.cooldown);
    }

    [[nodiscard]] bool holds(const TreeNode& node) const {
        return std::ranges::all_of(
            node.when, [&](const TreeCondition& one) { return one.holds(m_mind.values); });
    }

    // As far as its own conditions, and those of what it would begin with, tell.
    [[nodiscard]] bool can_begin(std::size_t index) const {
        const TreeNode& node = m_tree.nodes[index];
        if (m_mind.clock < m_mind.states[index].rests_until || !holds(node)) {
            return false;
        }
        const auto can = [&](std::size_t inside) { return can_begin(inside); };
        switch (node.kind) {
        case TreeNode::Kind::Do:
            return true;
        case TreeNode::Kind::Steps:
        case TreeNode::Kind::Together:
            return can(node.inside.front());
        case TreeNode::Kind::First:
        case TreeNode::Kind::Random:
            return std::ranges::any_of(node.inside, can);
        }
        return false;
    }

    // Whether something it does mustn't be cut short.
    [[nodiscard]] bool keeps(std::size_t index) const {
        const TreeNode& node = m_tree.nodes[index];
        return m_mind.states[index].running &&
               (node.keep || std::ranges::any_of(
                                 node.inside, [&](std::size_t inside) { return keeps(inside); }));
    }

    Status work(const TreeNode& node, NodeState& state) {
        const bool begins = std::exchange(state.fresh, false);
        switch (node.kind) {
        case TreeNode::Kind::Do:
            return m_actor.act(m_tree.actions[node.action], begins, m_seconds);
        case TreeNode::Kind::First:
            return first(node, state);
        case TreeNode::Kind::Steps:
            return steps(node, state);
        case TreeNode::Kind::Together:
            return together(node, begins);
        case TreeNode::Kind::Random:
            return random(node, state);
        }
        return Status::Failed;
    }

    Status first(const TreeNode& node, NodeState& state) {
        for (std::size_t i = 0; i < node.inside.size(); ++i) {
            const std::size_t inside = node.inside[i];
            NodeState& child = m_mind.states[inside];
            const bool interrupts = state.at != k_none && i < state.at;
            if (interrupts) {
                if (keeps(node.inside[state.at]) || m_mind.clock < child.refused_until ||
                    !can_begin(inside)) {
                    continue;
                }
                stop(node.inside[state.at]);
                state.at = k_none;
            }
            const Status status = go_on(inside);
            if (status == Status::Running) {
                state.at = i;
                return status;
            }
            state.at = k_none;
            if (status == Status::Done) {
                return status;
            }
            if (interrupts) {
                child.refused_until = m_mind.clock + k_retry_seconds;
            }
        }
        return Status::Failed;
    }

    Status steps(const TreeNode& node, NodeState& state) {
        for (state.at = state.at == k_none ? 0 : state.at; state.at < node.inside.size();
             ++state.at) {
            const Status status = go_on(node.inside[state.at]);
            if (status != Status::Done) {
                return status;
            }
        }
        return Status::Done;
    }

    Status together(const TreeNode& node, bool begins) {
        const Status status = go_on(node.inside.front());
        for (const std::size_t inside : node.inside | std::views::drop(1)) {
            // One that has ended waits for the first of them.
            if (status == Status::Running && (begins || m_mind.states[inside].running)) {
                (void)go_on(inside);
            } else {
                stop(inside);
            }
        }
        return status;
    }

    Status random(const TreeNode& node, NodeState& state) {
        if (state.at == k_none) {
            std::vector<std::size_t> able;
            for (std::size_t i = 0; i < node.inside.size(); ++i) {
                if (can_begin(node.inside[i])) {
                    able.push_back(i);
                }
            }
            if (able.empty()) {
                return Status::Failed;
            }
            // xorshift32
            std::uint32_t& number = m_mind.random;
            number ^= number << 13;
            number ^= number >> 17;
            number ^= number << 5;
            state.at = able[(number >> 8) % able.size()];
        }
        return go_on(node.inside[state.at]);
    }

    const Tree& m_tree;
    Mind& m_mind;
    Actor& m_actor;
    float m_seconds = 0.0f;
};

class TreeBehaviors final : public Behaviors {
public:
    [[nodiscard]] core::Result<PlanHandle> create_plan(std::string_view text) override {
        core::Result<Tree> tree = read_tree(text);
        if (!tree.has_value()) {
            return tree.error();
        }
        return retag<PlanTag>(m_trees.create(std::move(tree).value()));
    }

    [[nodiscard]] std::span<const Action> actions(PlanHandle plan) const override {
        const Tree* const tree = m_trees.get(retag<Tree>(plan));
        return tree != nullptr ? std::span<const Action>(tree->actions) : std::span<const Action>{};
    }

    [[nodiscard]] core::Result<MindHandle> create_mind(PlanHandle plan,
                                                       std::uint32_t seed) override {
        const Tree* const tree = m_trees.get(retag<Tree>(plan));
        if (tree == nullptr) {
            return core::Error{core::ErrorCode::NotFound, "There is no such plan"};
        }
        // Spread out, as seeds are often 1, 2, 3.
        const std::uint32_t random = seed * 2654435761u + 0x9E3779B9u;
        return retag<MindTag>(
            m_minds.create(Mind{.plan = plan,
                                .values = tree->values,
                                .states = std::vector<NodeState>(tree->nodes.size()),
                                .random = random == 0 ? 1 : random}));
    }

    void destroy_plan(PlanHandle plan) override {
        m_trees.destroy(retag<Tree>(plan));
    }
    void destroy_mind(MindHandle mind) override {
        m_minds.destroy(retag<Mind>(mind));
    }

    bool set(MindHandle handle, std::string_view name, float value) override {
        Mind* const mind = m_minds.get(retag<Mind>(handle));
        const Tree* const tree = mind != nullptr ? m_trees.get(retag<Tree>(mind->plan)) : nullptr;
        if (tree == nullptr) {
            return false;
        }
        const auto found = tree->names.find(name);
        if (found == tree->names.end()) {
            return false;
        }
        mind->values[found->second] = value;
        return true;
    }

    void update(MindHandle handle, float seconds, Actor& actor) override {
        Mind* const mind = m_minds.get(retag<Mind>(handle));
        const Tree* const tree = mind != nullptr ? m_trees.get(retag<Tree>(mind->plan)) : nullptr;
        if (tree == nullptr) {
            return;
        }
        mind->clock += static_cast<double>(seconds);
        // Once it has ended, whichever way, it begins again at the next update.
        (void)Turn(*tree, *mind, actor, seconds).go_on(0);
    }

    void reset(MindHandle handle, Actor& actor) override {
        Mind* const mind = m_minds.get(retag<Mind>(handle));
        const Tree* const tree = mind != nullptr ? m_trees.get(retag<Tree>(mind->plan)) : nullptr;
        if (tree == nullptr) {
            return;
        }
        Turn(*tree, *mind, actor, 0.0f).stop(0);
        std::ranges::fill(mind->states, NodeState{});
    }

    [[nodiscard]] std::string describe(MindHandle handle) const override {
        const Mind* const mind = m_minds.get(retag<Mind>(handle));
        const Tree* const tree = mind != nullptr ? m_trees.get(retag<Tree>(mind->plan)) : nullptr;
        std::string text;
        if (tree == nullptr) {
            return text;
        }
        // Down to the action. Of those done together, the one that decides.
        std::size_t index = 0;
        while (mind->states[index].running) {
            const TreeNode& node = tree->nodes[index];
            text += text.empty() ? node.name : " > " + node.name;
            const auto next = std::ranges::find_if(
                node.inside, [&](std::size_t inside) { return mind->states[inside].running; });
            if (next == node.inside.end()) {
                break;
            }
            index = *next;
        }
        return text;
    }

private:
    core::HandlePool<Tree> m_trees;
    core::HandlePool<Mind> m_minds;
};

core::Result<std::unique_ptr<Behaviors>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Behaviors>{std::make_unique<TreeBehaviors>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_behavior_tree(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Behaviors>{.name = "tree", .create = &create});
}

} // namespace dream::modules
