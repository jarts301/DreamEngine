#include "dream/runtime/player_account.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <utility>

namespace dream::runtime {

using namespace player_account;

core::Result<void> PlayerAccount::initialize(App& app) {
    if (!app.has_module<PlayerAccountService>()) {
        DREAM_LOG_INFO("The project lists no player_account module, so players have no store "
                       "account to link");
        return {};
    }
    core::Result<std::unique_ptr<PlayerAccountService>> service =
        app.create_module<PlayerAccountService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(std::move(service).value());
}

core::Result<void> PlayerAccount::initialize(std::unique_ptr<PlayerAccountService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "A player account needs a service"};
    }
    if (const core::Result<void> started = service->start(); !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void PlayerAccount::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void PlayerAccount::request_proof(Ask ask) {
    if (m_service != nullptr) {
        m_service->request_proof(ask);
        return;
    }
    m_unanswered.push_back(
        Event{.kind = EventKind::Failed, .message = "This game has no store accounts"});
}

} // namespace dream::runtime
