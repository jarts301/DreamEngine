// Ads played without showing one (ADR 0096), to build and test a game's ads before it has an ad
// network's: every ad loads, shows, rewards and closes as a network's would, a frame apart. The
// configuration lists the placements, and how the player and the network behave:
//
//     [ads.local]
//     fill = true             # Whether loading finds an ad; true if unset. Networks often don't.
//     watch = "all"           # Or "skip": the player closes rewarded ads early. "all" if unset.
//
//     [ads.local.placements.level_end]
//     format = "interstitial" # Or "banner", or "rewarded".
//
//     [ads.local.placements.extra_life]
//     format = "rewarded"
//     reward = "lives"
//     amount = 1
//
// A full-screen ad is Shown at the poll after show, and Rewarded and Closed at the one after it,
// as if the player watched it for a frame. Nothing is kept between runs.

#include "dream/ads/ads.h"
#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"

#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace ads;

enum class Format { Banner, Interstitial, Rewarded };

struct Placement {
    Format format = Format::Interstitial;
    std::string reward;
    std::int64_t amount = 0;
    bool loaded = false;
    // A banner on screen.
    bool showing = false;
};

class LocalAds final : public AdService {
public:
    LocalAds(std::map<std::string, Placement, std::less<>> placements, bool fill, bool watch_all)
        : m_placements(std::move(placements)), m_fill(fill), m_watch_all(watch_all) {}

    bool available() const override {
        return true;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void set_personalized(bool personalized) override {
        m_personalized = personalized;
    }

    void load(std::string_view name) override {
        Placement* placement = find(name);
        if (placement == nullptr) {
            return;
        }
        if (!m_fill) {
            fail(name, "No ad to show, as [ads.local] fill asks");
            return;
        }
        placement->loaded = true;
        DREAM_LOG_INFO("Ad loaded for '{}' ({})", name,
                       m_personalized ? "personalized" : "not personalized");
        m_events.push_back(Event{.kind = EventKind::Loaded,
                                 .placement = std::string(name),
                                 .personalized = m_personalized});
    }

    void show(std::string_view name) override {
        Placement* placement = find(name);
        if (placement == nullptr) {
            return;
        }
        if (!placement->loaded) {
            fail(name, std::format("Nothing is loaded for '{}'", name));
            return;
        }
        if (placement->format == Format::Banner) {
            if (!placement->showing) {
                placement->showing = true;
                m_events.push_back(Event{.kind = EventKind::Shown, .placement = std::string(name)});
            }
            return;
        }
        if (m_covering.has_value()) {
            fail(name, std::format("The ad of '{}' is on screen", *m_covering));
            return;
        }
        placement->loaded = false;
        m_covering = std::string(name);
        m_events.push_back(Event{.kind = EventKind::Shown, .placement = std::string(name)});
        if (placement->format == Format::Rewarded && m_watch_all) {
            m_later.push_back(Event{.kind = EventKind::Rewarded,
                                    .placement = std::string(name),
                                    .reward = placement->reward,
                                    .amount = placement->amount});
        }
        m_later.push_back(Event{.kind = EventKind::Closed, .placement = std::string(name)});
    }

    void hide(std::string_view name) override {
        const auto found = m_placements.find(name);
        if (found != m_placements.end() && found->second.showing) {
            found->second.showing = false;
            m_events.push_back(Event{.kind = EventKind::Closed, .placement = std::string(name)});
        }
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            if (event.kind == EventKind::Closed && m_covering == event.placement) {
                m_covering.reset();
            }
            events.push_back(std::move(event));
        }
        m_events = std::move(m_later);
        m_later.clear();
    }

private:
    Placement* find(std::string_view name) {
        const auto found = m_placements.find(name);
        if (found == m_placements.end()) {
            fail(name, std::format("There is no ad placement '{}'", name));
            return nullptr;
        }
        return &found->second;
    }

    void fail(std::string_view name, std::string message) {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .placement = std::string(name),
                                 .message = std::move(message)});
    }

    std::map<std::string, Placement, std::less<>> m_placements;
    bool m_fill = true;
    bool m_watch_all = true;
    bool m_personalized = false;
    // The full-screen ad on screen, until its Closed is delivered.
    std::optional<std::string> m_covering;
    // Delivered at the next poll.
    std::vector<Event> m_events;
    // Delivered at the poll after it.
    std::vector<Event> m_later;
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

core::Result<std::unique_ptr<AdService>> create(const core::Config& config) {
    bool fill = true;
    if (config.contains("ads.local.fill")) {
        const std::optional<bool> value = config.get_bool("ads.local.fill");
        if (!value.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'ads.local.fill' must be true or false"};
        }
        fill = *value;
    }
    const core::Result<std::string_view> watch = read_string(config, "ads.local.watch", "all");
    if (!watch.has_value()) {
        return watch.error();
    }
    if (watch.value() != "all" && watch.value() != "skip") {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'ads.local.watch' must be \"all\" or \"skip\""};
    }

    std::map<std::string, Placement, std::less<>> placements;
    for (const std::string_view name : config.tables_in("ads.local.placements")) {
        const std::string table = std::format("ads.local.placements.{}", name);
        const core::Result<std::string_view> format = read_string(config, table + ".format", "");
        const core::Result<std::string_view> reward = read_string(config, table + ".reward", "");
        for (const core::Result<std::string_view>* value : {&format, &reward}) {
            if (!value->has_value()) {
                return value->error();
            }
        }
        Placement placement{.reward = std::string(reward.value())};
        if (format.value() == "banner") {
            placement.format = Format::Banner;
        } else if (format.value() == "interstitial") {
            placement.format = Format::Interstitial;
        } else if (format.value() == "rewarded") {
            placement.format = Format::Rewarded;
        } else {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}.format' must be \"banner\", "
                                           "\"interstitial\" or \"rewarded\"",
                                           table)};
        }
        if (config.contains(table + ".amount")) {
            const std::optional<std::int64_t> amount = config.get_int(table + ".amount");
            if (!amount.has_value()) {
                return core::Error{
                    core::ErrorCode::InvalidArgument,
                    std::format("Setting '{}.amount' must be a whole number", table)};
            }
            placement.amount = *amount;
        }
        placements.emplace(name, std::move(placement));
    }
    return std::unique_ptr<AdService>{
        std::make_unique<LocalAds>(std::move(placements), fill, watch.value() == "all")};
}

} // namespace

[[nodiscard]] core::Result<void> register_ads_local(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<AdService>{.name = "local", .create = &create});
}

} // namespace dream::modules
