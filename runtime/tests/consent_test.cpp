#include "dream/runtime/consent.h"

#include "dream/ads/ads.h"
#include "dream/core/module_project.h"
#include "dream/runtime/ads.h"
#include "dream/runtime/analytics.h"
#include "dream/runtime/app.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using consent::Purpose;

namespace {

constexpr std::string_view k_modules = "[modules.test]\nanalytics = [\"fake\"]\n"
                                       "crash_upload = [\"null\"]\nads = [\"fake\", \"null\"]\n";

struct Fixture {
    explicit Fixture(std::string_view settings = "")
        : text(std::string(settings) + "\n" + std::string(k_modules)),
          project(core::ModuleProject::load(
                      core::ModuleProjectDefinition{
                          "test", text, [](core::ModuleRegistry&) { return core::Result<void>{}; }})
                      .value()),
          app(std::make_unique<FakePlatform>(platform), project.config(), nullptr, &project) {}

    std::string file(const std::string& path) const {
        const auto found = platform.user_files.find(path);
        return found == platform.user_files.end()
                   ? std::string{}
                   : std::string(reinterpret_cast<const char*>(found->second.data()),
                                 found->second.size());
    }

    std::string text;
    core::ModuleProject project;
    FakeState platform;
    App app;
};

// Covers personalized ads, and answers what a test sets.
class FakeForm final : public consent::ConsentService {
public:
    bool covers(Purpose purpose) const override {
        return purpose == Purpose::PersonalizedAds;
    }
    core::Result<void> start(const core::UserFiles&) override {
        return {};
    }
    void request() override {
        ++requests;
    }
    void review() override {
        ++reviews;
    }
    void poll(std::vector<consent::Event>& events) override {
        events = std::exchange(answers, {});
    }

    int requests = 0;
    int reviews = 0;
    std::vector<consent::Event> answers;
};

// What a backend was given, kept after it is gone.
struct Delivered {
    std::vector<std::string> events;
    std::vector<std::string> players;
    std::optional<core::ErrorCode> failure;
    int batches = 0;
};

class FakeAnalytics final : public analytics::AnalyticsBackend {
public:
    explicit FakeAnalytics(Delivered& delivered) : m_delivered(delivered) {}
    bool available() const override {
        return true;
    }
    core::Result<void> deliver(std::span<const analytics::Event> events,
                               const analytics::Context& context,
                               const analytics::Sender&) override {
        ++m_delivered.batches;
        if (m_delivered.failure.has_value()) {
            return core::Error{*m_delivered.failure, "asked to fail"};
        }
        for (const analytics::Event& event : events) {
            m_delivered.events.push_back(event.name);
        }
        m_delivered.players.push_back(context.player);
        return {};
    }

private:
    Delivered& m_delivered;
};

class FakeAds final : public ads::AdService {
public:
    explicit FakeAds(bool& personalized) : m_personalized(personalized) {}
    bool available() const override {
        return true;
    }
    core::Result<void> start(const core::UserFiles&) override {
        return {};
    }
    void set_personalized(bool personalized) override {
        m_personalized = personalized;
    }
    void load(std::string_view) override {}
    void show(std::string_view) override {}
    void hide(std::string_view) override {}
    void poll(std::vector<ads::Event>&) override {}

private:
    bool& m_personalized;
};

} // namespace

TEST_CASE("Nothing is allowed until the player agrees, and their answers are kept") {
    Fixture fixture;
    {
        Consent consent;
        REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
        CHECK_FALSE(consent.allowed(Purpose::Analytics));
        CHECK(consent.uses(Purpose::Analytics));
        CHECK(consent.uses(Purpose::PersonalizedAds));
        // Only `null` is listed for it.
        CHECK_FALSE(consent.uses(Purpose::CrashReports));
        CHECK(consent.needs_asking());

        std::vector<std::pair<Purpose, bool>> changes;
        const Subscription listening = fixture.app.events().subscribe<ConsentChanged>(
            [&](const ConsentChanged& change) {
                changes.emplace_back(change.purpose, change.allowed);
            });
        consent.set(Purpose::Analytics, true);
        consent.set(Purpose::Analytics, true);
        CHECK(consent.needs_asking());
        consent.set(Purpose::PersonalizedAds, false);
        CHECK_FALSE(consent.needs_asking());
        CHECK(changes == std::vector<std::pair<Purpose, bool>>{{Purpose::Analytics, true},
                                                               {Purpose::PersonalizedAds, false}});
    }
    Consent later;
    REQUIRE(later.initialize(fixture.app, nullptr).has_value());
    CHECK(later.allowed(Purpose::Analytics));
    CHECK(later.answer(Purpose::PersonalizedAds) == Consent::Answer::Denied);
    CHECK(later.answer(Purpose::CrashReports) == Consent::Answer::Unasked);
    CHECK_FALSE(later.needs_asking());
}

