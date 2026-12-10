// A store on the device (ADR 0094), which sells the products its configuration lists without
// charging anything, to build and test a game's purchases before it has a store's:
//
//     [billing.local]
//     outcome = "purchased"    # Or "cancelled" or "failed": what every purchase does, to try
//                              # each of the game's paths. Defaults to "purchased".
//
//     [billing.local.products.coins_100]
//     kind = "consumable"      # Or "permanent" or "subscription".
//     title = "100 coins"
//     price = "$0.99"
//
// What the player owns is saved in user:/billing_local.txt: a line with the next purchase's
// number, then a line per purchase, its token and its product. Results arrive at the next poll,
// as a store's would arrive later.

#include "dream/billing/billing.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace billing;

constexpr std::string_view k_file = "billing_local.txt";

enum class Outcome { Purchased, Cancelled, Failed };

class LocalBilling final : public BillingService {
public:
    LocalBilling(std::vector<Product> products, Outcome outcome)
        : m_products(std::move(products)), m_outcome(outcome) {}

    bool available() const override {
        return true;
    }

    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        core::Result<std::string> text = m_files.read(k_file);
        if (!text.has_value()) {
            if (text.error().code == core::ErrorCode::NotFound) {
                return {};
            }
            return text.error();
        }
        // A line that doesn't read, or names a product no longer listed, is left out.
        std::string_view rest = text.value();
        while (!rest.empty()) {
            const std::size_t end = std::min(rest.find('\n'), rest.size());
            const std::string_view line = rest.substr(0, end);
            rest.remove_prefix(std::min(end + 1, rest.size()));
            const std::size_t space = line.find(' ');
            if (space == std::string_view::npos) {
                continue;
            }
            const std::string_view first = line.substr(0, space);
            const std::string_view second = line.substr(space + 1);
            if (first == "next") {
                std::from_chars(second.data(), second.data() + second.size(), m_next);
            } else if (find(second) != nullptr) {
                m_owned.push_back(
                    Purchase{.product_id = std::string(second), .token = std::string(first)});
            }
        }
        return {};
    }

    void request_products(std::span<const std::string> ids) override {
        Event event{.kind = EventKind::Products};
        for (const std::string& id : ids) {
            if (const Product* product = find(id); product != nullptr) {
                event.products.push_back(*product);
            }
        }
        m_events.push_back(std::move(event));
    }

    void purchase(std::string_view id) override {
        if (find(id) == nullptr) {
            fail(id, std::format("There is no product '{}'", id));
            return;
        }
        if (owned(id)) {
            fail(id, std::format("The player already owns '{}'", id));
            return;
        }
        if (m_outcome == Outcome::Cancelled) {
            m_events.push_back(Event{.kind = EventKind::Cancelled, .product_id = std::string(id)});
            return;
        }
        if (m_outcome == Outcome::Failed) {
            fail(id, "The purchase failed, as billing.local.outcome asks");
            return;
        }
        const Purchase bought{.product_id = std::string(id),
                              .token = std::format("local-{}", m_next)};
        m_owned.push_back(bought);
        ++m_next;
        if (const core::Result<void> saved = save(); !saved.has_value()) {
            m_owned.pop_back();
            --m_next;
            fail(id, saved.error().message);
            return;
        }
        m_events.push_back(Event{
            .kind = EventKind::Purchased, .product_id = bought.product_id, .purchase = bought});
    }

    void restore() override {
        m_events.push_back(Event{.kind = EventKind::Restored, .purchases = m_owned});
    }

    void consume(const Purchase& purchase) override {
        const auto found = std::ranges::find_if(
            m_owned, [&](const Purchase& owned) { return owned.token == purchase.token; });
        if (found == m_owned.end()) {
            fail(purchase.product_id, std::format("There is no purchase '{}'", purchase.token));
            return;
        }
        const Product* product = find(found->product_id);
        if (product->kind != ProductKind::Consumable) {
            fail(found->product_id, std::format("'{}' isn't a consumable", found->product_id));
            return;
        }
        const Purchase consumed = *found;
        m_owned.erase(found);
        if (const core::Result<void> saved = save(); !saved.has_value()) {
            m_owned.push_back(consumed);
            fail(consumed.product_id, saved.error().message);
            return;
        }
        m_events.push_back(Event{
            .kind = EventKind::Consumed, .product_id = consumed.product_id, .purchase = consumed});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    [[nodiscard]] const Product* find(std::string_view id) const {
        const auto found = std::ranges::find_if(
            m_products, [&](const Product& product) { return product.id == id; });
        return found != m_products.end() ? &*found : nullptr;
    }

    [[nodiscard]] bool owned(std::string_view id) const {
        return std::ranges::any_of(m_owned,
                                   [&](const Purchase& owned) { return owned.product_id == id; });
    }

    void fail(std::string_view id, std::string message) {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .product_id = std::string(id),
                                 .message = std::move(message)});
    }

    [[nodiscard]] core::Result<void> save() const {
        if (!m_files.write) {
            return core::Error{core::ErrorCode::IoError, "Billing was not started"};
        }
        std::string text = std::format("next {}\n", m_next);
        for (const Purchase& owned : m_owned) {
            text += std::format("{} {}\n", owned.token, owned.product_id);
        }
        return m_files.write(k_file, text);
    }

    std::vector<Product> m_products;
    Outcome m_outcome;
    std::vector<Purchase> m_owned;
    std::uint64_t m_next = 1;
    core::UserFiles m_files;
    std::vector<Event> m_events;
};

