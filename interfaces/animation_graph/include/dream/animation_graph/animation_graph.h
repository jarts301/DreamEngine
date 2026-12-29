#pragma once

#include "dream/core/handle.h"
#include "dream/core/result.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::animation_graph {

// Chooses which of a character's clips play, when, and how much of each (ADR 0161). A graph has
// layers, each in one state at a time: a clip, or several blended by numbers the game sets, such as
// how fast the character walks. It poses nothing: the runtime gives what it chooses to `animation`.

// One of the model's clips.
struct GraphClip {
    std::string_view name;
    // In seconds.
    float duration = 0.0f;
};

struct GraphTag;
struct InstanceTag;
using GraphHandle = core::Handle<GraphTag>;
// One character playing a graph.
using InstanceHandle = core::Handle<InstanceTag>;

struct GraphLayer {
    std::string name;
    // The layer moves these joints and all under them, over the layers before it. Empty in the
    // first layer, which moves every joint.
    std::vector<std::string> joints;
};

// A clip to play this frame.
struct Play {
    // Into the clips the graph was made with, and into its layers.
    std::uint32_t clip = 0;
    std::uint32_t layer = 0;
    // Where it was before this update, and how far it went, in seconds of the clip: past its end
    // for one that wraps.
    float from = 0.0f;
    float step = 0.0f;
    // Where it is now, from 0 to the clip's duration.
    float time = 0.0f;
    // Its part of its layer. A layer's weights add up to 1, or less while it fades in or out over
    // the layers before it.
    float weight = 1.0f;
    bool loop = true;
    // The one clip of each layer whose events count: the heaviest of the state it is in.
    bool leads = false;
};

struct LayerState {
    // Valid as long as the graph.
    std::string_view name;
    // How much of it has played, from 0 to 1, starting over as it loops.
    float progress = 0.0f;
    // Whether the state before still shows.
    bool changing = false;
};

class AnimationGraphs {
public:
    static constexpr std::string_view k_module_interface = "animation_graph";

    virtual ~AnimationGraphs() = default;

    // From a graph file's text, for a model with these clips. Fails on a mistake in it, saying
    // where, and on a clip the model lacks.
    [[nodiscard]] virtual core::Result<GraphHandle>
    create_graph(std::string_view text, std::span<const GraphClip> clips) = 0;
    [[nodiscard]] virtual std::span<const GraphLayer> layers(GraphHandle graph) const = 0;

    [[nodiscard]] virtual core::Result<InstanceHandle> create_instance(GraphHandle graph) = 0;

    // A graph outlives its instances.
    virtual void destroy_graph(GraphHandle graph) = 0;
    virtual void destroy_instance(InstanceHandle instance) = 0;

    // A number, or a flag, which is on unless 0. False if the graph has none with that name.
    virtual bool set(InstanceHandle instance, std::string_view name, float value) = 0;
    // Something that happens once, such as an attack. It is forgotten once it changes a state, or
    // after a moment in which it couldn't.
    virtual bool trigger(InstanceHandle instance, std::string_view name) = 0;

    // Moves on by `seconds`, and replaces `plays` with what plays now, in the layers' order.
    virtual void update(InstanceHandle instance, float seconds, std::vector<Play>& plays) = 0;

    [[nodiscard]] virtual std::optional<LayerState> state(InstanceHandle instance,
                                                          std::uint32_t layer) const = 0;
};

} // namespace dream::animation_graph