TEST_CASE("A project can allow a purpose until the player refuses") {
    Fixture fixture("[consent]\ncrash_reports = \"opt_out\"");
    CHECK(Consent::allowed_at_start(fixture.app, Purpose::CrashReports));
    CHECK_FALSE(Consent::allowed_at_start(fixture.app, Purpose::Analytics));
    Consent consent;
    REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
    CHECK(consent.allowed(Purpose::CrashReports));
    consent.set(Purpose::CrashReports, false);
    CHECK_FALSE(consent.allowed(Purpose::CrashReports));
    CHECK_FALSE(Consent::allowed_at_start(fixture.app, Purpose::CrashReports));

    Fixture wrong("[consent]\nanalytics = \"always\"");
    Consent refused;
    CHECK_FALSE(refused.initialize(wrong.app, nullptr).has_value());
    CHECK_FALSE(Consent::allowed_at_start(wrong.app, Purpose::Analytics));
}

TEST_CASE("Nothing is allowed while the player's answers can't be read") {
    Fixture fixture("[consent]\ncrash_reports = \"opt_out\"");
    {
        Consent consent;
        REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
        consent.set(Purpose::CrashReports, false);
    }
    const std::string path(Consent::k_answers_path.substr(std::string_view("user:/").size()));
    const std::string kept = fixture.file(path);
    REQUIRE_FALSE(kept.empty());
    fixture.platform.unreadable.push_back(path);
    CHECK_FALSE(Consent::allowed_at_start(fixture.app, Purpose::CrashReports));
    {
        Consent consent;
        REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
        CHECK_FALSE(consent.allowed(Purpose::CrashReports));
        CHECK_FALSE(consent.needs_asking());
    }
    // What the player answered is still there, for when it can be.
    CHECK(fixture.file(path) == kept);
}

TEST_CASE("Kept answers that don't read count as not asked") {
    const Consent::Answers none{};
    CHECK(Consent::parse("analytics = ") == none);
    CHECK(Consent::parse("analytics = \"maybe\"\nads = true") == none);
    const Consent::Answers some{Consent::Answer::Granted, Consent::Answer::Unasked,
                                Consent::Answer::Denied};
    CHECK(Consent::parse(Consent::format(some)) == some);
}

TEST_CASE("A purpose a module's form covers is answered by the form alone") {
    Fixture fixture;
    auto service = std::make_unique<FakeForm>();
    FakeForm& form = *service;
    Consent consent;
    REQUIRE(consent.initialize(fixture.app, std::move(service)).has_value());
    consent.request();
    CHECK(form.requests == 1);
    consent.set(Purpose::PersonalizedAds, true);
    CHECK(form.reviews == 1);
    consent.update();
    CHECK_FALSE(consent.allowed(Purpose::PersonalizedAds));

    form.answers = {{.kind = consent::EventKind::Answered,
                     .purpose = Purpose::PersonalizedAds,
                     .granted = true}};
    consent.update();
    CHECK(consent.allowed(Purpose::PersonalizedAds));
    form.answers = {{.kind = consent::EventKind::Failed, .message = "no network"}};
    consent.update();
    CHECK(consent.allowed(Purpose::PersonalizedAds));

    // The game still asks for the rest itself.
    CHECK(consent.needs_asking());
    consent.set(Purpose::Analytics, false);
    CHECK_FALSE(consent.needs_asking());
}

TEST_CASE("Ads are personalized as long as the player allows it") {
    Fixture fixture;
    Consent consent;
    REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
    bool personalized = true;
    Ads ads;
    REQUIRE(ads.initialize(fixture.app, std::make_unique<FakeAds>(personalized)).has_value());
    ads.use_consent(fixture.app, consent);
    CHECK_FALSE(personalized);
    consent.set(Purpose::PersonalizedAds, true);
    CHECK(personalized);
    consent.set(Purpose::PersonalizedAds, false);
    CHECK_FALSE(personalized);
}

