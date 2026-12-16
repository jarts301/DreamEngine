// No cheat detection (ADR 0121): reports lead nowhere, so the runtime only logs them.

#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/module_registry.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace anti_cheat;

class NullAntiCheat final : public AntiCheatBackend {
public:
    bool available() const override {
        return false;
    }
    void report(const Report& /*report*/, double /*now_seconds*/) override {}
    void poll(double /*now_seconds*/, std::vector<Verdict>& /*verdicts*/) override {}
    void forget(PlayerId /*player*/) override {}
    std::optional<double> score(PlayerId /*player*/) const override {
        return std::nullopt;
    }
    Stats stats() const override {
        return {};
    }
};

core::Result<std::unique_ptr<AntiCheatBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AntiCheatBackend>{std::make_unique<NullAntiCheat>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_anti_cheat_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<AntiCheatBackend>{.name = "null", .create = &create});
}

} // namespace dream::modules
