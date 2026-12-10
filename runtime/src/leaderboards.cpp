#include "dream/runtime/leaderboards.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <string>
#include <utility>

namespace dream::runtime {

core::Result<void> Leaderboards::initialize(App& app) {
    if (!app.has_module<leaderboards::LeaderboardService>()) {
        DREAM_LOG_INFO("The project lists no leaderboards module, so there are no leaderboards");
        return {};
    }
    core::Result<std::unique_ptr<leaderboards::LeaderboardService>> service =
        app.create_module<leaderboards::LeaderboardService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void>
Leaderboards::initialize(App& app, std::unique_ptr<leaderboards::LeaderboardService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Leaderboards need a service"};
    }
    if (const core::Result<void> started = service->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void Leaderboards::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void Leaderboards::submit(std::string_view board, std::int64_t score) {
    if (m_service != nullptr) {
        m_service->submit(board, score);
    }
}

void Leaderboards::request_scores(std::string_view board, leaderboards::Range range,
                                  std::size_t count) {
    if (m_service != nullptr) {
        m_service->request_scores(board, range, count);
    } else {
        m_unanswered.push_back(leaderboards::Event{.kind = leaderboards::EventKind::Scores,
                                                   .board = std::string(board)});
    }
}

} // namespace dream::runtime
