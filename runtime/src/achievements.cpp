#include "dream/runtime/achievements.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <utility>

namespace dream::runtime {

core::Result<void> Achievements::initialize(App& app) {
    if (!app.has_module<achievements::AchievementService>()) {
        DREAM_LOG_INFO("The project lists no achievements module, so there are no achievements");
        return {};
    }
    core::Result<std::unique_ptr<achievements::AchievementService>> service =
        app.create_module<achievements::AchievementService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void>
Achievements::initialize(App& app, std::unique_ptr<achievements::AchievementService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Achievements need a service"};
    }
    if (const core::Result<void> started = service->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void Achievements::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void Achievements::request_list() {
    if (m_service != nullptr) {
        m_service->request_list();
    } else {
        m_unanswered.push_back(achievements::Event{.kind = achievements::EventKind::Listed});
    }
}

void Achievements::unlock(std::string_view id) {
    if (m_service != nullptr) {
        m_service->unlock(id);
    }
}

void Achievements::set_progress(std::string_view id, double progress) {
    if (m_service != nullptr) {
        m_service->set_progress(id, progress);
    }
}

} // namespace dream::runtime
