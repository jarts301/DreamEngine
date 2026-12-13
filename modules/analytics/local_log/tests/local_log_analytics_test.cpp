#include "dream/analytics/analytics.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_analytics_local_log(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::analytics;

TEST_CASE("The local log takes events and sends nothing") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_analytics_local_log(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    auto created =
        registry.create<AnalyticsBackend>(std::vector<std::string>{"local_log"}, config);
    REQUIRE(created.has_value());
    AnalyticsBackend& backend = *created.value().instance;
    CHECK(backend.available());
    int requests = 0;
    const std::vector<Event> events{
        Event{.name = "level_won",
              .properties = {{"level", std::int64_t{3}}, {"mode", std::string("hard")}}}};
    CHECK(backend
              .deliver(events, Context{},
                       [&](const platform::HttpRequest&) -> core::Result<platform::HttpResponse> {
                           ++requests;
                           return platform::HttpResponse{};
                       })
              .has_value());
    CHECK(requests == 0);
}
