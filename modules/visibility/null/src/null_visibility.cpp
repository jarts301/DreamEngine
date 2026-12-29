// Sees every place, to tell whether a problem comes from leaving some out.

#include "dream/core/module_registry.h"
#include "dream/visibility/visibility.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace visibility;

class NullVisibility final : public Visibility {
public:
    void set_places(std::vector<core::Aabb> /*places*/,
                    std::vector<Opening> /*openings*/) override {}
    void set_open(std::uint32_t /*opening*/, bool /*open*/) override {}

    void find(const View& view, std::span<SeenPlace> seen) override {
        const core::Frustum through = core::frustum_from(view.view_projection);
        for (SeenPlace& place : seen) {
            place = SeenPlace{.seen = true, .through = through};
        }
    }
};

core::Result<std::unique_ptr<Visibility>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Visibility>{std::make_unique<NullVisibility>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_visibility_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Visibility>{.name = "null", .create = &create});
}

} // namespace dream::modules
