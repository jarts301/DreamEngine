// Chooses what is near and in front of the player: of two as near, the one they look at, and of two
// they look at, the nearer. The one chosen before keeps a small advantage, so the choice doesn't
// flicker between two.

#include "dream/core/module_registry.h"
#include "dream/interaction/interaction.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <numbers>

namespace dream::modules {
namespace {

using namespace interaction;
using core::Vec3;

struct Settings {
    // How far to either side of where the player looks, in degrees.
    float angle = 70.0f;
    // The advantage of the one chosen before, where 1 is as much as the whole reach.
    float keep = 0.15f;
};

// Right above or below the player, in meters, where it is on no side.
constexpr float k_underfoot = 0.35f;

float degrees_between(Vec3 a, Vec3 b) {
    const float lengths = core::length(a) * core::length(b);
    if (!(lengths > 1e-6f)) {
        return 0.0f;
    }
    return std::acos(std::clamp(core::dot(a, b) / lengths, -1.0f, 1.0f)) * 180.0f /
           std::numbers::pi_v<float>;
}

class NearestInteraction final : public Interaction {
public:
    explicit NearestInteraction(Settings settings) : m_settings(settings) {}

    [[nodiscard]] std::optional<std::size_t>
    choose(const Player& player, std::span<const Candidate> candidates,
           std::optional<std::uint64_t> current) const override {
        std::optional<std::size_t> best;
        float lowest = 0.0f;
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const Candidate& candidate = candidates[index];
            const Vec3 way = candidate.position - player.position;
            const float distance = core::length(way);
            if (!(distance <= candidate.reach)) {
                continue;
            }
            // Sideways only, as a key on the floor is far below where the player looks.
            const Vec3 flat{way.x, 0.0f, way.z};
            const Vec3 ahead{player.forward.x, 0.0f, player.forward.z};
            if (core::length(flat) > k_underfoot &&
                degrees_between(flat, ahead) > m_settings.angle) {
                continue;
            }
            float score = distance / std::max(candidate.reach, 1e-3f) +
                          degrees_between(way, player.forward) / 90.0f;
            if (current == candidate.id) {
                score -= m_settings.keep;
            }
            const bool first = !best.has_value();
            if (first || candidate.priority > candidates[*best].priority ||
                (candidate.priority == candidates[*best].priority && score < lowest)) {
                best = index;
                lowest = score;
            }
        }
        return best;
    }

private:
    Settings m_settings;
};

core::Result<std::unique_ptr<Interaction>> create(const core::Config& config) {
    Settings settings;
    struct Setting {
        std::string_view key;
        float* into;
        double most;
    };
    for (const Setting& setting :
         {Setting{"angle", &settings.angle, 180.0}, Setting{"keep", &settings.keep, 1.0}}) {
        const std::string name = std::format("interaction.nearest.{}", setting.key);
        if (!config.contains(name)) {
            continue;
        }
        const auto value = config.get_float(name);
        if (!value.has_value() || !(*value >= 0.0) || !(*value <= setting.most)) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting '{}' must be a number from 0 to {}", name, setting.most)};
        }
        *setting.into = static_cast<float>(*value);
    }
    return std::unique_ptr<Interaction>{std::make_unique<NearestInteraction>(settings)};
}

} // namespace

[[nodiscard]] core::Result<void> register_interaction_nearest(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Interaction>{.name = "nearest", .create = &create});
}

} // namespace dream::modules
