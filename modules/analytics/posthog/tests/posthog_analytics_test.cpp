#include "dream/analytics/analytics.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <limits>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_analytics_posthog(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::analytics;

namespace {

core::Result<std::unique_ptr<AnalyticsBackend>> create(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_analytics_posthog(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<AnalyticsBackend>(std::vector<std::string>{"posthog"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

struct Sent {
    std::string url;
    std::string body;
};

Sender answering(std::vector<Sent>& sent, int status) {
    return [&sent, status](
               const platform::HttpRequest& request) -> core::Result<platform::HttpResponse> {
        sent.push_back({request.url,
                        std::string(reinterpret_cast<const char*>(request.body.data()),
                                    request.body.size())});
        if (status == 0) {
            return core::Error{core::ErrorCode::Unknown, "no network"};
        }
        return platform::HttpResponse{.status = status, .body = "answer"};
    };
}

} // namespace

TEST_CASE("PostHog gets a batch of anonymous events") {
    const auto backend =
        create("[analytics.posthog]\nkey = \"phc_1\"\nhost = \"https://eu.i.posthog.com/\"")
            .value();
    const std::vector<Event> events{
        Event{.name = "level \"1\" won",
              .properties = {{"level", std::int64_t{3}},
                             {"seconds", 41.5},
                             {"hard", true},
                             {"mode", std::string("solo")},
                             {"broken", std::numeric_limits<double>::infinity()}},
              .unix_milliseconds = 1'765'534'500'250},
        Event{.name = "quit", .properties = {}, .unix_milliseconds = 0}};
    const Context context{.application = "Game",
                          .application_version = "1.4.2",
                          .platform = "ios",
                          .engine_version = "",
                          .player = "abc",
                          .session = "s1"};
    std::vector<Sent> sent;
    REQUIRE(backend->deliver(events, context, answering(sent, 200)).has_value());
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].url == "https://eu.i.posthog.com/batch/");
    const std::string shared = "\"application\":\"Game\",\"$app_version\":\"1.4.2\","
                               "\"platform\":\"ios\",\"session\":\"s1\",\"$geoip_disable\":true,"
                               "\"$process_person_profile\":false}}";
    CHECK(sent[0].body ==
          "{\"api_key\":\"phc_1\",\"batch\":["
          "{\"event\":\"level \\\"1\\\" won\",\"distinct_id\":\"abc\","
          "\"timestamp\":\"2025-12-12T10:15:00.250Z\",\"properties\":{"
          "\"level\":3,\"seconds\":41.5,\"hard\":true,\"mode\":\"solo\",\"broken\":null," +
              shared +
              ",{\"event\":\"quit\",\"distinct_id\":\"abc\","
              "\"timestamp\":\"1970-01-01T00:00:00.000Z\",\"properties\":{" +
              shared + "]}");
}

TEST_CASE("PostHog's failures are tried again only when that can help") {
    const auto backend = create("[analytics.posthog]\nkey = \"phc_1\"\nlocation = true").value();
    const std::vector<Event> events{Event{.name = "quit"}};
    std::vector<Sent> sent;
    const auto code = [&](int status) {
        const core::Result<void> delivered =
            backend->deliver(events, Context{}, answering(sent, status));
        REQUIRE_FALSE(delivered.has_value());
        return delivered.error().code;
    };
    CHECK(code(0) == core::ErrorCode::IoError);
    CHECK(code(429) == core::ErrorCode::IoError);
    CHECK(code(503) == core::ErrorCode::IoError);
    CHECK(code(400) == core::ErrorCode::InvalidArgument);
    CHECK(code(401) == core::ErrorCode::InvalidArgument);
    CHECK(sent[0].url == "https://us.i.posthog.com/batch/");
    CHECK(sent[0].body.find("geoip") == std::string::npos);
}

TEST_CASE("PostHog needs a key, and a host that is a URL") {
    CHECK_FALSE(create("").has_value());
    CHECK_FALSE(create("[analytics.posthog]\nkey = \"\"").has_value());
    CHECK_FALSE(create("[analytics.posthog]\nkey = \"k\"\nhost = \"eu\"").has_value());
    CHECK_FALSE(create("[analytics.posthog]\nkey = \"k\"\nlocation = \"yes\"").has_value());
}