TEST_CASE("Analytics record only what the player allows, under an id forgotten when they refuse") {
    Fixture fixture("[analytics]\nsend_seconds = 0");
    Consent consent;
    REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
    Delivered delivered;
    Analytics analytics;
    REQUIRE(analytics.initialize(fixture.app, consent, std::make_unique<FakeAnalytics>(delivered))
                .has_value());
    analytics.record("before");
    CHECK(analytics.waiting() == 0);
    CHECK(fixture.file("settings/analytics.toml").empty());

    consent.set(Purpose::Analytics, true);
    analytics.record("won", {{"level", 3}, {"seconds", 1.5}, {"mode", "hard"}, {"first", true}});
    analytics.update();
    analytics.wait();
    CHECK(delivered.events == std::vector<std::string>{"won"});
    CHECK(analytics.sent() == 1);
    REQUIRE(delivered.players.size() == 1);
    CHECK(delivered.players[0].size() == 32);
    CHECK(fixture.file("settings/analytics.toml").find(delivered.players[0]) != std::string::npos);

    analytics.record("unsent");
    consent.set(Purpose::Analytics, false);
    CHECK(analytics.waiting() == 0);
    CHECK(fixture.file("settings/analytics.toml").find(delivered.players[0]) == std::string::npos);
    analytics.update();
    analytics.wait();
    CHECK(delivered.batches == 1);

    consent.set(Purpose::Analytics, true);
    analytics.record("again");
    analytics.update();
    analytics.wait();
    REQUIRE(delivered.players.size() == 2);
    CHECK(delivered.players[1] != delivered.players[0]);
}

TEST_CASE("Analytics keep the newest events without a network, and drop what is refused") {
    Fixture fixture("[analytics]\nsend_seconds = 0\nbatch = 2\nkeep = 3");
    Consent consent;
    REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
    consent.set(Purpose::Analytics, true);
    Delivered delivered;
    {
        Analytics analytics;
        REQUIRE(
            analytics.initialize(fixture.app, consent, std::make_unique<FakeAnalytics>(delivered))
                .has_value());
        delivered.failure = core::ErrorCode::IoError;
        analytics.record("1");
        analytics.record("2");
        analytics.update();
        analytics.record("3");
        analytics.record("4");
        analytics.wait();
        CHECK(analytics.waiting() == 3);

        delivered.failure = core::ErrorCode::InvalidArgument;
        analytics.update(); // Takes 2 and 3, which are refused.
        analytics.wait();
        CHECK(analytics.waiting() == 1);
        delivered.failure.reset();
        analytics.record("5");
        analytics.record("6");
    }
    // What was left went out at the end, two at a time.
    CHECK(delivered.events == std::vector<std::string>{"4", "5", "6"});
    CHECK(delivered.batches == 4);
}

TEST_CASE("Analytics wait for their time, a full batch, or the game going to the background") {
    Fixture fixture("[analytics]\nbatch = 2");
    Consent consent;
    REQUIRE(consent.initialize(fixture.app, nullptr).has_value());
    consent.set(Purpose::Analytics, true);
    Delivered delivered;
    Analytics analytics;
    REQUIRE(analytics.initialize(fixture.app, consent, std::make_unique<FakeAnalytics>(delivered))
                .has_value());
    analytics.record("1");
    analytics.update();
    analytics.wait();
    CHECK(delivered.batches == 0);
    analytics.record("2");
    analytics.update();
    analytics.wait();
    CHECK(delivered.batches == 1);
    analytics.record("3");
    fixture.app.events().publish(platform::AppPaused{});
    analytics.wait();
    CHECK(delivered.events == std::vector<std::string>{"1", "2", "3"});
}

TEST_CASE("Analytics settings are read and checked") {
    const auto read = [](std::string_view text) {
        return Analytics::read_settings(core::Config::parse(text).value());
    };
    CHECK(read("").value().send_seconds == doctest::Approx(30.0));
    CHECK(read("[analytics]\nbatch = 5").value().batch == 5);
    CHECK_FALSE(read("[analytics]\nbatch = 0").has_value());
    CHECK_FALSE(read("[analytics]\nkeep = \"all\"").has_value());
    CHECK_FALSE(read("[analytics]\nsend_seconds = -1").has_value());
}
