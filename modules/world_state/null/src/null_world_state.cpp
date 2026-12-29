// Remembers nothing: every place is as new each time the player comes back.

#include "dream/core/module_registry.h"
#include "dream/world_state/world_state.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace world_state;

class NullWorldState final : public WorldState {
public:
    void set(std::string_view /*key*/, Value /*value*/) override {}
    [[nodiscard]] std::optional<Value> get(std::string_view /*key*/) const override {
        return std::nullopt;
    }
    void erase(std::string_view /*key*/) override {}
    void clear() override {}
    [[nodiscard]] std::string write() const override {
        return {};
    }
    [[nodiscard]] core::Result<void> read(std::string_view /*text*/) override {
        return {};
    }
};

core::Result<std::unique_ptr<WorldState>> create(const core::Config& /*config*/) {
    return std::unique_ptr<WorldState>{std::make_unique<NullWorldState>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_world_state_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<WorldState>{.name = "null", .create = &create});
}

} // namespace dream::modules
