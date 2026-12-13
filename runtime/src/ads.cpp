#include "dream/runtime/ads.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/consent.h"

#include <string>
#include <utility>

namespace dream::runtime {

core::Result<void> Ads::initialize(App& app) {
    if (!app.has_module<ads::AdService>()) {
        DREAM_LOG_INFO("The project lists no ads module, so there are no ads");
        return {};
    }
    core::Result<std::unique_ptr<ads::AdService>> service = app.create_module<ads::AdService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void> Ads::initialize(App& app, std::unique_ptr<ads::AdService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Ads need a service"};
    }
    if (const core::Result<void> started = service->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void Ads::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void Ads::fail(std::string_view placement) {
    m_unanswered.push_back(ads::Event{.kind = ads::EventKind::Failed,
                                      .placement = std::string(placement),
                                      .message = "There are no ads"});
}

void Ads::use_consent(App& app, const Consent& consent) {
    set_personalized(consent.allowed(consent::Purpose::PersonalizedAds));
    m_consent_changed =
        app.events().subscribe<ConsentChanged>([this](const ConsentChanged& change) {
            if (change.purpose == consent::Purpose::PersonalizedAds) {
                set_personalized(change.allowed);
            }
        });
}

void Ads::set_personalized(bool personalized) {
    if (m_service != nullptr) {
        m_service->set_personalized(personalized);
    }
}

void Ads::load(std::string_view placement) {
    if (m_service != nullptr) {
        m_service->load(placement);
    } else {
        fail(placement);
    }
}

void Ads::show(std::string_view placement) {
    if (m_service != nullptr) {
        m_service->show(placement);
    } else {
        fail(placement);
    }
}

void Ads::hide(std::string_view placement) {
    if (m_service != nullptr) {
        m_service->hide(placement);
    }
}

} // namespace dream::runtime
