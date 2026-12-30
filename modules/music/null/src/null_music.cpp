// Plays nothing, and takes any score.

#include "dream/core/module_registry.h"
#include "dream/music/music.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace music;

class NullMusic final : public Music {
public:
    [[nodiscard]] core::Result<ScoreHandle> create_score(std::string_view /*text*/) override {
        return ScoreHandle{.index = m_next++, .generation = 1};
    }
    [[nodiscard]] std::span<const Layer> layers(ScoreHandle /*score*/) const override {
        return {};
    }
    void destroy_score(ScoreHandle /*score*/) override {}
    [[nodiscard]] bool play(ScoreHandle /*score*/, std::string_view /*piece*/) override {
        return true;
    }
    void stop(float /*fade_seconds*/) override {}
    bool set(std::string_view /*value*/, float /*to*/) override {
        return true;
    }
    void update(double /*now*/, Player& /*player*/) override {}
    [[nodiscard]] std::string describe() const override {
        return {};
    }

private:
    std::uint32_t m_next = 0;
};

core::Result<std::unique_ptr<Music>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Music>{std::make_unique<NullMusic>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_music_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Music>{.name = "null", .create = &create});
}

} // namespace dream::modules
