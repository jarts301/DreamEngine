// Analytics through PostHog (ADR 0108), an open-source service, in its cloud or on one's own
// server, with nothing but HTTP requests to its batch endpoint.
//
//     [analytics.posthog]
//     key = "phc_..."                      # The project token, from the project's settings.
//     host = "https://us.i.posthog.com"    # Optional. "https://eu.i.posthog.com" for a project in
//                                          # the EU, or one's own server.
//     location = false                     # Optional: whether PostHog works out the player's
//                                          # country and city from their address.
//
// Events are anonymous: PostHog makes no profile of the player. It still sees the address requests
// come from, as any server does, and keeps it unless the project's settings discard it.

#include "dream/analytics/analytics.h"
#include "dream/core/config.h"
#include "dream/core/json_text.h"
#include "dream/core/module_registry.h"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace dream::modules {
namespace {

using namespace analytics;
using core::json_string;

// "2026-12-12T10:15:00.250Z". Written by hand, as not every standard library formats dates yet.
std::string iso_time(std::int64_t unix_milliseconds) {
    using namespace std::chrono;
    const sys_time<milliseconds> time{milliseconds{unix_milliseconds}};
    const sys_days day = floor<days>(time);
    const year_month_day date{day};
    const hh_mm_ss<milliseconds> clock{time - day};
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", static_cast<int>(date.year()),
                       static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                       clock.hours().count(), clock.minutes().count(), clock.seconds().count(),
                       clock.subseconds().count());
}

std::string json_value(const Value& value) {
    return std::visit(
        [](const auto& held) -> std::string {
            using Held = std::decay_t<decltype(held)>;
            if constexpr (std::is_same_v<Held, std::string>) {
                return json_string(held);
            } else if constexpr (std::is_same_v<Held, double>) {
                // JSON has no infinity and no NaN.
                return std::isfinite(held) ? std::format("{}", held) : std::string("null");
            } else {
                return std::format("{}", held);
            }
        },
        value);
}

class PosthogAnalytics final : public AnalyticsBackend {
public:
    PosthogAnalytics(std::string key, std::string host, bool location)
        : m_key(std::move(key)), m_url(std::move(host) + "/batch/"), m_location(location) {}

    bool available() const override {
        return true;
    }

    core::Result<void> deliver(std::span<const Event> events, const Context& context,
                               const Sender& send) override {
        std::string text = std::format("{{\"api_key\":{},\"batch\":[", json_string(m_key));
        for (std::size_t index = 0; index < events.size(); ++index) {
            text += (index > 0 ? "," : "") + event_json(events[index], context);
        }
        text += "]}";
        const std::span<const std::byte> bytes = std::as_bytes(std::span(text));
        const core::Result<platform::HttpResponse> answer = send(platform::HttpRequest{
            .url = m_url,
            .headers = {{"Content-Type", "application/json"}},
            .body = std::vector<std::byte>(bytes.begin(), bytes.end()),
            .timeout_seconds = 5});
        if (!answer.has_value()) {
            return core::Error{core::ErrorCode::IoError, answer.error().message};
        }
        const int status = answer.value().status;
        if (status >= 200 && status < 300) {
            return {};
        }
        // What PostHog says to try again; the other refusals would meet the same answer.
        const bool again = status == 404 || status == 408 || status == 429 || status >= 500;
        return core::Error{again ? core::ErrorCode::IoError : core::ErrorCode::InvalidArgument,
                           std::format("PostHog answered with status {}: {}", status,
                                       std::string_view(answer.value().body).substr(0, 200))};
    }

private:
    [[nodiscard]] std::string event_json(const Event& event, const Context& context) const {
        // The game's own first: of two properties with one name, the last one counts.
        std::string properties;
        for (const Property& property : event.properties) {
            properties +=
                std::format("{}:{},", json_string(property.name), json_value(property.value));
        }
        for (const auto& [name, value] :
             {std::pair<std::string_view, const std::string&>{"application", context.application},
              {"$app_version", context.application_version},
              {"platform", context.platform},
              {"engine_version", context.engine_version},
              {"session", context.session}}) {
            if (!value.empty()) {
                properties += std::format("{}:{},", json_string(name), json_string(value));
            }
        }
        if (!m_location) {
            properties += "\"$geoip_disable\":true,";
        }
        return std::format("{{\"event\":{},\"distinct_id\":{},\"timestamp\":\"{}\","
                           "\"properties\":{{{}\"$process_person_profile\":false}}}}",
                           json_string(event.name), json_string(context.player),
                           iso_time(event.unix_milliseconds), properties);
    }

    std::string m_key;
    std::string m_url;
    bool m_location = false;
};

core::Result<std::unique_ptr<AnalyticsBackend>> create(const core::Config& config) {
    const std::optional<std::string_view> key = config.get_string("analytics.posthog.key");
    if (!key.has_value() || key->empty()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "The posthog analytics need [analytics.posthog] key, the project token "
                           "from the PostHog project's settings"};
    }
    std::string host(
        config.get_string("analytics.posthog.host").value_or("https://us.i.posthog.com"));
    while (host.ends_with('/')) {
        host.pop_back();
    }
    if (!host.starts_with("https://") && !host.starts_with("http://")) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'analytics.posthog.host' must look like "
                                       "https://eu.i.posthog.com, not '{}'",
                                       host)};
    }
    bool location = false;
    if (config.contains("analytics.posthog.location")) {
        const std::optional<bool> value = config.get_bool("analytics.posthog.location");
        if (!value.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'analytics.posthog.location' must be true or false"};
        }
        location = *value;
    }
    return std::unique_ptr<AnalyticsBackend>{
        std::make_unique<PosthogAnalytics>(std::string(*key), std::move(host), location)};
}

} // namespace

[[nodiscard]] core::Result<void> register_analytics_posthog(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AnalyticsBackend>{.name = "posthog", .create = &create});
}

} // namespace dream::modules
