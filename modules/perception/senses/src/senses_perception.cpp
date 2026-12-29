// Eyes that see a cone, less well far away and to the sides, and ears that hear noises less well
// through walls (ADR 0178). Being seen adds up to being noticed, and being out of sight takes it
// away again.

#include "dream/core/module_registry.h"
#include "dream/perception/perception.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace dream::modules {
namespace {

using namespace perception;
using core::Vec3;

struct Settings {
    // How much of a noise's reach is left with a wall in between.
    float walls = 0.5f;
    // How much a noise adds, at its source. One at the end of its reach adds nothing.
    float noise = 0.6f;
};

// At the end of its sight or at its edge, a watcher takes this many times as long.
constexpr float k_far = 5.0f;
constexpr float k_aside = 2.5f;

class SensesPerception final : public Perception {
public:
    explicit SensesPerception(Settings settings) : m_settings(settings) {}

    void update(float seconds, std::span<const Watcher> watchers, std::span<const Subject> subjects,
                std::span<const Noise> noises, Sight& sight) override {
        std::erase_if(m_known, [&](const auto& entry) {
            return std::ranges::find(watchers, entry.first, &Watcher::id) == watchers.end();
        });
        for (const Watcher& watcher : watchers) {
            std::vector<Awareness>& known = m_known[watcher.id];
            std::erase_if(known, [&](const Awareness& one) {
                return one.subject != 0 &&
                       std::ranges::find(subjects, one.subject, &Subject::id) == subjects.end();
            });
            for (Awareness& one : known) {
                one.sees = false;
                one.hears = false;
                one.seconds += seconds;
            }
            for (const Subject& subject : subjects) {
                if ((subject.groups & watcher.groups) != 0 && subject.id != watcher.id) {
                    look(watcher, subject, seconds, sight, known);
                }
            }
            for (const Noise& noise : noises) {
                if ((noise.groups & watcher.groups) != 0 && noise.subject != watcher.id) {
                    listen(watcher, noise, sight, known);
                }
            }
            const float fall = seconds / std::max(watcher.senses.forget_seconds, 1e-3f);
            for (Awareness& one : known) {
                if (one.level >= 1.0f) {
                    one.noticed = true;
                }
                if (!one.sees && !one.hears) {
                    one.level = std::max(one.level - fall, 0.0f);
                }
            }
            std::erase_if(known, [](const Awareness& one) {
                return one.level <= 0.0f && !one.sees && !one.hears;
            });
            std::ranges::stable_sort(known, [](const Awareness& a, const Awareness& b) {
                return a.noticed != b.noticed ? a.noticed : a.level > b.level;
            });
        }
    }

    [[nodiscard]] std::span<const Awareness> known(std::uint64_t watcher) const override {
        const auto found = m_known.find(watcher);
        return found == m_known.end() ? std::span<const Awareness>{} : found->second;
    }

    void tell(std::uint64_t watcher, std::uint64_t subject, Vec3 position) override {
        Awareness& one = of(m_known[watcher], subject);
        one.level = 1.0f;
        one.noticed = true;
        one.position = position;
        one.seconds = 0.0f;
    }

    void forget(std::uint64_t watcher) override {
        m_known.erase(watcher);
    }

private:
    [[nodiscard]] static Awareness& of(std::vector<Awareness>& known, std::uint64_t subject) {
        const auto found = std::ranges::find(known, subject, &Awareness::subject);
        if (found != known.end()) {
            return *found;
        }
        known.push_back({.subject = subject});
        return known.back();
    }

    void look(const Watcher& watcher, const Subject& subject, float seconds, Sight& sight,
              std::vector<Awareness>& known) const {
        const Senses& senses = watcher.senses;
        if (subject.points.empty() || !(subject.visible > 0.0f)) {
            return;
        }
        const float half = senses.angle * 0.5f * std::numbers::pi_v<float> / 180.0f;
        // How fast it notices all of them, where 1 is right in front of it.
        float quickness = 0.0f;
        bool touches = false;
        Vec3 seen;
        for (const Vec3 point : subject.points) {
            const Vec3 way = point - watcher.eyes;
            const float distance = core::length(way);
            const bool close = distance <= senses.close;
            if (!close && !(distance <= senses.sight)) {
                continue;
            }
            const float turned =
                distance > 1e-4f
                    ? std::acos(std::clamp(core::dot(way / distance, watcher.forward), -1.0f, 1.0f))
                    : 0.0f;
            if ((!close && turned > half) ||
                !sight.clear(watcher.id, watcher.eyes, point, subject.id)) {
                continue;
            }
            const float away = std::clamp(distance / std::max(senses.sight, 1e-3f), 0.0f, 1.0f);
            const float aside = std::clamp(turned / std::max(half, 1e-3f), 0.0f, 1.0f);
            const float slower =
                close ? 1.0f : (1.0f + (k_far - 1.0f) * away) * (1.0f + (k_aside - 1.0f) * aside);
            if (quickness == 0.0f) {
                seen = point;
            }
            quickness += 1.0f / slower;
            touches = touches || close;
        }
        if (!(quickness > 0.0f)) {
            return;
        }
        quickness *= subject.visible / static_cast<float>(subject.points.size());
        Awareness& one = of(known, subject.id);
        one.sees = true;
        one.position = seen;
        one.seconds = 0.0f;
        // Whoever it has noticed, it doesn't lose while it sees them.
        one.level = one.noticed || touches || !(senses.notice_seconds > 0.0f)
                        ? 1.0f
                        : std::min(one.level + seconds * quickness / senses.notice_seconds, 1.0f);
    }

    void listen(const Watcher& watcher, const Noise& noise, Sight& sight,
                std::vector<Awareness>& known) const {
        const float distance = core::length(noise.position - watcher.eyes);
        float reach = noise.reach * watcher.senses.hearing;
        if (!(distance < reach)) {
            return;
        }
        if (!sight.clear(watcher.id, watcher.eyes, noise.position, noise.subject)) {
            reach *= m_settings.walls;
            if (!(distance < reach)) {
                return;
            }
        }
        Awareness& one = of(known, noise.subject);
        one.hears = true;
        one.level = std::min(one.level + m_settings.noise * (1.0f - distance / reach), 1.0f);
        // What it sees is surer.
        if (!one.sees) {
            one.position = noise.position;
            one.seconds = 0.0f;
        }
    }

    Settings m_settings;
    std::map<std::uint64_t, std::vector<Awareness>> m_known;
};

core::Result<std::unique_ptr<Perception>> create(const core::Config& config) {
    Settings settings;
    struct Setting {
        std::string_view key;
        float* into;
    };
    for (const Setting& setting :
         {Setting{"walls", &settings.walls}, Setting{"noise", &settings.noise}}) {
        const std::string name = std::format("perception.senses.{}", setting.key);
        if (!config.contains(name)) {
            continue;
        }
        const auto value = config.get_float(name);
        if (!value.has_value() || !(*value >= 0.0) || !(*value <= 1.0)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be a number from 0 to 1", name)};
        }
        *setting.into = static_cast<float>(*value);
    }
    return std::unique_ptr<Perception>{std::make_unique<SensesPerception>(settings)};
}

} // namespace

[[nodiscard]] core::Result<void> register_perception_senses(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Perception>{.name = "senses", .create = &create});
}

} // namespace dream::modules
