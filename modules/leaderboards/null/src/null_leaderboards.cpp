// No leaderboards (ADR 0095): boards are empty, and submitting does nothing, for platforms whose
// store has none.

#include "dream/core/module_registry.h"
#include "dream/leaderboards/leaderboards.h"

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
namespace {

using namespace leaderboards;

class NullLeaderboards final : public LeaderboardService {
public:
    bool available() const override {
        return false;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void submit(std::string_view /*board*/, std::int64_t /*score*/) override {}

    void request_scores(std::string_view board, Range /*range*/, std::size_t /*count*/) override {
        m_events.push_back(Event{.kind = EventKind::Scores, .board = std::string(board)});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<LeaderboardService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<LeaderboardService>{std::make_unique<NullLeaderboards>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_leaderboards_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<LeaderboardService>{.name = "null", .create = &create});
}

} // namespace dream::modules
