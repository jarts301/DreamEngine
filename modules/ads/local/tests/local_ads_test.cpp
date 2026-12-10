#include "dream/ads/ads.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_ads_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::ads;

namespace {

constexpr std::string_view k_placements = R"(
[ads.local.placements.bottom]
format = "banner"

[ads.local.placements.level_end]
format = "interstitial"

[ads.local.placements.extra_life]
format = "rewarded"
reward = "lives"
amount = 1
)";

core::Result<std::unique_ptr<AdService>> create(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_ads_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<AdService>(std::vector<std::string>{"local"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::unique_ptr<AdService> start(std::string_view settings = "") {
    auto created = create(std::string(settings) + std::string(k_placements));
    REQUIRE(created.has_value());
    std::unique_ptr<AdService> service = std::move(created).value();
    REQUIRE(service->start(core::UserFiles{}).has_value());
    return service;
}

std::vector<Event> poll(AdService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Local ads load at the next poll, not personalized until allowed") {
    const auto service = start();
    CHECK(service->available());
    service->load("level_end");
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Loaded);
    CHECK(events[0].placement == "level_end");
    CHECK_FALSE(events[0].personalized);

    service->set_personalized(true);
    service->load("level_end");
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].personalized);
}

TEST_CASE("Local rewarded ads show, reward and close a poll apart, then need loading again") {
    const auto service = start();
    service->load("extra_life");
    poll(*service);
    service->show("extra_life");
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Shown);
    events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Rewarded);
    CHECK(events[0].reward == "lives");
    CHECK(events[0].amount == 1);
    CHECK(events[1].kind == EventKind::Closed);
    CHECK(poll(*service).empty());

    service->show("extra_life");
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
}

TEST_CASE("Local rewarded ads skipped by the player close without a reward") {
    const auto service = start("[ads.local]\nwatch = \"skip\"\n");
    service->load("extra_life");
    service->show("extra_life");
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[1].kind == EventKind::Shown);
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Closed);
}

TEST_CASE("Local ads show one full-screen ad at a time") {
    const auto service = start();
    service->load("level_end");
    service->load("extra_life");
    service->show("level_end");
    service->show("extra_life");
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 4);
    CHECK(events[2].kind == EventKind::Shown);
    CHECK(events[3].kind == EventKind::Failed);
    CHECK(events[3].placement == "extra_life");
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Closed);

    // Once closed, the other one shows: it is still loaded.
    service->show("extra_life");
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Shown);
}

TEST_CASE("Local banners stay on screen until hidden, and stay loaded") {
    const auto service = start();
    service->load("bottom");
    service->show("bottom");
    service->show("bottom");
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[1].kind == EventKind::Shown);
    CHECK(poll(*service).empty());

    service->hide("bottom");
    service->hide("bottom");
    service->show("bottom");
    events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Closed);
    CHECK(events[1].kind == EventKind::Shown);
}

TEST_CASE("Local ads fail without a fill, a placement, or anything loaded") {
    const auto unfilled = start("[ads.local]\nfill = false\n");
    unfilled->load("level_end");
    unfilled->show("level_end");
    std::vector<Event> events = poll(*unfilled);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[1].kind == EventKind::Failed);

    const auto service = start();
    service->load("missing");
    service->hide("missing");
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].placement == "missing");
}

TEST_CASE("Local ads refuse a configuration they can't read") {
    CHECK_FALSE(create("[ads.local]\nwatch = \"some\"").has_value());
    CHECK_FALSE(create("[ads.local]\nfill = 1").has_value());
    CHECK_FALSE(create("[ads.local.placements.a]\nformat = \"video\"").has_value());
    CHECK_FALSE(
        create("[ads.local.placements.a]\nformat = \"rewarded\"\namount = \"one\"").has_value());
    CHECK(create("[ads.local.placements.a]\nformat = \"banner\"").has_value());
}
