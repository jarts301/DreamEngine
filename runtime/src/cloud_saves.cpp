#include "dream/runtime/cloud_saves.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <string>
#include <utility>

namespace dream::runtime {

core::Result<void> CloudSaves::initialize(App& app) {
    if (!app.has_module<cloud_saves::CloudSaveService>()) {
        DREAM_LOG_INFO("The project lists no cloud saves module, so there is no cloud to save to");
        return {};
    }
    core::Result<std::unique_ptr<cloud_saves::CloudSaveService>> service =
        app.create_module<cloud_saves::CloudSaveService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void> CloudSaves::initialize(App& app,
                                          std::unique_ptr<cloud_saves::CloudSaveService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Cloud saves need a service"};
    }
    if (const core::Result<void> started = service->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void CloudSaves::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void CloudSaves::answer(cloud_saves::EventKind kind, std::string_view slot) {
    cloud_saves::Event event{.kind = kind, .slot = std::string(slot)};
    if (kind == cloud_saves::EventKind::Failed) {
        event.message = "There is no cloud to save to";
    }
    m_unanswered.push_back(std::move(event));
}

void CloudSaves::request_list() {
    if (m_service != nullptr) {
        m_service->request_list();
    } else {
        answer(cloud_saves::EventKind::Listed, "");
    }
}

void CloudSaves::load(std::string_view slot) {
    if (m_service != nullptr) {
        m_service->load(slot);
    } else {
        answer(cloud_saves::EventKind::Missing, slot);
    }
}

void CloudSaves::save(std::string_view slot, std::string_view data, std::string_view description) {
    if (m_service != nullptr) {
        m_service->save(slot, data, description);
    } else {
        answer(cloud_saves::EventKind::Failed, slot);
    }
}

void CloudSaves::resolve(std::string_view slot, cloud_saves::Keep keep) {
    if (m_service != nullptr) {
        m_service->resolve(slot, keep);
    } else {
        answer(cloud_saves::EventKind::Failed, slot);
    }
}

void CloudSaves::remove(std::string_view slot) {
    if (m_service != nullptr) {
        m_service->remove(slot);
    } else {
        answer(cloud_saves::EventKind::Removed, slot);
    }
}

} // namespace dream::runtime