core::Result<std::string_view> read_string(const core::Config& config, const std::string& key,
                                           std::string_view fallback) {
    if (!config.contains(key)) {
        return fallback;
    }
    const std::optional<std::string_view> value = config.get_string(key);
    if (!value.has_value()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting '{}' must be text", key)};
    }
    return *value;
}

core::Result<std::unique_ptr<BillingService>> create(const core::Config& config) {
    const core::Result<std::string_view> outcome_name =
        read_string(config, "billing.local.outcome", "purchased");
    if (!outcome_name.has_value()) {
        return outcome_name.error();
    }
    Outcome outcome = Outcome::Purchased;
    if (outcome_name.value() == "cancelled") {
        outcome = Outcome::Cancelled;
    } else if (outcome_name.value() == "failed") {
        outcome = Outcome::Failed;
    } else if (outcome_name.value() != "purchased") {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'billing.local.outcome' must be \"purchased\", \"cancelled\" "
                           "or \"failed\""};
    }

    std::vector<Product> products;
    for (const std::string_view id : config.tables_in("billing.local.products")) {
        if (id.find_first_of(" \t\r\n") != std::string_view::npos) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Product '{}' needs a name without spaces", id)};
        }
        const std::string table = std::format("billing.local.products.{}", id);
        const core::Result<std::string_view> kind = read_string(config, table + ".kind", "");
        const core::Result<std::string_view> title = read_string(config, table + ".title", id);
        const core::Result<std::string_view> price = read_string(config, table + ".price", "");
        for (const core::Result<std::string_view>* value : {&kind, &title, &price}) {
            if (!value->has_value()) {
                return value->error();
            }
        }
        Product product{.id = std::string(id),
                        .title = std::string(title.value()),
                        .price = std::string(price.value())};
        if (kind.value() == "consumable") {
            product.kind = ProductKind::Consumable;
        } else if (kind.value() == "permanent") {
            product.kind = ProductKind::Permanent;
        } else if (kind.value() == "subscription") {
            product.kind = ProductKind::Subscription;
        } else {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}.kind' must be \"consumable\", "
                                           "\"permanent\" or \"subscription\"",
                                           table)};
        }
        products.push_back(std::move(product));
    }
    return std::unique_ptr<BillingService>{
        std::make_unique<LocalBilling>(std::move(products), outcome)};
}

} // namespace

[[nodiscard]] core::Result<void> register_billing_local(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<BillingService>{.name = "local", .create = &create});
}

} // namespace dream::modules
