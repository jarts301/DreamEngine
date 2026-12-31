#include "dream/runtime/app.h"
#include "dream/runtime/online_services.h"
#include "dream/runtime/player_account.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using namespace dream::online_services;

namespace {

const core::Config k_config = core::Config::parse("").value();

// Keeps its device id where it is told, and finds a match by sending one request through the
// platform, answering with the request's status.
class FakeOnline final : public OnlineService {
public:
    bool available() const override {
        return true;
    }
    core::Result<void> start(const Context& context) override {
        m_context = context;
        return context.files.write(context.device_file, "device");
    }
    void sign_in() override {}
    void find_match(std::string_view mode) override {
        platform::HttpRequest request;
        request.url = "https://services.example.com/" + std::string(mode);
        const core::Result<platform::HttpResponse> answer = m_context.send(request);
        m_events.push_back(Event{.kind = answer.has_value() ? EventKind::MatchFound
                                                            : EventKind::Failed,
                                 .match = {.address = "203.0.113.5", .port = 27015}});
    }
    void cancel_match() override {}
    void offer_server(const Server& /*server*/) override {}
    void set_server_players(std::uint32_t players) override {
        m_players = players;
    }
    void poll(std::vector<Event>& events) override {
        events.insert(events.end(), m_events.begin(), m_events.end());
        m_events.clear();
    }

    std::uint32_t m_players = 0;

private:
    Context m_context;
    std::vector<Event> m_events;
};

// Records the modes it is sent, and gives the events a test hands it.
class LobbyFake final : public OnlineService {
public:
    bool available() const override {
        return true;
    }
    bool social() const override {
        return true;
    }
    core::Result<void> start(const Context& context) override {
        version = context.version;
        return {};
    }
    void sign_in() override {}
    void find_match(std::string_view mode) override {
        sent.emplace_back(mode);
    }
    void cancel_match() override {}
    void offer_server(const Server& server) override {
        sent.push_back(server.mode);
    }
    void set_server_players(std::uint32_t /*players*/) override {}
    void create_lobby(const LobbyDesc& desc) override {
        sent.push_back(desc.mode);
    }
    void find_lobbies(std::string_view mode) override {
        sent.emplace_back(mode);
    }
    void leave_lobby() override {
        ++left;
    }
    void poll(std::vector<Event>& events) override {
        events.insert(events.end(), coming.begin(), coming.end());
        coming.clear();
    }

    std::string version;
    std::vector<std::string> sent;
    std::vector<Event> coming;
    int left = 0;
};

} // namespace

TEST_CASE("Online services send modes with the game's version, and leave a lobby of another") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    online.set_version("1.4");
    auto owned = std::make_unique<LobbyFake>();
    LobbyFake& fake = *owned;
    REQUIRE(online.initialize(app, std::move(owned)).has_value());
    CHECK(fake.version == "1.4");
    online.find_match("duo");
    online.find_lobbies("duo");
    online.create_lobby({.mode = "duo"});
    online.offer_server({.id = "s", .mode = "duo"});
    CHECK(fake.sent == std::vector<std::string>{"duo@1.4", "duo@1.4", "duo@1.4", "duo@1.4"});

    // The game sees modes as it named them.
    fake.coming.push_back(Event{.kind = EventKind::LobbiesFound,
                                .lobbies = {LobbySummary{.id = "a", .mode = "duo@1.4"}}});
    fake.coming.push_back(Event{.kind = EventKind::LobbyChanged,
                                .lobby = {.id = "b", .code = "K7QX2", .mode = "duo@1.4"}});
    online.update();
    REQUIRE(online.events().size() == 2);
    CHECK(online.events()[0].lobbies[0].mode == "duo");
    REQUIRE(online.lobby().has_value());
    CHECK(online.lobby()->mode == "duo");

    // Joined by its code, but another version's: left, and Failed says why.
    fake.coming.push_back(Event{.kind = EventKind::LobbyChanged,
                                .lobby = {.id = "c", .code = "M4RT8", .mode = "duo@1.3"}});
    online.update();
    REQUIRE(online.events().size() == 1);
    CHECK(online.events()[0].kind == EventKind::Failed);
    CHECK(online.events()[0].message ==
          "That lobby plays version 1.3 and this game is version 1.4");
    CHECK(fake.left == 1);
    CHECK(online.lobby()->id == "b");

    // Its version comes from another player's game, so it can't add lines to the log.
    fake.coming.push_back(Event{.kind = EventKind::LobbyChanged,
                                .lobby = {.id = "d", .code = "P5SV9", .mode = "duo@1\n[ERROR]"}});
    online.update();
    REQUIRE(online.events().size() == 1);
    CHECK(online.events()[0].message ==
          "That lobby plays version 1?[ERROR] and this game is version 1.4");
    CHECK(fake.left == 2);

    fake.coming.push_back(Event{.kind = EventKind::UpdateRequired, .text = "1.5"});
    online.update();
    CHECK(online.update_required() == "1.5");
}

