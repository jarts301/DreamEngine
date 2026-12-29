// Reads a graph from a TOML file and plays it (ADR 0161). docs/guides/animation.md describes the
// file.

#include "dream/animation_graph/animation_graph.h"
#include "dream/core/config.h"
#include "dream/core/math/vector.h"
#include "dream/core/module_registry.h"
#include "dream/core/numbers.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace animation_graph;
using core::Vec2;

// The same handle, for the module's pool of the type it names, or the other way.
template <typename To, typename From> core::Handle<To> retag(core::Handle<From> handle) {
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

// The states of a layer that show at once, while it changes again before the last change ended.
constexpr std::size_t k_most_playing = 4;

struct Parameter {
    enum class Kind : std::uint8_t { Number, Flag, Trigger };
    Kind kind = Kind::Number;
    float initial = 0.0f;
};

struct Condition {
    enum class Test : std::uint8_t { On, Off, Above, AtLeast, Below, AtMost };
    std::size_t parameter = 0;
    Test test = Test::On;
    float value = 0.0f;
};

struct Change {
    std::size_t to = 0;
    // All must hold.
    std::vector<Condition> when;
    // The part of the state that must have played.
    float after = 0.0f;
    float fade = 0.2f;
    double priority = 0.0;
};

struct State {
    std::string name;
    std::vector<std::uint32_t> clips;
    // Where each clip is among the numbers that blend them.
    std::vector<Vec2> at;
    std::optional<std::size_t> across;
    std::optional<std::size_t> along;
    float rate = 1.0f;
    std::optional<std::size_t> rate_by;
    bool loop = true;
    std::vector<Change> changes;
};

struct Layer {
    std::size_t start = 0;
    std::vector<State> states;
    // From any state but the one they lead to.
    std::vector<Change> any;
};

struct Graph {
    std::map<std::string, std::size_t, std::less<>> names;
    std::vector<Parameter> parameters;
    std::vector<GraphLayer> described;
    std::vector<Layer> layers;
    std::vector<float> durations;
    // How long a trigger waits for a state that takes it.
    float remember = 0.2f;
};

struct Playing {
    std::size_t state = 0;
    // From 0 to 1.
    float phase = 0.0f;
    // The same without starting over.
    float played = 0.0f;
    float weight = 1.0f;
    float fade = 0.0f;
};

struct Instance {
    GraphHandle graph;
    std::vector<float> values;
    // For triggers: how long each has waited, or below 0 while it isn't set.
    std::vector<float> waited;
    // Each layer's states that show, the current one last.
    std::vector<std::vector<Playing>> layers;
};

core::Error mistake(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

// Reads a graph file, keeping the first mistake.
class Reader {
public:
    Reader(const core::Config& config, std::span<const GraphClip> clips)
        : m_config(config), m_clips(clips) {}

    core::Result<Graph> read() {
        read_parameters();
        const auto names = m_config.get_string_list("graph.layers");
        if (!names.has_value() || names->empty()) {
            return mistake("A graph needs [graph] with layers = [\"...\"], its layers in order");
        }
        known("graph", {"layers", "remember"});
        number("graph.remember", m_graph.remember, 0.0f, 60.0f);
        for (const GraphClip& clip : m_clips) {
            m_graph.durations.push_back(clip.duration);
        }
        for (const std::string& name : *names) {
            if (name == "graph" || name == "parameters") {
                fail(std::format("A layer can't be named '{}'", name));
                break;
            }
            read_layer(name);
        }
        std::vector<std::string_view> tables = m_config.tables_in("");
        for (const std::string_view table : tables) {
            if (table != "graph" && table != "parameters" &&
                std::ranges::find(*names, table) == names->end()) {
                fail(std::format("'{}' isn't in graph.layers", table));
            }
        }
        if (m_failed.has_value()) {
            return *m_failed;
        }
        return std::move(m_graph);
    }

private:
    void fail(std::string message) {
        if (!m_failed.has_value()) {
            m_failed = mistake(std::move(message));
        }
    }

    void known(std::string_view table, std::initializer_list<std::string_view> names) {
        for (const std::string_view key : m_config.keys_in(table)) {
            if (std::ranges::find(names, key) == names.end()) {
                fail(std::format("'{}.{}' isn't a setting", table, key));
            }
        }
        for (const std::string_view key : m_config.tables_in(table)) {
            if (std::ranges::find(names, key) == names.end()) {
                fail(std::format("'{}.{}' isn't a table of a graph", table, key));
            }
        }
    }

    void number(const std::string& key, float& into, float lowest, float highest) {
        if (!m_config.contains(key)) {
            return;
        }
        const std::optional<double> value = m_config.get_float(key);
        if (!value.has_value() || !(*value >= lowest && *value <= highest)) {
            fail(std::format("'{}' must be a number from {} to {}", key, lowest, highest));
            return;
        }
        into = static_cast<float>(*value);
    }

    void read_parameters() {
        for (const std::string_view name : m_config.keys_in("parameters")) {
            const std::string key = std::format("parameters.{}", name);
            Parameter parameter;
            if (const auto flag = m_config.get_bool(key)) {
                parameter = {Parameter::Kind::Flag, *flag ? 1.0f : 0.0f};
            } else if (const auto value = m_config.get_float(key)) {
                parameter = {Parameter::Kind::Number, static_cast<float>(*value)};
            } else if (m_config.get_string(key) == "trigger") {
                parameter = {Parameter::Kind::Trigger, 0.0f};
            } else {
                fail(std::format("'{}' must be a number, true, false or \"trigger\"", key));
            }
            m_graph.names.emplace(std::string(name), m_graph.parameters.size());
            m_graph.parameters.push_back(parameter);
        }
    }

    std::optional<std::size_t> parameter(std::string_view name, const std::string& key) {
        const auto found = m_graph.names.find(name);
        if (found == m_graph.names.end()) {
            fail(std::format("'{}': there is no parameter '{}'", key, name));
            return std::nullopt;
        }
        return found->second;
    }

    std::optional<std::size_t> number_parameter(std::string_view name, const std::string& key) {
        const std::optional<std::size_t> found = parameter(name, key);
        if (found.has_value() && m_graph.parameters[*found].kind != Parameter::Kind::Number) {
            fail(std::format("'{}': '{}' isn't a number", key, name));
        }
        return found;
    }

    void read_layer(const std::string& name) {
        if (!m_config.contains(name + ".start")) {
            fail(std::format("Layer '{}' needs a start, the state it begins in", name));
            return;
        }
        known(name, {"start", "joints", "states", "any"});
        GraphLayer described{.name = name, .joints = {}};
        if (m_config.contains(name + ".joints")) {
            const auto joints = m_config.get_string_list(name + ".joints");
            if (!joints.has_value()) {
                fail(std::format("'{}.joints' must be a list of joints' names", name));
                return;
            }
            described.joints.assign(joints->begin(), joints->end());
        }
        if (described.joints.empty() != m_graph.layers.empty()) {
            fail(m_graph.layers.empty()
                     ? std::format("Layer '{}' is the first, which moves every joint, so it takes "
                                   "no joints",
                                   name)
                     : std::format("Layer '{}' needs joints, those it moves over the layers before "
                                   "it",
                                   name));
            return;
        }
        m_graph.described.push_back(std::move(described));

        // Every name first, as changes lead to states further down.
        const std::string states = name + ".states";
        std::vector<std::string> names;
        for (const std::string_view state : m_config.tables_in(states)) {
            names.emplace_back(state);
        }
        const auto state_named = [&](std::string_view state,
                                     const std::string& key) -> std::size_t {
            const auto found = std::ranges::find(names, state);
            if (found == names.end()) {
                fail(std::format("'{}': layer '{}' has no state '{}'", key, name, state));
                return 0;
            }
            return static_cast<std::size_t>(found - names.begin());
        };
        const auto changes = [&](const std::string& table) {
            std::vector<Change> read;
            for (const std::string_view to : m_config.tables_in(table)) {
                const std::string key = std::format("{}.{}", table, to);
                read.push_back(read_change(key));
                read.back().to = state_named(to, key);
            }
            std::ranges::stable_sort(read, std::greater{}, &Change::priority);
            return read;
        };

        Layer layer;
        const auto start = m_config.get_string(name + ".start");
        layer.start = state_named(start.value_or(""), name + ".start");
        for (const std::string& state : names) {
            const std::string key = std::format("{}.{}", states, state);
            layer.states.push_back(read_state(state, key));
            layer.states.back().changes = changes(key + ".to");
        }
        layer.any = changes(name + ".any");
        m_graph.layers.push_back(std::move(layer));
    }

    std::uint32_t clip_named(std::string_view name, const std::string& key) {
        const auto found = std::ranges::find(m_clips, name, &GraphClip::name);
        if (found == m_clips.end()) {
            fail(std::format("'{}': the model has no clip '{}'", key, name));
            return 0;
        }
        return static_cast<std::uint32_t>(found - m_clips.begin());
    }

    State read_state(const std::string& name, const std::string& key) {
        known(key, {"clip", "clips", "blend", "at", "rate", "loop", "to"});
        State state;
        state.name = name;
        if (const std::string loop = key + ".loop"; m_config.contains(loop)) {
            const std::optional<bool> value = m_config.get_bool(loop);
            if (!value.has_value()) {
                fail(std::format("'{}' must be true or false", loop));
            }
            state.loop = value.value_or(true);
        }
        if (const std::string rate = key + ".rate"; m_config.get_string(rate).has_value()) {
            state.rate_by = number_parameter(*m_config.get_string(rate), rate);
        } else {
            number(rate, state.rate, -100.0f, 100.0f);
        }

        const std::string clip = key + ".clip";
        const std::string clips = key + ".clips";
        if (m_config.contains(clip)) {
            for (const char* other : {".clips", ".blend", ".at"}) {
                if (m_config.contains(key + other)) {
                    fail(std::format("'{}' has a clip, so it can't have '{}'", key, other + 1));
                }
            }
            state.clips = {clip_named(m_config.get_string(clip).value_or(""), clip)};
            state.at = {Vec2{}};
            return state;
        }
        if (!m_config.contains(clips)) {
            // Shows the layers before it.
            return state;
        }

        const std::string blend = key + ".blend";
        std::size_t axes = 1;
        if (const auto one = m_config.get_string(blend)) {
            state.across = number_parameter(*one, blend);
        } else if (const auto two = m_config.get_string_list(blend);
                   two.has_value() && two->size() == 2) {
            state.across = number_parameter((*two)[0], blend);
            state.along = number_parameter((*two)[1], blend);
            axes = 2;
        } else {
            fail(std::format("'{}' must name a parameter, or a list of two", blend));
        }
        const auto names = m_config.get_string_list(clips);
        const auto at = m_config.get_float_list(key + ".at");
        if (!names.has_value() || names->empty() || !at.has_value() ||
            at->size() != names->size() * axes) {
            fail(std::format("'{}' needs clips, and in at {} for each", key,
                             axes == 1 ? "a number" : "two numbers"));
            return state;
        }
        for (std::size_t i = 0; i < names->size(); ++i) {
            state.clips.push_back(clip_named((*names)[i], clips));
            Vec2 place{static_cast<float>((*at)[i * axes]), 0.0f};
            if (axes == 2) {
                place.y = static_cast<float>((*at)[i * axes + 1]);
            }
            if (std::ranges::find(state.at, place) != state.at.end()) {
                fail(std::format("'{}.at' has two clips in one place", key));
            }
            state.at.push_back(place);
        }
        return state;
    }

    Change read_change(const std::string& key) {
        known(key, {"when", "after", "fade", "priority"});
        Change change;
        number(key + ".after", change.after, 0.0f, 1000.0f);
        number(key + ".fade", change.fade, 0.0f, 60.0f);
        float priority = 0.0f;
        number(key + ".priority", priority, -1000.0f, 1000.0f);
        change.priority = priority;
        const std::string when = key + ".when";
        if (m_config.contains(when)) {
            const auto tests = m_config.get_string_list(when);
            if (!tests.has_value()) {
                fail(std::format("'{}' must be a list, such as [\"speed > 1\", \"!armed\"]", when));
                return change;
            }
            for (const std::string& test : *tests) {
                change.when.push_back(read_condition(test, when));
            }
        }
        if (change.when.empty() && change.after <= 0.0f) {
            fail(std::format("'{}' needs a when or an after, or it would happen at once", key));
        }
        return change;
    }

    Condition read_condition(std::string_view text, const std::string& key) {
        const auto trimmed = [](std::string_view part) {
            const std::size_t first = part.find_first_not_of(' ');
            return first == std::string_view::npos
                       ? std::string_view{}
                       : part.substr(first, part.find_last_not_of(' ') - first + 1);
        };
        Condition condition;
        text = trimmed(text);
        const std::size_t sign = text.find_first_of("<>");
        if (sign == std::string_view::npos) {
            if (text.starts_with('!')) {
                condition.test = Condition::Test::Off;
                text = trimmed(text.substr(1));
            }
            const std::optional<std::size_t> found = parameter(text, key);
            condition.parameter = found.value_or(0);
            if (found.has_value()) {
                const Parameter::Kind kind = m_graph.parameters[*found].kind;
                if (kind == Parameter::Kind::Number) {
                    fail(std::format("'{}': compare the number '{}' with < or >", key, text));
                } else if (kind == Parameter::Kind::Trigger &&
                           condition.test == Condition::Test::Off) {
                    fail(std::format("'{}': the trigger '{}' can't be waited out", key, text));
                }
            }
            return condition;
        }
        condition.parameter = number_parameter(trimmed(text.substr(0, sign)), key).value_or(0);
        const bool equal = text.substr(sign + 1).starts_with('=');
        if (text[sign] == '>') {
            condition.test = equal ? Condition::Test::AtLeast : Condition::Test::Above;
        } else {
            condition.test = equal ? Condition::Test::AtMost : Condition::Test::Below;
        }
        const std::string_view value = trimmed(text.substr(sign + (equal ? 2 : 1)));
        const auto [end, error] =
            core::parse_number(value.data(), value.data() + value.size(), condition.value);
        if (value.empty() || error != std::errc{} || end != value.data() + value.size()) {
            fail(std::format("'{}': '{}' isn't a number", key, value));
        }
        return condition;
    }

    const core::Config& m_config;
    std::span<const GraphClip> m_clips;
    Graph m_graph;
    std::optional<core::Error> m_failed;
};

// How much of each clip to play: all of the one at `place`, and between them parts of those around
// it. Each clip loses weight on the way to each other one ("gradient bands", Johansen 2009).
void blend_weights(const State& state, Vec2 place, std::vector<float>& weights) {
    weights.assign(state.clips.size(), 0.0f);
    float total = 0.0f;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        float weight = 1.0f;
        for (std::size_t j = 0; j < weights.size(); ++j) {
            if (i != j) {
                const Vec2 way = state.at[j] - state.at[i];
                const float part = core::dot(place - state.at[i], way) / core::dot(way, way);
                weight = std::min(weight, 1.0f - part);
            }
        }
        weights[i] = std::max(weight, 0.0f);
        total += weights[i];
    }
    if (!(total > 0.0f)) {
        weights.assign(weights.size(), 0.0f);
        weights.front() = 1.0f;
        return;
    }
    for (float& weight : weights) {
        weight /= total;
    }
}

class Graphs final : public AnimationGraphs {
public:
    core::Result<GraphHandle> create_graph(std::string_view text,
                                           std::span<const GraphClip> clips) override {
        const core::Result<core::Config> config = core::Config::parse(text);
        if (!config.has_value()) {
            return config.error();
        }
        core::Result<Graph> graph = Reader(config.value(), clips).read();
        if (!graph.has_value()) {
            return graph.error();
        }
        return retag<GraphTag>(m_graphs.create(std::move(graph).value()));
    }

    std::span<const GraphLayer> layers(GraphHandle handle) const override {
        const Graph* const graph = m_graphs.get(retag<Graph>(handle));
        return graph != nullptr ? std::span<const GraphLayer>(graph->described)
                                : std::span<const GraphLayer>{};
    }

    core::Result<InstanceHandle> create_instance(GraphHandle handle) override {
        const Graph* const graph = m_graphs.get(retag<Graph>(handle));
        if (graph == nullptr) {
            return mistake("The graph doesn't exist");
        }
        Instance instance{.graph = handle};
        for (const Parameter& parameter : graph->parameters) {
            instance.values.push_back(parameter.initial);
        }
        instance.waited.assign(graph->parameters.size(), -1.0f);
        for (const Layer& layer : graph->layers) {
            instance.layers.push_back({Playing{.state = layer.start}});
        }
        return retag<InstanceTag>(m_instances.create(std::move(instance)));
    }

    void destroy_graph(GraphHandle graph) override {
        m_graphs.destroy(retag<Graph>(graph));
    }
    void destroy_instance(InstanceHandle instance) override {
        m_instances.destroy(retag<Instance>(instance));
    }

    bool set(InstanceHandle handle, std::string_view name, float value) override {
        const auto [instance, graph, index] = find(handle, name);
        if (instance == nullptr || graph->parameters[index].kind == Parameter::Kind::Trigger ||
            !std::isfinite(value)) {
            return false;
        }
        instance->values[index] = value;
        return true;
    }

    bool trigger(InstanceHandle handle, std::string_view name) override {
        const auto [instance, graph, index] = find(handle, name);
        if (instance == nullptr || graph->parameters[index].kind != Parameter::Kind::Trigger) {
            return false;
        }
        instance->waited[index] = 0.0f;
        return true;
    }

    void update(InstanceHandle handle, float seconds, std::vector<Play>& plays) override {
        plays.clear();
        Instance* const instance = m_instances.get(retag<Instance>(handle));
        const Graph* const graph =
            instance != nullptr ? m_graphs.get(retag<Graph>(instance->graph)) : nullptr;
        if (graph == nullptr) {
            return;
        }
        seconds = std::max(seconds, 0.0f);
        m_taken.assign(graph->parameters.size(), false);
        for (std::size_t i = 0; i < graph->layers.size(); ++i) {
            const Layer& layer = graph->layers[i];
            std::vector<Playing>& playing = instance->layers[i];
            change(layer, *instance, playing);
            fade(playing, seconds);
            for (Playing& state : playing) {
                play(*graph, *instance, layer.states[state.state], state, seconds,
                     static_cast<std::uint32_t>(i), &state == &playing.back(), plays);
            }
        }
        // Each layer has seen the triggers by now, so one can change several.
        for (std::size_t i = 0; i < m_taken.size(); ++i) {
            float& waited = instance->waited[i];
            if (waited >= 0.0f) {
                waited += seconds;
                if (m_taken[i] || waited > graph->remember) {
                    waited = -1.0f;
                }
            }
        }
    }

    std::optional<LayerState> state(InstanceHandle handle, std::uint32_t layer) const override {
        const Instance* const instance = m_instances.get(retag<Instance>(handle));
        const Graph* const graph =
            instance != nullptr ? m_graphs.get(retag<Graph>(instance->graph)) : nullptr;
        if (graph == nullptr || layer >= graph->layers.size()) {
            return std::nullopt;
        }
        const Playing& now = instance->layers[layer].back();
        return LayerState{.name = graph->layers[layer].states[now.state].name,
                          .progress = now.phase,
                          .changing = instance->layers[layer].size() > 1};
    }

private:
    struct Found {
        Instance* instance = nullptr;
        const Graph* graph = nullptr;
        std::size_t index = 0;
    };

    Found find(InstanceHandle handle, std::string_view name) {
        Instance* const instance = m_instances.get(retag<Instance>(handle));
        const Graph* const graph =
            instance != nullptr ? m_graphs.get(retag<Graph>(instance->graph)) : nullptr;
        if (graph == nullptr) {
            return {};
        }
        const auto found = graph->names.find(name);
        return found != graph->names.end() ? Found{instance, graph, found->second} : Found{};
    }

    static bool holds(const Condition& condition, const Instance& instance) {
        const float value = instance.values[condition.parameter];
        const bool on = value != 0.0f || instance.waited[condition.parameter] >= 0.0f;
        switch (condition.test) {
        case Condition::Test::On:
            return on;
        case Condition::Test::Off:
            return !on;
        case Condition::Test::Above:
            return value > condition.value;
        case Condition::Test::AtLeast:
            return value >= condition.value;
        case Condition::Test::Below:
            return value < condition.value;
        case Condition::Test::AtMost:
            return value <= condition.value;
        }
        return false;
    }

    // Starts the first change whose conditions hold.
    void change(const Layer& layer, const Instance& instance, std::vector<Playing>& playing) {
        const Playing now = playing.back();
        const auto ready = [&](const Change& change) {
            return now.played >= change.after &&
                   std::ranges::all_of(change.when, [&](const Condition& condition) {
                       return holds(condition, instance);
                   });
        };
        const Change* next = nullptr;
        for (const Change& change : layer.any) {
            if (change.to != now.state && ready(change)) {
                next = &change;
                break;
            }
        }
        if (next == nullptr) {
            const std::vector<Change>& changes = layer.states[now.state].changes;
            const auto found = std::ranges::find_if(changes, ready);
            if (found == changes.end()) {
                return;
            }
            next = &*found;
        }
        // Those that aren't triggers have no wait to end.
        for (const Condition& condition : next->when) {
            m_taken[condition.parameter] = true;
        }
        if (playing.size() >= k_most_playing) {
            playing.erase(playing.begin());
            float total = 0.0f;
            for (const Playing& state : playing) {
                total += state.weight;
            }
            for (Playing& state : playing) {
                state.weight = total > 0.0f ? state.weight / total : 1.0f / k_most_playing;
            }
        }
        playing.push_back(Playing{.state = next->to, .weight = 0.0f, .fade = next->fade});
    }

    // The current state takes over from the others, which keep their shares of what is left.
    static void fade(std::vector<Playing>& playing, float seconds) {
        if (playing.size() < 2) {
            return;
        }
        Playing& now = playing.back();
        const float before = now.weight;
        now.weight = now.fade > 0.0f ? std::min(before + seconds / now.fade, 1.0f) : 1.0f;
        if (now.weight >= 1.0f) {
            playing.erase(playing.begin(), playing.end() - 1);
            return;
        }
        for (auto state = playing.begin(); state != playing.end() - 1; ++state) {
            state->weight *= (1.0f - now.weight) / (1.0f - before);
        }
    }

    void play(const Graph& graph, const Instance& instance, const State& state, Playing& playing,
              float seconds, std::uint32_t layer, bool current, std::vector<Play>& plays) {
        if (state.clips.empty()) {
            // Nothing to play through, so an `after` counts as done.
            playing.played = 1000.0f;
            return;
        }
        const auto value = [&](const std::optional<std::size_t>& parameter) {
            return parameter.has_value() ? instance.values[*parameter] : 0.0f;
        };
        blend_weights(state, Vec2{value(state.across), value(state.along)}, m_weights);

        // One length for all, so that feet blended together land together.
        float duration = 0.0f;
        for (std::size_t i = 0; i < state.clips.size(); ++i) {
            duration += m_weights[i] * graph.durations[state.clips[i]];
        }
        const float rate = state.rate_by.has_value() ? value(state.rate_by) : state.rate;
        const float from = playing.phase;
        float moved = duration > 0.0f ? seconds * rate / duration : 0.0f;
        float now = from + moved;
        if (state.loop) {
            now -= std::floor(now);
        } else {
            if ((from >= 1.0f && moved > 0.0f) || (from <= 0.0f && moved < 0.0f)) {
                moved = 0.0f;
            }
            now = std::clamp(now, 0.0f, 1.0f);
        }
        playing.phase = now;
        playing.played += std::abs(moved);

        const auto heaviest = std::ranges::max_element(m_weights) - m_weights.begin();
        for (std::size_t i = 0; i < state.clips.size(); ++i) {
            if (!(m_weights[i] > 0.0f)) {
                continue;
            }
            const float length = graph.durations[state.clips[i]];
            plays.push_back(Play{
                .clip = state.clips[i],
                .layer = layer,
                .from = from * length,
                .step = moved * length,
                .time = now * length,
                .weight = m_weights[i] * playing.weight,
                .loop = state.loop,
                .leads = current && static_cast<std::ptrdiff_t>(i) == heaviest,
            });
        }
    }

    core::HandlePool<Graph> m_graphs;
    core::HandlePool<Instance> m_instances;
    std::vector<float> m_weights;
    std::vector<bool> m_taken;
};

core::Result<std::unique_ptr<AnimationGraphs>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AnimationGraphs>{std::make_unique<Graphs>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_animation_graph_graph(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AnimationGraphs>{.name = "graph", .create = &create});
}

} // namespace dream::modules
