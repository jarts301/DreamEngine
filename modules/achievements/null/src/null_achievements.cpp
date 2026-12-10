// No achievements service (ADR 0094): the list is empty, and unlocking and progress do nothing, for
// platforms whose store has no achievements.

#include "dream/achievements/achievements.h"
#include "dream/core/module_registry.h"

#include <memory>
#include <vector>

namespace dream::modules {
namespace {

using namespace achievements;

class NullAchievements final : public AchievementService {
public:
    bool available() const override {
        return false;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void request_list() override {
        m_events.push_back(Event{.kind = EventKind::Listed});
    }

    void unlock(std::string_view /*id*/) override {}

    void set_progress(std::string_view /*id*/, double /*progress*/) override {}

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<AchievementService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AchievementService>{std::make_unique<NullAchievements>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_achievements_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AchievementService>{.name = "null", .create = &create});
}

} // namespace dream::modules