TEST_CASE("Online services play [network] version, or else the game's") {
    FakeState state;
    const core::Config config =
        core::Config::parse("[network]\nversion = \"2.0-beta.1\"\n").value();
    App app{std::make_unique<FakePlatform>(state), config};
    OnlineServices online;
    REQUIRE(online.initialize(app, std::make_unique<LobbyFake>()).has_value());
    CHECK(online.version() == "2.0-beta.1");
}

TEST_CASE("Online services without a module are unavailable, and every request fails") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    REQUIRE(online.initialize(app).has_value());
    CHECK_FALSE(online.available());
    CHECK(online.service() == nullptr);
    online.find_match("duo");
    online.sign_in();
    online.cancel_match();
    online.set_server_players(2);
    CHECK(online.events().empty());
    online.update();
    REQUIRE(online.events().size() == 2);
    CHECK(online.events()[0].kind == EventKind::Failed);
    CHECK_FALSE(online.events()[0].message.empty());
    online.update();
    CHECK(online.events().empty());
}

TEST_CASE("Data for players fails, with its ticket, without a module that keeps it") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    const auto check_all_fail = [&] {
        CHECK_FALSE(online.player_data());
        online.load_data(1);
        online.save_data(2, {});
        online.load_player_data(3, "player-1");
        online.save_player_data(4, {});
        online.update();
        REQUIRE(online.events().size() == 4);
        std::uint32_t ticket = 1;
        for (const Event& event : online.events()) {
            CHECK(event.kind == EventKind::Failed);
            CHECK(event.ticket == ticket++);
        }
    };
    check_all_fail();
    REQUIRE(online.initialize(app, std::make_unique<LobbyFake>()).has_value());
    check_all_fail();
}

TEST_CASE("Online services keep the device id in the file given, and send through the platform") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    REQUIRE(online.initialize(app, std::make_unique<FakeOnline>(), "second.txt").has_value());
    CHECK(online.available());
    CHECK(state.user_files.contains("second.txt"));
    online.find_match("duo");
    online.update();
    REQUIRE(online.events().size() == 1);
    CHECK(online.events()[0].kind == EventKind::MatchFound);
    REQUIRE(state.http_urls.size() == 1);
    // The mode carries the game's version, so only players of one version meet (ADR 0129).
    CHECK(state.http_urls[0] == "https://services.example.com/duo@" + online.version());

    state.http_offline = true;
    online.find_match("duo");
    online.update();
    REQUIRE(online.events().size() == 1);
    CHECK(online.events()[0].kind == EventKind::Failed);
}

TEST_CASE("Online services refuse to start without a service") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    CHECK_FALSE(online.initialize(app, std::unique_ptr<OnlineService>{}).has_value());
}

TEST_CASE("Finding a player again fails without a module that can") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    CHECK_FALSE(online.accounts());
    online.request_accounts();
    online.link_account({.account = "google", .token = "t"});
    online.unlink_account("google");
    online.request_recovery_code();
    online.sign_in_with({.account = "google", .token = "t"});
    online.sign_in_with_code("ABCD");
    online.delete_player();
    online.update();
    REQUIRE(online.events().size() == 7);
    for (const Event& event : online.events()) {
        CHECK(event.kind == EventKind::Failed);
    }
}

TEST_CASE("Another player signing in, or deleting one, forgets what was known") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    auto owned = std::make_unique<LobbyFake>();
    LobbyFake& fake = *owned;
    REQUIRE(online.initialize(app, std::move(owned)).has_value());
    const Event friends{.kind = EventKind::FriendsChanged, .friends = {Friend{}}};
    fake.coming = {Event{.kind = EventKind::SignedIn, .player = "a", .player_name = "Ana"},
                   friends};
    online.update();
    CHECK(online.friends().size() == 1);
    // The same player again, as after sign_in twice, keeps them.
    fake.coming = {Event{.kind = EventKind::SignedIn, .player = "a", .player_name = "Ana"}};
    online.update();
    CHECK(online.friends().size() == 1);
    fake.coming = {Event{.kind = EventKind::SignedIn, .player = "b", .player_name = "Ben"}};
    online.update();
    CHECK(online.friends().empty());
    CHECK(online.name() == "Ben");
    fake.coming = {Event{.kind = EventKind::PlayerDeleted}};
    online.update();
    CHECK(online.player().empty());
    CHECK(online.token().empty());
}

TEST_CASE("Without a player_account module, asking for a proof fails") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    PlayerAccount account;
    REQUIRE(account.initialize(app).has_value());
    CHECK_FALSE(account.available());
    CHECK(account.account().empty());
    account.request_proof(player_account::Ask::Player);
    account.update();
    REQUIRE(account.events().size() == 1);
    CHECK(account.events()[0].kind == player_account::EventKind::Failed);
    account.update();
    CHECK(account.events().empty());
    CHECK_FALSE(account.initialize(nullptr).has_value());
}
