// What the player agrees to about their data (ADR 0108): the sample asks about analytics as a
// game's own screen would, takes the answer about personalized ads from a module's form, records
// events, and loads an ad chosen as the answers allow. Nothing is drawn; what happened is logged
// and printed when it stops. The answers are kept, so a second run asks nothing.

#include "dream/core/log.h"
#include "dream/runtime/ads.h"
#include "dream/runtime/analytics.h"
#include "dream/runtime/app.h"
#include "dream/runtime/consent.h"
#include "dream/runtime/game.h"

#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>

using namespace dream;

namespace {

class PrivacyGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        m_quit_after_frames = app.config().get_int("privacy.quit_after_frames").value_or(0);
        m_agrees = app.config().get_bool("privacy.agrees").value_or(false);
        if (auto started = m_consent.initialize(app); !started.has_value()) {
            return started;
        }
        if (auto started = m_analytics.initialize(app, m_consent); !started.has_value()) {
            return started;
        }
        if (auto started = m_ads.initialize(app); !started.has_value()) {
            return started;
        }
        m_ads.use_consent(app, m_consent);
        // The form of the platform's or the ad network's, where there is one.
        m_consent.request();
        if (m_consent.needs_asking()) {
            // A game shows a screen here, and waits for the player; the sample's player has
            // already decided.
            DREAM_LOG_INFO("May the game's makers see how you play? {}", m_agrees ? "Yes" : "No");
            m_consent.set(consent::Purpose::Analytics, m_agrees);
        }
        m_analytics.record("game_started");
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& /*time*/) override {
        ++m_frames;
        m_consent.update();
        m_analytics.update();
        m_ads.update();
        for (const ads::Event& event : m_ads.events()) {
            if (event.kind == ads::EventKind::Loaded) {
                m_ad = event.personalized ? "personalized" : "not personalized";
            }
        }
        if (m_frames == 2) {
            m_ads.load("level_end");
            m_analytics.record("level_won", {{"level", 1}, {"seconds", 12.5}, {"mode", "normal"}});
            m_analytics.flush();
        }
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_stop(runtime::App& /*app*/) override {
        m_analytics.wait();
        const std::string report =
            std::format("privacy: analytics={} events={} ad={}",
                        m_consent.allowed(consent::Purpose::Analytics) ? "allowed" : "refused",
                        m_analytics.sent(), m_ad);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // Before what asks it.
    runtime::Consent m_consent;
    runtime::Analytics m_analytics;
    runtime::Ads m_ads;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
    bool m_agrees = false;
    std::string m_ad = "none";
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<PrivacyGame>();
}
