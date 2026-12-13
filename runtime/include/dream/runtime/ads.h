#pragma once

#include "dream/ads/ads.h"
#include "dream/core/result.h"
#include "dream/runtime/event_bus.h"

#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class Consent;

// The project's ads module, for a game (ADR 0096). Initialize it once, call update once a frame,
// then read what arrived from events():
//
//     [modules.android]
//     ads = ["local"]                 # Or an ad network's, from the game's own modules (ADR 0093).
//
//     m_ads.load("extra_life");
//     ...
//     m_ads.update();
//     for (const ads::Event& event : m_ads.events()) {
//         if (event.kind == ads::EventKind::Loaded) { /* Offer the extra life. */ }
//         if (event.kind == ads::EventKind::Rewarded) { m_lives += event.amount; }
//     }
//
// Ads are chosen without what is known of the player until set_personalized(true), which a game
// calls once the player consents where the law asks for it, or use_consent, which does it from
// their answers (ADR 0108). A project that lists no ads module
// has none: nothing loads.
class Ads {
public:
    Ads() = default;

    Ads(const Ads&) = delete;
    Ads& operator=(const Ads&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void> initialize(App& app, std::unique_ptr<ads::AdService> service);

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const ads::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a service behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // Personalizes ads as long as the player allows it, now and as they change their mind. Both
    // must outlive this.
    void use_consent(App& app, const Consent& consent);

    // See ads::AdService.
    void set_personalized(bool personalized);
    void load(std::string_view placement);
    void show(std::string_view placement);
    void hide(std::string_view placement);

    // Null without a module, or before initialize.
    [[nodiscard]] ads::AdService* service() noexcept {
        return m_service.get();
    }

private:
    void fail(std::string_view placement);

    std::unique_ptr<ads::AdService> m_service;
    std::vector<ads::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<ads::Event> m_unanswered;
    std::optional<Subscription> m_consent_changed;
};

} // namespace dream::runtime
