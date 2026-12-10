#pragma once

#include "dream/billing/billing.h"
#include "dream/core/result.h"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// The project's billing module, for a game's in-app purchases (ADR 0094). Initialize it once, call
// update once a frame, then read what arrived from events():
//
//     [modules.android]
//     billing = ["local"]             # Or a store's, from the game's own modules (ADR 0093).
//
//     m_billing.purchase("coins_100");
//     ...
//     m_billing.update();
//     for (const billing::Event& event : m_billing.events()) {
//         if (event.kind == billing::EventKind::Purchased) {
//             grant(event.purchase.product_id);
//             m_billing.consume(event.purchase);   // For a consumable.
//         }
//     }
//
// A project that lists no billing module has no store: every purchase fails.
class Billing {
public:
    Billing() = default;

    Billing(const Billing&) = delete;
    Billing& operator=(const Billing&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<billing::BillingService> service);

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const billing::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a store behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See billing::BillingService.
    void request_products(std::span<const std::string> ids);
    void purchase(std::string_view id);
    void restore();
    void consume(const billing::Purchase& purchase);

    // Null without a module, or before initialize.
    [[nodiscard]] billing::BillingService* service() noexcept {
        return m_service.get();
    }

private:
    std::unique_ptr<billing::BillingService> m_service;
    std::vector<billing::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<billing::Event> m_unanswered;
};

} // namespace dream::runtime
