// Plays nothing, and takes any file: every cinematic is over as it begins.

#include "dream/cinematics/cinematics.h"
#include "dream/core/module_registry.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace cinematics;

class NullCinematics final : public Cinematics {
public:
    [[nodiscard]] core::Result<CinematicHandle>
    create_cinematic(std::string_view /*text*/) override {
        return CinematicHandle{.index = m_next++, .generation = 1};
    }
    void destroy_cinematic(CinematicHandle /*cinematic*/) override {}
    [[nodiscard]] std::span<const std::string>
    sounds(CinematicHandle /*cinematic*/) const override {
        return {};
    }
    [[nodiscard]] float length(CinematicHandle /*cinematic*/) const override {
        return 0.0f;
    }
    void play(CinematicHandle /*cinematic*/) override {}
    void stop() override {}
    void update(float /*seconds*/, Stage& /*stage*/) override {}
    void skip(Stage& /*stage*/) override {}
    [[nodiscard]] bool is_playing() const override {
        return false;
    }
    [[nodiscard]] float time() const override {
        return 0.0f;
    }

private:
    std::uint32_t m_next = 0;
};

core::Result<std::unique_ptr<Cinematics>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Cinematics>{std::make_unique<NullCinematics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_cinematics_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Cinematics>{.name = "null", .create = &create});
}

} // namespace dream::modules
