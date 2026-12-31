// A clusterer that makes no clusters, so models are drawn whole.

#include "dream/core/module_registry.h"
#include "dream/mesh_clusterer/mesh_clusterer.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace mesh_clusterer;

class NullClusterer final : public MeshClusterer {
public:
    core::Result<Clusters> cluster(const Request& /*request*/) override {
        return Clusters{};
    }
};

core::Result<std::unique_ptr<MeshClusterer>> create(const core::Config& /*config*/) {
    return std::unique_ptr<MeshClusterer>{std::make_unique<NullClusterer>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_mesh_clusterer_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<MeshClusterer>{.name = "null", .create = &create});
}

} // namespace dream::modules
