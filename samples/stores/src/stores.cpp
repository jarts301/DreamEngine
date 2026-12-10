// A game's store services (ADR 0094, 0095, 0096): it lists its achievements, sells coins and a
// permanent product, grants and consumes what it sells, unlocks achievements for buying, puts a
// score on a leaderboard, saves its progress to the cloud, tells friends where the player is, and
// offers coins for watching an ad. Nothing is drawn; what happened is logged and
// printed when it stops. With the `local` backends everything is bought for free and kept in the
// user folder; with `null` there is no store.

#include "dream/core/log.h"
#include "dream/runtime/achievements.h"
#include "dream/runtime/ads.h"
#include "dream/runtime/app.h"
#include "dream/runtime/billing.h"
#include "dream/runtime/cloud_saves.h"
#include "dream/runtime/game.h"
#include "dream/runtime/leaderboards.h"
#include "dream/runtime/presence.h"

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
        if (const core::Result<void> started = m_leaderboards.initialize(app);
            !started.has_value()) {
            return started;
        }
        if (const core::Result<void> started = m_cloud_saves.initialize(app);
            !started.has_value()) {
            return started;
        }
        if (const core::Result<void> started = m_presence.initialize(app); !started.has_value()) {
            return started;
        }
        if (const core::Result<void> started = m_ads.initialize(app); !started.has_value()) {
            return started;
        }
        m_achievements.request_list();
        const std::vector<std::string> products{"coins_100", "no_ads"};
        m_billing.request_products(products);
        // What the player already owns, as after reinstalling: the permanent product is bought
        // only if it isn't among it.
        m_billing.restore();
        // The same score each run, so the player's best and rank stay the same.
        m_leaderboards.submit("distance", 250);
        m_leaderboards.request_scores("distance", leaderboards::Range::Top, 10);
        // Without a cloud, a game keeps its saves in its user folder only.
        if (m_cloud_saves.available()) {
            m_cloud_saves.load("progress");
        }
        m_presence.set_status(presence::Status{.details = "In the shop", .state = "Buying coins"});
        // Without ads, a game doesn't offer what they would give.
        if (m_ads.available()) {
            m_ads.load("extra_coins");
        }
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
        m_leaderboards.update();
        for (const leaderboards::Event& event : m_leaderboards.events()) {
            on_leaderboard(event);
        }
        m_cloud_saves.update();
        for (const cloud_saves::Event& event : m_cloud_saves.events()) {
            on_cloud_save(event);
        }
        m_presence.update();
        for (const presence::Event& event : m_presence.events()) {
            on_presence(event);
        }
        m_ads.update();
        for (const ads::Event& event : m_ads.events()) {
            on_ad(event);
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
        const std::string report = std::format(
            "stores: achievements={} unlocked={} products={} coins={} consumed={} "
            "no_ads={} scores={} rank={} cloud={} presence={} ad={} reward={} failed={}",
            m_listed, unlocked.empty() ? "none" : unlocked, m_products, m_coins, m_consumed,
            m_no_ads ? "owned" : "not owned", m_scores,
            m_rank > 0 ? std::to_string(m_rank) : std::string("none"), m_cloud, m_presence_state,
            m_ad_state, m_reward, m_failed);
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

    void on_leaderboard(const leaderboards::Event& event) {
        switch (event.kind) {
        case leaderboards::EventKind::Scores:
            m_scores = event.entries.size();
            for (const leaderboards::Entry& entry : event.entries) {
                DREAM_LOG_INFO("'{}' #{}: {} {}{}", event.board, entry.rank, entry.player,
                               entry.score, entry.is_player ? " (you)" : "");
            }
            if (event.player.has_value()) {
                m_rank = event.player->rank;
            }
            break;
        case leaderboards::EventKind::Submitted:
            if (event.player.has_value()) {
                DREAM_LOG_INFO("Best on '{}': {}, #{}", event.board, event.player->score,
                               event.player->rank);
            }
            break;
        case leaderboards::EventKind::Failed:
            DREAM_LOG_WARNING("Leaderboard '{}' failed: {}", event.board, event.message);
            ++m_failed;
            break;
        }
    }

    void on_cloud_save(const cloud_saves::Event& event) {
        switch (event.kind) {
        case cloud_saves::EventKind::Loaded:
            DREAM_LOG_INFO("Loaded '{}', saved as \"{}\": {}", event.slot, event.info.description,
                           event.data);
            save_progress();
            break;
        case cloud_saves::EventKind::Missing:
            DREAM_LOG_INFO("Nothing saved in '{}' yet", event.slot);
            save_progress();
            break;
        case cloud_saves::EventKind::Conflict:
            // A game shows the player both copies; the sample keeps its own.
            DREAM_LOG_INFO("Another device saved '{}' as \"{}\"; keeping this one", event.slot,
                           event.info.description);
            m_cloud_saves.resolve(event.slot, cloud_saves::Keep::Mine);
            break;
        case cloud_saves::EventKind::Saved:
            DREAM_LOG_INFO("Saved '{}' ({} bytes)", event.slot, event.info.size);
            m_cloud = "saved";
            break;
        case cloud_saves::EventKind::Listed:
        case cloud_saves::EventKind::Removed:
            break;
        case cloud_saves::EventKind::Failed:
            DREAM_LOG_WARNING("Cloud save '{}' failed: {}", event.slot, event.message);
            ++m_failed;
            break;
        }
    }

    void on_presence(const presence::Event& event) {
        switch (event.kind) {
        case presence::EventKind::Shown:
            m_presence_state = "shown";
            break;
        case presence::EventKind::Cleared:
            m_presence_state = "cleared";
            break;
        case presence::EventKind::Failed:
            DREAM_LOG_WARNING("Presence failed: {}", event.message);
            ++m_failed;
            break;
        }
    }

    void on_ad(const ads::Event& event) {
        switch (event.kind) {
        case ads::EventKind::Loaded:
            // A game offers the reward here, and shows the ad if the player takes it.
            m_ad_state = "loaded";
            m_ads.show(event.placement);
            break;
        case ads::EventKind::Shown:
            // A full-screen ad covers the game until Closed: a game pauses here.
            m_ad_state = "shown";
            break;
        case ads::EventKind::Rewarded:
            DREAM_LOG_INFO("Earned {} {} from '{}'", event.amount, event.reward, event.placement);
            m_reward += event.amount;
            break;
        case ads::EventKind::Closed:
            m_ad_state = "closed";
            break;
        case ads::EventKind::Failed:
            DREAM_LOG_WARNING("Ad '{}' failed: {}", event.placement, event.message);
            ++m_failed;
            break;
        }
    }

    void save_progress() {
        m_cloud_saves.save("progress", std::format("coins={}", m_coins), "The stores sample");
    }

    runtime::Achievements m_achievements;
    runtime::Billing m_billing;
    runtime::Leaderboards m_leaderboards;
    runtime::CloudSaves m_cloud_saves;
    runtime::Presence m_presence;
    runtime::Ads m_ads;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
    std::size_t m_listed = 0;
    std::size_t m_products = 0;
    std::vector<std::string> m_unlocked;
    int m_coins = 0;
    int m_consumed = 0;
    bool m_no_ads = false;
    std::size_t m_scores = 0;
    std::int64_t m_rank = 0;
    std::string m_cloud = "none";
    std::string m_presence_state = "none";
    std::string m_ad_state = "none";
    std::int64_t m_reward = 0;
    int m_failed = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<StoresGame>();
}
