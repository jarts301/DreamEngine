#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/ragdoll/ragdoll.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace ragdoll;

// Has no bodies, and leaves the pose as its clips made it. It is at rest at once, so that a game
// that waits for that goes on.
class NullRagdoll final : public Ragdoll {
public:
    void stepped(float /*seconds*/) override {}
    void pose(float /*alpha*/, std::span<core::Mat4> /*joints*/) const override {}
    void push(core::Vec3 /*point*/, core::Vec3 /*impulse*/) override {}
    [[nodiscard]] bool resting() const override {
        return true;
    }
    [[nodiscard]] std::span<const physics3d::BodyHandle> bodies() const override {
        return {};
    }
};

class NullRagdolls final : public Ragdolls {
public:
    core::Result<std::unique_ptr<Ragdoll>> create(physics3d::PhysicsWorld& /*world*/,
                                                  const RagdollDesc& /*desc*/,
                                                  const Start& /*start*/) override {
        return std::unique_ptr<Ragdoll>{std::make_unique<NullRagdoll>()};
    }
};

core::Result<std::unique_ptr<Ragdolls>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Ragdolls>{std::make_unique<NullRagdolls>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_ragdoll_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Ragdolls>{.name = "null", .create = &create});
}

} // namespace dream::modules
