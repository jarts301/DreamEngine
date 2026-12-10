// No store (ADR 0094): nothing is sold, every purchase fails, and the player owns nothing, for
// platforms or builds without in-app purchases.

#include "dream/billing/billing.h"
#include "dream/core/module_registry.h"

#include <memory>
#include <vector>

namespace dream::modules {
namespace {

using namespace billing;

class NullBilling final : public BillingService {
public:
    bool available() const override {
        return false;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void request_products(std::span<const std::string> /*ids*/) override {
        m_events.push_back(Event{.kind = EventKind::Products});
    }

    void purchase(std::string_view id) override {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .product_id = std::string(id),
                                 .message = "There is no store to buy from"});
    }

    void restore() override {
        m_events.push_back(Event{.kind = EventKind::Restored});
    }

    void consume(const Purchase& purchase) override {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .product_id = purchase.product_id,
                                 .message = "There is no store to buy from"});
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

core::Result<std::unique_ptr<BillingService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<BillingService>{std::make_unique<NullBilling>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_billing_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<BillingService>{.name = "null", .create = &create});
}

} // namespace dream::modules
