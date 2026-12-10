#include "dream/runtime/presence.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <utility>

namespace dream::runtime {

core::Result<void> Presence::initialize(App& app) {
    if (!app.has_module<presence::PresenceService>()) {
        DREAM_LOG_INFO("The project lists no presence module, so friends see nothing");
        return {};
    }
    core::Result<std::unique_ptr<presence::PresenceService>> service =
        app.create_module<presence::PresenceService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void> Presence::initialize(App& app,
                                        std::unique_ptr<presence::PresenceService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Presence needs a service"};
    }
    if (const core::Result<void> started = service->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void Presence::update() {
    m_events.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void Presence::set_status(const presence::Status& status) {
    if (m_service != nullptr) {
        m_service->set_status(status);
    }
}

void Presence::clear() {
    if (m_service != nullptr) {
        m_service->clear();
    }
}

} // namespace dream::runtime
