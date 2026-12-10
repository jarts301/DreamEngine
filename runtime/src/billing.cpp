#include "dream/runtime/billing.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"

#include <utility>

namespace dream::runtime {

namespace {

constexpr std::string_view k_no_store = "The project lists no billing module, so there is no store";

} // namespace

core::Result<void> Billing::initialize(App& app) {
    if (!app.has_module<billing::BillingService>()) {
        DREAM_LOG_INFO("{}", k_no_store);
        return {};
    }
    core::Result<std::unique_ptr<billing::BillingService>> service =
        app.create_module<billing::BillingService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void> Billing::initialize(App& app, std::unique_ptr<billing::BillingService> service) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Billing needs a service"};
    }
    if (const core::Result<void> started = service->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void Billing::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
}

void Billing::request_products(std::span<const std::string> ids) {
    if (m_service != nullptr) {
        m_service->request_products(ids);
    } else {
        m_unanswered.push_back(billing::Event{.kind = billing::EventKind::Products});
    }
}

void Billing::purchase(std::string_view id) {
    if (m_service != nullptr) {
        m_service->purchase(id);
    } else {
        m_unanswered.push_back(billing::Event{.kind = billing::EventKind::Failed,
                                              .product_id = std::string(id),
                                              .message = std::string(k_no_store)});
    }
}

void Billing::restore() {
    if (m_service != nullptr) {
        m_service->restore();
    } else {
        m_unanswered.push_back(billing::Event{.kind = billing::EventKind::Restored});
    }
}

void Billing::consume(const billing::Purchase& purchase) {
    if (m_service != nullptr) {
        m_service->consume(purchase);
    } else {
        m_unanswered.push_back(billing::Event{.kind = billing::EventKind::Failed,
                                              .product_id = purchase.product_id,
                                              .message = std::string(k_no_store)});
    }
}

} // namespace dream::runtime
