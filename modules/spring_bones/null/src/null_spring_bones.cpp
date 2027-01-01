#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/spring_bones/spring_bones.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace spring_bones;

// Leaves the joints as the clips have them.
class NullSprings final : public Springs {
public:
    void move(const Step& /*step*/, std::span<core::Mat4> /*joints*/) override {}
    void settle() override {}
};

class NullSpringBones final : public SpringBones {
public:
    core::Result<std::unique_ptr<Springs>> create(const SpringsDesc& /*desc*/) override {
        return std::unique_ptr<Springs>{std::make_unique<NullSprings>()};
    }
};

core::Result<std::unique_ptr<SpringBones>> create(const core::Config& /*config*/) {
    return std::unique_ptr<SpringBones>{std::make_unique<NullSpringBones>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_spring_bones_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<SpringBones>{.name = "null", .create = &create});
}

} // namespace dream::modules
