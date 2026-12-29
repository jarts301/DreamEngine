// Takes any graph and plays nothing, so models stay at rest.

#include "dream/animation_graph/animation_graph.h"
#include "dream/core/module_registry.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace animation_graph;

class NullAnimationGraphs final : public AnimationGraphs {
public:
    core::Result<GraphHandle> create_graph(std::string_view /*text*/,
                                           std::span<const GraphClip> /*clips*/) override {
        return GraphHandle{.index = 0, .generation = 1};
    }
    std::span<const GraphLayer> layers(GraphHandle /*graph*/) const override {
        return {};
    }
    core::Result<InstanceHandle> create_instance(GraphHandle /*graph*/) override {
        return InstanceHandle{.index = 0, .generation = 1};
    }
    void destroy_graph(GraphHandle /*graph*/) override {}
    void destroy_instance(InstanceHandle /*instance*/) override {}

    // True, as it can't tell a wrong name from a right one.
    bool set(InstanceHandle /*instance*/, std::string_view /*name*/, float /*value*/) override {
        return true;
    }
    bool trigger(InstanceHandle /*instance*/, std::string_view /*name*/) override {
        return true;
    }

    void update(InstanceHandle /*instance*/, float /*seconds*/, std::vector<Play>& plays) override {
        plays.clear();
    }
    std::optional<LayerState> state(InstanceHandle /*instance*/,
                                    std::uint32_t /*layer*/) const override {
        return std::nullopt;
    }
};

core::Result<std::unique_ptr<AnimationGraphs>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AnimationGraphs>{std::make_unique<NullAnimationGraphs>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_animation_graph_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<AnimationGraphs>{.name = "null", .create = &create});
}

} // namespace dream::modules
