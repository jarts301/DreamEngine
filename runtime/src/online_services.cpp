#include "dream/runtime/online_services.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/virtual_file_system.h"

#include <string>
#include <utility>

namespace dream::runtime {

using namespace online_services;

core::Result<void> OnlineServices::initialize(App& app, std::string_view device_file) {
    if (!app.has_module<OnlineService>()) {
        DREAM_LOG_INFO("The project lists no online_services module, so it plays offline only");
        return {};
    }
    core::Result<std::unique_ptr<OnlineService>> service = app.create_module<OnlineService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value(), device_file);
}

core::Result<void> OnlineServices::initialize(App& app, std::unique_ptr<OnlineService> service,
                                              std::string_view device_file) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Online services need a service"};
    }
    platform::Platform& platform = app.platform();
    Context context;
    context.files = app.files().user_files();
    context.send = [&platform](const platform::HttpRequest& request) {
        return platform.post_http(request);
    };
    context.device_file = std::string(device_file);
    if (const core::Result<void> started = service->start(context); !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void OnlineServices::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void OnlineServices::unanswered() {
    m_unanswered.push_back(
        Event{.kind = EventKind::Failed, .message = "This game has no online services"});
}

void OnlineServices::sign_in() {
    if (m_service != nullptr) {
        m_service->sign_in();
    } else {
        unanswered();
    }
}

void OnlineServices::find_match(std::string_view mode) {
    if (m_service != nullptr) {
        m_service->find_match(mode);
    } else {
        unanswered();
    }
}

void OnlineServices::cancel_match() {
    if (m_service != nullptr) {
        m_service->cancel_match();
    }
}

void OnlineServices::offer_server(const Server& server) {
    if (m_service != nullptr) {
        m_service->offer_server(server);
    } else {
        unanswered();
    }
}

void OnlineServices::set_server_players(std::uint32_t players) {
    if (m_service != nullptr) {
        m_service->set_server_players(players);
    }
}

} // namespace dream::runtime
