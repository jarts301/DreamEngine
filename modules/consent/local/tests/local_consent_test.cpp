#include "dream/consent/consent.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_consent_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::consent;

namespace {

core::Result<std::unique_ptr<ConsentService>> create(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_consent_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<ConsentService>(std::vector<std::string>{"local"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::vector<Event> poll(ConsentService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("The local form answers at the next poll, and reviewing it changes the answer for good") {
    std::map<std::string, std::string, std::less<>> kept;
    const core::UserFiles files{
        .read = [&](std::string_view path) -> core::Result<std::string> {
            const auto found = kept.find(path);
            if (found == kept.end()) {
                return core::Error{core::ErrorCode::NotFound, "none"};
            }
            return found->second;
        },
        .write = [&](std::string_view path, std::string_view text) -> core::Result<void> {
            kept.insert_or_assign(std::string(path), std::string(text));
            return {};
        }};
    {
        const auto service = create("").value();
        REQUIRE(service->start(files).has_value());
        CHECK(service->covers(Purpose::PersonalizedAds));
        CHECK_FALSE(service->covers(Purpose::Analytics));
        CHECK(poll(*service).empty());
        service->request();
        std::vector<Event> events = poll(*service);
        REQUIRE(events.size() == 1);
        CHECK(events[0].kind == EventKind::Answered);
        CHECK(events[0].purpose == Purpose::PersonalizedAds);
        CHECK(events[0].granted);
        service->review();
        events = poll(*service);
        REQUIRE(events.size() == 1);
        CHECK_FALSE(events[0].granted);
    }
    const auto later = create("").value();
    REQUIRE(later->start(files).has_value());
    later->request();
    const std::vector<Event> events = poll(*later);
    REQUIRE(events.size() == 1);
    CHECK_FALSE(events[0].granted);
}

TEST_CASE("The local form can cover other purposes, refuse and fail") {
    const auto service =
        create("[consent.local]\npurposes = [\"analytics\", \"crash_reports\"]\n"
               "answer = \"denied\"")
            .value();
    REQUIRE(service->start(core::UserFiles{}).has_value());
    service->request();
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].purpose == Purpose::Analytics);
    CHECK(events[1].purpose == Purpose::CrashReports);
    CHECK_FALSE(events[1].granted);

    const auto failing = create("[consent.local]\nfail = true").value();
    failing->request();
    CHECK(poll(*failing).at(0).kind == EventKind::Failed);

    CHECK_FALSE(create("[consent.local]\nanswer = \"maybe\"").has_value());
    CHECK_FALSE(create("[consent.local]\npurposes = [\"spam\"]").has_value());
    CHECK_FALSE(create("[consent.local]\nfail = 1").has_value());
}
