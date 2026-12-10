#include "dream/billing/billing.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_billing_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::billing;

namespace {

// A user folder in memory, shared by the services a test starts, as runs of a game share one.
struct Folder {
    std::map<std::string, std::string, std::less<>> files;
    bool fail_writes = false;

    core::UserFiles user_files() {
        return core::UserFiles{
            .read = [this](std::string_view path) -> core::Result<std::string> {
                const auto found = files.find(path);
                if (found == files.end()) {
                    return core::Error{core::ErrorCode::NotFound, "No such file"};
                }
                return found->second;
            },
            .write = [this](std::string_view path, std::string_view text) -> core::Result<void> {
                if (fail_writes) {
                    return core::Error{core::ErrorCode::IoError, "The disk is full"};
                }
                files[std::string(path)] = std::string(text);
                return {};
            }};
    }
};

constexpr std::string_view k_products =
    "[billing.local.products.coins]\nkind = \"consumable\"\ntitle = \"100 coins\"\n"
    "price = \"$0.99\"\n"
    "[billing.local.products.no_ads]\nkind = \"permanent\"\ntitle = \"No ads\"\n"
    "price = \"$2.99\"\n";

core::Result<std::unique_ptr<BillingService>> make(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_billing_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<BillingService>(std::vector<std::string>{"local"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::unique_ptr<BillingService> start(Folder& folder, std::string_view outcome = "") {
    std::string text(k_products);
    if (!outcome.empty()) {
        text = std::string("[billing.local]\noutcome = \"") + std::string(outcome) + "\"\n" + text;
    }
    auto made = make(text);
    REQUIRE(made.has_value());
    std::unique_ptr<BillingService> service = std::move(made.value());
    REQUIRE(service->start(folder.user_files()).has_value());
    return service;
}

std::vector<Event> poll(BillingService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Local billing gives the products it sells, in the order asked, and skips others") {
    Folder folder;
    const auto service = start(folder);
    CHECK(service->available());
    const std::vector<std::string> ids{"no_ads", "gems", "coins"};
    service->request_products(ids);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Products);
    REQUIRE(events[0].products.size() == 2);
    CHECK(events[0].products[0].id == "no_ads");
    CHECK(events[0].products[0].kind == ProductKind::Permanent);
    CHECK(events[0].products[0].price == "$2.99");
    CHECK(events[0].products[1].title == "100 coins");
}

TEST_CASE("Local billing sells a consumable again once it is consumed") {
    Folder folder;
    const auto service = start(folder);
    service->purchase("coins");
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].kind == EventKind::Purchased);
    const Purchase bought = events[0].purchase;
    CHECK(bought.product_id == "coins");
    CHECK_FALSE(bought.token.empty());

    service->purchase("coins");
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);

    service->consume(bought);
    service->purchase("coins");
    events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Consumed);
    CHECK(events[1].kind == EventKind::Purchased);
    CHECK(events[1].purchase.token != bought.token);
}

TEST_CASE("Local billing keeps permanent products, which can't be consumed") {
    Folder folder;
    Purchase bought;
    {
        const auto first_run = start(folder);
        first_run->purchase("no_ads");
        const std::vector<Event> events = poll(*first_run);
        REQUIRE(events.size() == 1);
        bought = events[0].purchase;
        first_run->consume(bought);
        CHECK(poll(*first_run)[0].kind == EventKind::Failed);
    }
    const auto second_run = start(folder);
    second_run->restore();
    second_run->purchase("no_ads");
    const std::vector<Event> events = poll(*second_run);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Restored);
    REQUIRE(events[0].purchases.size() == 1);
    CHECK(events[0].purchases[0].token == bought.token);
    CHECK(events[1].kind == EventKind::Failed);
}

TEST_CASE("Local billing cancels or fails every purchase, as its configuration asks") {
    Folder folder;
    const auto cancelling = start(folder, "cancelled");
    cancelling->purchase("coins");
    CHECK(poll(*cancelling)[0].kind == EventKind::Cancelled);
    const auto failing = start(folder, "failed");
    failing->purchase("coins");
    CHECK(poll(*failing)[0].kind == EventKind::Failed);
    failing->restore();
    CHECK(poll(*failing)[0].purchases.empty());
}

TEST_CASE("Local billing refuses unknown products and keeps nothing when it can't save") {
    Folder folder;
    const auto service = start(folder);
    service->purchase("gems");
    std::vector<Event> events = poll(*service);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].product_id == "gems");

    folder.fail_writes = true;
    service->purchase("coins");
    service->restore();
    events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].message == "The disk is full");
    CHECK(events[1].purchases.empty());
}

TEST_CASE("Local billing refuses configurations it can't read") {
    CHECK_FALSE(make("[billing.local]\noutcome = \"maybe\"").has_value());
    CHECK_FALSE(make("[billing.local.products.coins]\nkind = \"cheap\"").has_value());
    CHECK_FALSE(
        make("[billing.local.products.coins]\nkind = \"consumable\"\nprice = 1").has_value());
}
