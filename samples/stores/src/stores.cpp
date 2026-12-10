// A game's store services (ADR 0094): it lists its achievements, sells coins and a permanent
// product, grants and consumes what it sells, and unlocks achievements for buying. Nothing is
// drawn; what happened is logged and printed when it stops. With the `local` backends everything
// is bought for free and kept in the user folder; with `null` there is no store.

#include "dream/core/log.h"
#include "dream/runtime/achievements.h"
#include "dream/runtime/app.h"
#include "dream/runtime/billing.h"
#include "dream/runtime/game.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <vector>

using namespace dream;

namespace {

class StoresGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        m_quit_after_frames = app.config().get_int("stores.quit_after_frames").value_or(0);
        if (const core::Result<void> started = m_achievements.initialize(app);
            !started.has_value()) {
            return started;
        }
        if (const core::Result<void> started = m_billing.initialize(app); !started.has_value()) {
            return started;
        }
        m_achievements.request_list();
        const std::vector<std::string> products{"coins_100", "no_ads"};
        m_billing.request_products(products);
        // What the player already owns, as after reinstalling: the permanent product is bought
        // only if it isn't among it.
        m_billing.restore();
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& /*time*/) override {
        ++m_frames;
        m_achievements.update();
        for (const achievements::Event& event : m_achievements.events()) {
            on_achievement(event);
        }
        m_billing.update();
        for (const billing::Event& event : m_billing.events()) {
            on_billing(event);
        }
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_stop(runtime::App& /*app*/) override {
        std::string unlocked;
        for (const std::string& id : m_unlocked) {
            unlocked += (unlocked.empty() ? "" : ",") + id;
        }
        const std::string report =
            std::format("stores: achievements={} unlocked={} products={} coins={} consumed={} "
                        "no_ads={} failed={}",
                        m_listed, unlocked.empty() ? "none" : unlocked, m_products, m_coins,
                        m_consumed, m_no_ads ? "owned" : "not owned", m_failed);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void on_achievement(const achievements::Event& event) {
        switch (event.kind) {
        case achievements::EventKind::Listed:
            m_listed = event.list.size();
            for (const achievements::Achievement& achievement : event.list) {
                DREAM_LOG_INFO("Achievement '{}': {}", achievement.id,
                               achievement.unlocked
                                   ? std::string("unlocked")
                                   : std::format("{:.0f}%", achievement.progress * 100.0));
            }
            break;
        case achievements::EventKind::Unlocked:
            DREAM_LOG_INFO("Unlocked '{}'", event.id);
            if (std::ranges::find(m_unlocked, event.id) == m_unlocked.end()) {
                m_unlocked.push_back(event.id);
            }
            break;
        case achievements::EventKind::Progressed:
            DREAM_LOG_INFO("'{}' is at {:.0f}%", event.id, event.progress * 100.0);
            break;
        case achievements::EventKind::Failed:
            DREAM_LOG_WARNING("Achievement '{}' failed: {}", event.id, event.message);
            ++m_failed;
            break;
        }
    }

    void on_billing(const billing::Event& event) {
        switch (event.kind) {
        case billing::EventKind::Products:
            m_products = event.products.size();
            for (const billing::Product& product : event.products) {
                DREAM_LOG_INFO("For sale: {} ({}), {}", product.title, product.id, product.price);
            }
            if (m_products > 0) {
                m_billing.purchase("coins_100");
            }
            break;
        case billing::EventKind::Restored:
            m_no_ads = std::ranges::any_of(event.purchases, [](const billing::Purchase& owned) {
                return owned.product_id == "no_ads";
            });
            if (!m_no_ads && m_billing.available()) {
                m_billing.purchase("no_ads");
            }
            break;
        case billing::EventKind::Purchased:
            DREAM_LOG_INFO("Bought '{}'", event.purchase.product_id);
            m_achievements.unlock("first_purchase");
            if (event.purchase.product_id == "coins_100") {
                // Granted, then consumed, so it can be bought again.
                m_coins += 100;
                m_achievements.set_progress("rich", static_cast<double>(m_coins) / 300.0);
                m_billing.consume(event.purchase);
            } else if (event.purchase.product_id == "no_ads") {
                m_no_ads = true;
            }
            break;
        case billing::EventKind::Consumed:
            ++m_consumed;
            break;
        case billing::EventKind::Cancelled:
            DREAM_LOG_INFO("The player didn't buy '{}'", event.product_id);
            break;
        case billing::EventKind::Failed:
            DREAM_LOG_WARNING("Buying '{}' failed: {}", event.product_id, event.message);
            ++m_failed;
            break;
        }
    }

    runtime::Achievements m_achievements;
    runtime::Billing m_billing;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
    std::size_t m_listed = 0;
    std::size_t m_products = 0;
    std::vector<std::string> m_unlocked;
    int m_coins = 0;
    int m_consumed = 0;
    bool m_no_ads = false;
    int m_failed = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<StoresGame>();
}
