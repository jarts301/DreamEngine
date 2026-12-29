// Offers nothing to use, such as for a check or a cutscene viewer.

#include "dream/core/module_registry.h"
#include "dream/interaction/interaction.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace interaction;

class NullInteraction final : public Interaction {
public:
    [[nodiscard]] std::optional<std::size_t>
    choose(const Player& /*player*/, std::span<const Candidate> /*candidates*/,
           std::optional<std::uint64_t> /*current*/) const override {
        return std::nullopt;
    }
};

core::Result<std::unique_ptr<Interaction>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Interaction>{std::make_unique<NullInteraction>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_interaction_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Interaction>{.name = "null", .create = &create});
}

} // namespace dream::modules
