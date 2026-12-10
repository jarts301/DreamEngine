#include "dream/runtime/achievements.h"
#include "dream/runtime/ads.h"
#include "dream/runtime/app.h"
#include "dream/runtime/billing.h"
#include "dream/runtime/cloud_saves.h"
#include "dream/runtime/leaderboards.h"
#include "dream/runtime/presence.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

const core::Config k_config = core::Config::parse("").value();

// Writes a file through the user folder it is started with, and answers each unlock at the next
// poll.
class FakeAchievements final : public achievements::AchievementService {
public:
    bool available() const override {
        return true;
    }
    core::Result<void> start(const core::UserFiles& files) override {
        if (const core::Result<std::string> missing = files.read("fake.txt"); missing.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument, "fake.txt shouldn't exist yet"};
        }
        return files.write("fake.txt", "started");
    }
    void request_list() override {}
    void unlock(std::string_view id) override {
        m_events.push_back(
            achievements::Event{.kind = achievements::EventKind::Unlocked, .id = std::string(id)});
    }
    void set_progress(std::string_view /*id*/, double /*progress*/) override {}
    void poll(std::vector<achievements::Event>& events) override {
        events.insert(events.end(), m_events.begin(), m_events.end());
        m_events.clear();
    }

private:
    std::vector<achievements::Event> m_events;
};

} // namespace

TEST_CASE("Achievements without a module are unavailable, and list none") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Achievements achievements;
    REQUIRE(achievements.initialize(app).has_value());
    CHECK_FALSE(achievements.available());
    achievements.unlock("first");
    achievements.request_list();
    CHECK(achievements.events().empty());
    achievements.update();
    REQUIRE(achievements.events().size() == 1);
    CHECK(achievements.events()[0].kind == achievements::EventKind::Listed);
    CHECK(achievements.events()[0].list.empty());
    achievements.update();
    CHECK(achievements.events().empty());
}

TEST_CASE("Achievements start their service with the user folder, and pass on its results") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Achievements achievements;
    REQUIRE(achievements.initialize(app, std::make_unique<FakeAchievements>()).has_value());
    REQUIRE(state.user_files.contains("fake.txt"));
    CHECK(state.user_files["fake.txt"].size() == 7);
    CHECK(achievements.available());
    achievements.unlock("first");
    achievements.update();
    REQUIRE(achievements.events().size() == 1);
    CHECK(achievements.events()[0].id == "first");
    achievements.update();
    CHECK(achievements.events().empty());
}

TEST_CASE("Billing without a module has no store: purchases fail, and nothing is owned") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Billing billing;
    REQUIRE(billing.initialize(app).has_value());
    CHECK_FALSE(billing.available());
    billing.purchase("coins");
    billing.restore();
    const std::vector<std::string> ids{"coins"};
    billing.request_products(ids);
    billing.update();
    REQUIRE(billing.events().size() == 3);
    CHECK(billing.events()[0].kind == billing::EventKind::Failed);
    CHECK(billing.events()[0].product_id == "coins");
    CHECK(billing.events()[1].kind == billing::EventKind::Restored);
    CHECK(billing.events()[1].purchases.empty());
    CHECK(billing.events()[2].kind == billing::EventKind::Products);
    CHECK(billing.events()[2].products.empty());
}

TEST_CASE(
    "Leaderboards without a module are unavailable: boards are empty, submitting does nothing") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Leaderboards leaderboards;
    REQUIRE(leaderboards.initialize(app).has_value());
    CHECK_FALSE(leaderboards.available());
    leaderboards.submit("distance", 10);
    leaderboards.request_scores("distance", leaderboards::Range::Top, 10);
    CHECK(leaderboards.events().empty());
    leaderboards.update();
    REQUIRE(leaderboards.events().size() == 1);
    CHECK(leaderboards.events()[0].kind == leaderboards::EventKind::Scores);
    CHECK(leaderboards.events()[0].board == "distance");
    CHECK(leaderboards.events()[0].entries.empty());
    CHECK_FALSE(leaderboards.events()[0].player.has_value());
    leaderboards.update();
    CHECK(leaderboards.events().empty());
}

TEST_CASE("Cloud saves without a module have no cloud: no slots, and saving fails") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    CloudSaves cloud_saves;
    REQUIRE(cloud_saves.initialize(app).has_value());
    CHECK_FALSE(cloud_saves.available());
    cloud_saves.request_list();
    cloud_saves.load("slot1");
    cloud_saves.save("slot1", "data", "");
    cloud_saves.resolve("slot1", cloud_saves::Keep::Mine);
    cloud_saves.remove("slot1");
    cloud_saves.update();
    REQUIRE(cloud_saves.events().size() == 5);
    CHECK(cloud_saves.events()[0].kind == cloud_saves::EventKind::Listed);
    CHECK(cloud_saves.events()[0].slots.empty());
    CHECK(cloud_saves.events()[1].kind == cloud_saves::EventKind::Missing);
    CHECK(cloud_saves.events()[1].slot == "slot1");
    CHECK(cloud_saves.events()[2].kind == cloud_saves::EventKind::Failed);
    CHECK_FALSE(cloud_saves.events()[2].message.empty());
    CHECK(cloud_saves.events()[3].kind == cloud_saves::EventKind::Failed);
    CHECK(cloud_saves.events()[4].kind == cloud_saves::EventKind::Removed);
    CHECK(state.user_files.empty());
}

TEST_CASE("Presence without a module shows nothing, and answers nothing") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Presence presence;
    REQUIRE(presence.initialize(app).has_value());
    CHECK_FALSE(presence.available());
    presence.set_status(presence::Status{.details = "In level 1"});
    presence.clear();
    presence.update();
    CHECK(presence.events().empty());
    CHECK(state.user_files.empty());
}

TEST_CASE("Ads without a module have none: nothing loads or shows") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Ads ads;
    REQUIRE(ads.initialize(app).has_value());
    CHECK_FALSE(ads.available());
    ads.set_personalized(true);
    ads.load("level_end");
    ads.show("level_end");
    ads.hide("level_end");
    CHECK(ads.events().empty());
    ads.update();
    REQUIRE(ads.events().size() == 2);
    CHECK(ads.events()[0].kind == ads::EventKind::Failed);
    CHECK(ads.events()[0].placement == "level_end");
    CHECK(ads.events()[1].kind == ads::EventKind::Failed);
    ads.update();
    CHECK(ads.events().empty());
}
