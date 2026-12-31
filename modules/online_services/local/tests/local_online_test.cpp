#include "dream/core/config.h"
#include "dream/core/sha256.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_online_services_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::online_services;

namespace {

std::unique_ptr<OnlineService> make(std::string_view settings = "") {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_online_services_local(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse(settings).value();
    auto created = registry.create<OnlineService>(std::vector<std::string>{"local"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

struct Files {
    std::map<std::string, std::string, std::less<>> stored;
    core::UserFiles user_files() {
        return {
            .read = [this](std::string_view path) -> core::Result<std::string> {
                const auto found = stored.find(path);
                if (found == stored.end()) {
                    return core::Error{core::ErrorCode::NotFound, "none"};
                }
                return found->second;
            },
            .write = [this](std::string_view path, std::string_view text) -> core::Result<void> {
                stored[std::string(path)] = std::string(text);
                return {};
            },
        };
    }
};

std::vector<Event> poll(OnlineService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("A device's id that can't be read isn't replaced") {
    Files files;
    core::UserFiles held = files.user_files();
    held.read = [](std::string_view) -> core::Result<std::string> {
        return core::Error{core::ErrorCode::IoError, "in use"};
    };
    CHECK_FALSE(make()->start({.files = held}).has_value());
    CHECK(files.stored.empty());
}

TEST_CASE("Signing in keeps the device's id, so the player is the same next time") {
    Files files;
    std::string first;
    {
        const auto service = make();
        REQUIRE(service->start({.files = files.user_files()}).has_value());
        service->sign_in();
        const std::vector<Event> events = poll(*service);
        REQUIRE(events.size() == 1);
        CHECK(events[0].kind == EventKind::SignedIn);
        first = events[0].player;
        CHECK(first.starts_with("local-"));
    }
    const auto again = make();
    REQUIRE(again->start({.files = files.user_files()}).has_value());
    again->sign_in();
    CHECK(poll(*again)[0].player == first);

    // Another device file is another player.
    const auto other = make();
    REQUIRE(other->start({.files = files.user_files(), .device_file = "other.txt"}).has_value());
    other->sign_in();
    CHECK(poll(*other)[0].player != first);
}

TEST_CASE("A version older than oldest_version is told to update, and doesn't sign in") {
    const char* settings = "[online_services.local]\noldest_version = \"1.4\"";
    Files files;
    const auto old_game = make(settings);
    REQUIRE(
        old_game->start({.files = files.user_files(), .device_file = "old.txt", .version = "1.3.9"})
            .has_value());
    old_game->sign_in();
    std::vector<Event> events = poll(*old_game);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::UpdateRequired);
    CHECK(events[0].text == "1.4");
    // Told once; it stays signed out.
    old_game->sign_in();
    CHECK(poll(*old_game).empty());

    for (const char* version : {"1.4", "1.10", ""}) {
        const auto game = make(settings);
        REQUIRE(game->start({.files = files.user_files(),
                             .device_file = std::string(version) + ".txt",
                             .version = version})
                    .has_value());
        game->sign_in();
        events = poll(*game);
        REQUIRE(events.size() == 1);
        CHECK(events[0].kind == EventKind::SignedIn);
    }
}

TEST_CASE("Matchmaking hands out the server offered in the program, of the mode asked") {
    Files files;
    const auto server = make();
    REQUIRE(server->start({.files = files.user_files(), .device_file = "s.txt"}).has_value());
    server->offer_server({.id = "one", .address = "127.0.0.1", .port = 27200,
                          .server_key = "ab", .mode = "duo"});

    const auto player = make();
    REQUIRE(player->start({.files = files.user_files()}).has_value());
    player->find_match("duo");
    std::vector<Event> events = poll(*player);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::SignedIn);
    CHECK(events[1].kind == EventKind::MatchFound);
    CHECK(events[1].match.address == "127.0.0.1");
    CHECK(events[1].match.port == 27200);
    CHECK(events[1].match.server_key == "ab");

    player->find_match("trio");
    events = poll(*player);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
}

TEST_CASE("Without an offered server, matchmaking hands out the configured one") {
    const auto player =
        make("[online_services.local]\naddress = \"10.0.0.5\"\nport = 27015\nserver_key = \"cd\"");
    REQUIRE(player->start({}).has_value());
    player->find_match("duo");
    const std::vector<Event> events = poll(*player);
    REQUIRE(events.size() == 2);
    CHECK(events[1].match.address == "10.0.0.5");
    CHECK(events[1].match.server_key == "cd");
}

TEST_CASE("A search can be cancelled before it is answered") {
    const auto player = make("[online_services.local]\naddress = \"10.0.0.5\"\nport = 1");
    REQUIRE(player->start({}).has_value());
    player->sign_in();
    (void)poll(*player);
    player->find_match("duo");
    player->cancel_match();
    const std::vector<Event> events = poll(*player);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Cancelled);
}

TEST_CASE("A bad port is refused") {
    static core::ModuleRegistry registry;
    REQUIRE(modules::register_online_services_local(registry).has_value());
    const core::Config config =
        core::Config::parse("[online_services.local]\naddress = \"a\"\nport = 0").value();
    CHECK_FALSE(registry.create<OnlineService>(std::vector<std::string>{"local"}, config)
                    .has_value());
}

namespace {

// A player of the local services, with what arrived for them.
struct Someone {
    std::unique_ptr<OnlineService> service;
    std::vector<Event> events;
    std::string id;
    std::string token;

    explicit Someone(std::string_view settings = "") : service(make(settings)) {
        REQUIRE(service->start({}).has_value());
        service->sign_in();
        take();
        REQUIRE(find(EventKind::SignedIn) != nullptr);
        id = find(EventKind::SignedIn)->player;
        token = find(EventKind::SignedIn)->token;
    }

    // What arrived since the last call.
    std::vector<Event>& take() {
        events.clear();
        service->poll(events);
        return events;
    }

    [[nodiscard]] const Event* find(EventKind kind) const {
        for (const Event& event : events) {
            if (event.kind == kind) {
                return &event;
            }
        }
        return nullptr;
    }
};

} // namespace

TEST_CASE("Players choose names, unique in the game") {
    Someone ana;
    Someone ben;
    CHECK(ana.find(EventKind::SignedIn)->player_name.starts_with("Player-"));
    ana.service->set_name("Ana_1");
    ana.take();
    REQUIRE(ana.find(EventKind::NameSet) != nullptr);
    CHECK(ana.find(EventKind::NameSet)->player_name == "Ana_1");
    for (const char* name : {"ana_1", "x", "has space", "seventeen-letters"}) {
        ben.service->set_name(name);
        ben.take();
        CHECK(ben.find(EventKind::Failed) != nullptr);
    }
}

TEST_CASE("Friends ask, accept, see what each other does, and block") {
    Someone ana;
    Someone ben;
    ana.service->set_name("AnaF");
    ben.service->set_name("BenF");
    ana.service->set_activity(Activity::Online);
    ben.service->set_activity(Activity::Online);
    ana.take();
    ben.take();

    ana.service->add_friend("benf");
    ana.take();
    REQUIRE(ana.find(EventKind::FriendsChanged) != nullptr);
    CHECK(ana.find(EventKind::FriendsChanged)->friends.at(0).state == FriendState::Asked);
    ben.take();
    REQUIRE(ben.find(EventKind::FriendAsked) != nullptr);
    CHECK(ben.find(EventKind::FriendAsked)->from.name == "AnaF");

    ben.service->add_friend("AnaF");
    ben.take();
    ana.take();
    REQUIRE(ana.find(EventKind::FriendsChanged) != nullptr);
    const Friend& seen = ana.find(EventKind::FriendsChanged)->friends.at(0);
    CHECK(seen.state == FriendState::Friend);
    CHECK(seen.activity == Activity::Online);

    ben.service->set_activity(Activity::Playing);
    ana.take();
    REQUIRE(ana.find(EventKind::FriendsChanged) != nullptr);
    CHECK(ana.find(EventKind::FriendsChanged)->friends.at(0).activity == Activity::Playing);

    // Blocked: Ana no longer sees Ben, and Ben's new ask goes unanswered.
    ana.service->block(ben.id);
    ana.take();
    CHECK(ana.find(EventKind::FriendsChanged)->friends.at(0).state == FriendState::Blocked);
    ben.service->add_friend("AnaF");
    ana.take();
    CHECK(ana.find(EventKind::FriendAsked) == nullptr);
    ana.service->add_friend("nobody-here");
    ana.take();
    CHECK(ana.find(EventKind::Failed) != nullptr);
}

TEST_CASE("A lobby gathers friends, and starts them together on a free server") {
    Someone ana;
    Someone ben;
    Someone server;
    ana.service->set_name("AnaL");
    ben.service->set_name("BenL");
    ana.service->set_activity(Activity::Online);
    ben.service->set_activity(Activity::Online);
    ana.service->add_friend("BenL");
    ben.service->add_friend("AnaL");
    ana.take();
    ben.take();

    ana.service->create_lobby(LobbyDesc{.mode = "duo-lobby", .max_players = 2, .listed = true});
    ana.take();
    REQUIRE(ana.find(EventKind::LobbyChanged) != nullptr);
    const Lobby lobby = ana.find(EventKind::LobbyChanged)->lobby;
    CHECK(lobby.owner == ana.id);
    CHECK(lobby.members.size() == 1);
    // Ben sees Ana in a lobby, which he may join.
    ben.take();
    REQUIRE(ben.find(EventKind::FriendsChanged) != nullptr);
    CHECK(ben.find(EventKind::FriendsChanged)->friends.at(0).activity == Activity::InLobby);
    CHECK(ben.find(EventKind::FriendsChanged)->friends.at(0).lobby == lobby.id);

    ben.service->find_lobbies("duo-lobby");
    ben.take();
    REQUIRE(ben.find(EventKind::LobbiesFound) != nullptr);
    CHECK(ben.find(EventKind::LobbiesFound)->lobbies.size() == 1);

    ana.service->invite(ben.id);
    ben.take();
    REQUIRE(ben.find(EventKind::Invited) != nullptr);
    CHECK(ben.find(EventKind::Invited)->lobby.code == lobby.code);

    ben.service->join_lobby(lobby.code);
    ben.take();
    REQUIRE(ben.find(EventKind::LobbyChanged) != nullptr);
    CHECK(ben.find(EventKind::LobbyChanged)->lobby.members.size() == 2);

    // Not ready, then no server: both refused.
    ana.service->start_lobby();
    ana.take();
    CHECK(ana.find(EventKind::Failed) != nullptr);
    ana.service->set_ready(true);
    ben.service->set_ready(true);
    ben.service->send_lobby_message("ready when you are");
    ana.service->start_lobby();
    ana.take();
    REQUIRE(ana.find(EventKind::Failed) != nullptr);
    CHECK(ana.find(EventKind::Failed)->message.find("No server") != std::string::npos);
    REQUIRE(ana.find(EventKind::LobbyMessage) != nullptr);
    CHECK(ana.find(EventKind::LobbyMessage)->text == "ready when you are");
    CHECK(ana.find(EventKind::LobbyMessage)->from.name == "BenL");

    // Only the owner starts it.
    ben.service->start_lobby();
    ben.take();
    CHECK(ben.find(EventKind::Failed) != nullptr);

    server.service->offer_server(
        Server{.id = "s", .address = "127.0.0.1", .port = 27200, .mode = "duo-lobby"});
    ana.service->start_lobby();
    ana.take();
    ben.take();
    REQUIRE(ana.find(EventKind::MatchFound) != nullptr);
    REQUIRE(ben.find(EventKind::MatchFound) != nullptr);
    CHECK(ben.find(EventKind::MatchFound)->match.port == 27200);

    // Its players are on their way there: it isn't started again, on a server or the relay.
    ana.service->start_lobby();
    ana.service->start_lobby_on_relay("K7QX2", {});
    ana.take();
    ben.take();
    REQUIRE(ana.find(EventKind::Failed) != nullptr);
    CHECK(ana.find(EventKind::Failed)->message.find("has started") != std::string::npos);
    CHECK(ben.find(EventKind::MatchFound) == nullptr);

    // The owner leaves: Ben owns it.
    ana.service->leave_lobby();
    ana.take();
    CHECK(ana.find(EventKind::LobbyLeft) != nullptr);
    ben.take();
    REQUIRE(ben.find(EventKind::LobbyChanged) != nullptr);
    CHECK(ben.find(EventKind::LobbyChanged)->lobby.owner == ben.id);
}

TEST_CASE("A server checks who its players are, and bans them") {
    Someone server;
    Someone player;
    server.service->verify_player(7, player.token);
    server.service->verify_player(8, "someone else's");
    server.take();
    REQUIRE(server.find(EventKind::PlayerVerified) != nullptr);
    CHECK(server.find(EventKind::PlayerVerified)->ticket == 7);
    CHECK(server.find(EventKind::PlayerVerified)->from.id == player.id);
    REQUIRE(server.find(EventKind::Failed) != nullptr);
    CHECK(server.find(EventKind::Failed)->ticket == 8);

    server.service->ban(player.id, "Disconnected: invalid actions", 10.0);
    server.take();
    REQUIRE(server.find(EventKind::Banned) != nullptr);
    server.service->verify_player(9, player.token);
    server.take();
    REQUIRE(server.find(EventKind::Banned) != nullptr);
    CHECK(server.find(EventKind::Banned)->ticket == 9);
    CHECK(server.find(EventKind::Banned)->from.id == player.id);
    CHECK(server.find(EventKind::Banned)->message.find("Banned for 10 more minutes") !=
          std::string::npos);
    player.service->create_lobby(LobbyDesc{.mode = "duo"});
    player.service->find_match("duo");
    player.take();
    REQUIRE(player.find(EventKind::Failed) != nullptr);
    CHECK(player.find(EventKind::Failed)->message.find("invalid actions") != std::string::npos);
    CHECK(player.find(EventKind::LobbyChanged) == nullptr);
    CHECK(player.find(EventKind::MatchFound) == nullptr);
}

TEST_CASE("A lobby starts on the relay, and players get tickets for it") {
    constexpr std::string_view k_settings = "[online_services.local]\nrelay_secret = \"s3cret\"\n";
    Someone ana(k_settings);
    Someone ben(k_settings);
    ana.service->create_lobby(LobbyDesc{.mode = "duo-relay", .max_players = 2});
    ana.take();
    REQUIRE(ana.find(EventKind::LobbyChanged) != nullptr);
    ben.service->join_lobby(ana.find(EventKind::LobbyChanged)->lobby.code);
    ana.service->set_ready(true);
    ben.service->set_ready(true);
    const std::string key(64, 'a');
    ana.service->start_lobby_on_relay("k7qx!", key);
    ana.take();
    CHECK(ana.find(EventKind::Failed) != nullptr);
    ben.service->start_lobby_on_relay("K7QX2", key);
    ben.take();
    CHECK(ben.find(EventKind::Failed) != nullptr);
    ana.service->start_lobby_on_relay("k7qx2", key);
    ana.take();
    ben.take();
    for (const Someone* who : {&ana, &ben}) {
        REQUIRE(who->find(EventKind::MatchFound) != nullptr);
        const Match& match = who->find(EventKind::MatchFound)->match;
        CHECK(match.relay == "K7QX2");
        CHECK(match.server_key == key);
        CHECK(match.address.empty());
    }

    // Tickets: "<player>.<expiry>.<HMAC-SHA256>", as the relay checks them.
    ana.service->request_relay_ticket({}, {});
    ana.take();
    REQUIRE(ana.find(EventKind::RelayTicket) != nullptr);
    const std::string ticket = ana.find(EventKind::RelayTicket)->token;
    const std::size_t last = ticket.rfind('.');
    REQUIRE(last != std::string::npos);
    CHECK(ticket.starts_with(ana.id + "."));
    CHECK(ticket.substr(last + 1) == core::hex(core::hmac_sha256("s3cret", ticket.substr(0, last))));

    // Without a secret there is no relay; a banned player gets none.
    Someone plain;
    plain.service->request_relay_ticket({}, {});
    plain.take();
    REQUIRE(plain.find(EventKind::Failed) != nullptr);
    CHECK(plain.find(EventKind::Failed)->message.find("no relay") != std::string::npos);
    Someone server;
    server.service->ban(ben.id, "cheating", 5.0);
    ben.service->request_relay_ticket({}, {});
    ben.take();
    CHECK(ben.find(EventKind::RelayTicket) == nullptr);
    REQUIRE(ben.find(EventKind::Failed) != nullptr);
    CHECK(ben.find(EventKind::Failed)->message.find("cheating") != std::string::npos);
}

TEST_CASE("Tickets hand out the relay of a region, or the one a room is on") {
    Someone ana("[online_services.local]\nrelay_secret = \"s3cret\"\n"
                "[online_services.local.relays.europe]\nprefix = \"E\"\n"
                "address = \"relay-eu.example.com\"\nport = 27100\n"
                "[online_services.local.relays.americas]\nprefix = \"A\"\n"
                "address = \"relay-us.example.com\"\nport = 27101\n");
    const auto relay_of = [&](std::string_view region, std::string_view room) {
        ana.service->request_relay_ticket(region, room);
        ana.take();
        const Event* const ticket = ana.find(EventKind::RelayTicket);
        return ticket != nullptr ? ticket->match.address + ":" +
                                       std::to_string(ticket->match.port) + " " + ticket->text
                                 : std::string("none");
    };
    // Hosting in a region, or in the first when it has none there.
    CHECK(relay_of("europe", "") == "relay-eu.example.com:27100 europe");
    CHECK(relay_of("americas", "") == "relay-us.example.com:27101 americas");
    CHECK(relay_of("", "") == "relay-us.example.com:27101 americas");
    // Joining: the room's first letter says which relay it is on, whatever the region.
    CHECK(relay_of("americas", "E4KQ7") == "relay-eu.example.com:27100 europe");
    CHECK(relay_of("", "ZZZZZ") == "none");
    REQUIRE(ana.find(EventKind::Failed) != nullptr);
    CHECK(ana.find(EventKind::Failed)->message.find("ZZZZZ") != std::string::npos);

    // A relay needs an address and a port.
    static core::ModuleRegistry registry;
    REQUIRE(modules::register_online_services_local(registry).has_value());
    const core::Config config =
        core::Config::parse("[online_services.local.relays.x]\naddress = \"r\"\n").value();
    CHECK_FALSE(
        registry.create<OnlineService>(std::vector<std::string>{"local"}, config).has_value());
}

// Ranked play (ADR 0131) ------------------------------------------------------------------------

TEST_CASE("Glicko-2 rates as Glickman's worked example does") {
    // The paper's player, 1500 with a deviation of 200, beats a 1400 and loses to a 1550 and 1700.
    const std::vector<Game> games{
        {.opponent = {.value = 1400.0, .deviation = 30.0}, .score = 1.0},
        {.opponent = {.value = 1550.0, .deviation = 100.0}, .score = 0.0},
        {.opponent = {.value = 1700.0, .deviation = 300.0}, .score = 0.0},
    };
    const Rating after = rate(Rating{.value = 1500.0, .deviation = 200.0}, games);
    CHECK(after.value == doctest::Approx(1464.06).epsilon(0.00001));
    CHECK(after.deviation == doctest::Approx(151.52).epsilon(0.0001));
    CHECK(after.volatility == doctest::Approx(0.05999).epsilon(0.0001));
    CHECK(after.matches == 1);

    // Two new players: the winner gains what the loser loses, and both are surer.
    const std::vector<Rating> before{Rating{}, Rating{}};
    const std::vector<std::int32_t> scores{3, 1};
    const std::vector<Rating> rated = rate_match(before, scores);
    CHECK(rated[0].value == doctest::Approx(1662.311).epsilon(0.000001));
    CHECK(rated[1].value == doctest::Approx(1337.689).epsilon(0.000001));
    CHECK(rated[0].deviation == doctest::Approx(290.319).epsilon(0.000001));
    const std::vector<std::int32_t> drawn{2, 2};
    CHECK(rate_match(before, drawn)[0].value == doctest::Approx(1500.0));
}

TEST_CASE("Ranked players are paired by rating, more widely as they wait") {
    const RatingGap gap{.start = 100.0, .per_second = 25.0};
    CHECK(close_enough(gap, 1500.0, 0.0, 1590.0, 0.0));
    CHECK_FALSE(close_enough(gap, 1500.0, 0.0, 1700.0, 0.0));
    CHECK(close_enough(gap, 1500.0, 8.0, 1700.0, 4.0));
    // Both must have waited: the newcomer's gap is still narrow.
    CHECK_FALSE(close_enough(gap, 1500.0, 60.0, 1700.0, 1.0));
}

namespace {

constexpr std::string_view k_ranked =
    "[online_services.local]\nranked_modes = [\"ranked-a\", \"ranked-b\"]\n"
    "rating_gap = 100\nrating_gap_per_second = 1000\n";

} // namespace

TEST_CASE("A ranked match's server reports its result, which rates its players once") {
    Someone server(k_ranked);
    server.service->offer_server(
        Server{.id = "ranked-server-a", .address = "127.0.0.1", .port = 27301, .mode = "ranked-a"});
    Someone ana(k_ranked);
    Someone ben(k_ranked);
    Someone cid(k_ranked);

    // Alone, Ana waits; with Ben, both are handed the server, held for them, so Cid waits.
    ana.service->find_match("ranked-a");
    ana.take();
    CHECK(ana.find(EventKind::MatchFound) == nullptr);
    ben.service->find_match("ranked-a");
    cid.service->find_match("ranked-a");
    ben.take();
    ana.take();
    cid.take();
    REQUIRE(ana.find(EventKind::MatchFound) != nullptr);
    REQUIRE(ben.find(EventKind::MatchFound) != nullptr);
    CHECK(ana.find(EventKind::MatchFound)->match.port == 27301);
    CHECK(cid.find(EventKind::MatchFound) == nullptr);
    cid.service->cancel_match();
    cid.take();
    CHECK(cid.find(EventKind::Cancelled) != nullptr);
    server.service->set_server_players(2);

    // Only the match's server reports, and only for its players.
    const std::vector<Score> result{{.player = ana.id, .score = 3}, {.player = ben.id, .score = 1}};
    ana.service->report_result(result);
    ana.take();
    REQUIRE(ana.find(EventKind::Failed) != nullptr);
    const std::vector<Score> others{{.player = ana.id, .score = 3}, {.player = cid.id, .score = 1}};
    server.service->report_result(others);
    server.take();
    REQUIRE(server.find(EventKind::Failed) != nullptr);

    server.service->report_result(result);
    server.take();
    const Event* recorded = server.find(EventKind::ResultRecorded);
    REQUIRE(recorded != nullptr);
    CHECK(recorded->text == "ranked-a");
    REQUIRE(recorded->results.size() == 2);
    CHECK(recorded->results[0].player.id == ana.id);
    CHECK(recorded->results[0].before.value == doctest::Approx(1500.0));
    CHECK(recorded->results[0].after.value == doctest::Approx(1662.311).epsilon(0.000001));
    CHECK(recorded->results[1].after.value == doctest::Approx(1337.689).epsilon(0.000001));
    CHECK(recorded->results[1].player.name.starts_with("Player-"));

    // Once only; a rematch makes another, which counts from the new ratings.
    server.service->report_result(result);
    server.take();
    CHECK(server.find(EventKind::Failed) != nullptr);
    const std::vector<std::string> both{ben.id, ana.id};
    server.service->request_rematch(both);
    server.take();
    REQUIRE(server.find(EventKind::RematchReady) != nullptr);
    CHECK(server.find(EventKind::RematchReady)->text == "ranked-a");
    server.service->request_rematch(both);
    server.take();
    CHECK(server.find(EventKind::Failed) != nullptr);
    const std::vector<Score> rematch{{.player = ana.id, .score = 2},
                                     {.player = ben.id, .score = 5}};
    server.service->report_result(rematch);
    server.take();
    REQUIRE(server.find(EventKind::ResultRecorded) != nullptr);
    CHECK(server.find(EventKind::ResultRecorded)->results[0].before.value ==
          doctest::Approx(1662.311).epsilon(0.000001));
    CHECK(server.find(EventKind::ResultRecorded)->results[1].after.value >
          server.find(EventKind::ResultRecorded)->results[1].before.value);

    // Each player's history, the newest first.
    ana.service->request_match_history(10);
    ana.take();
    const Event* history = ana.find(EventKind::MatchHistory);
    REQUIRE(history != nullptr);
    REQUIRE(history->history.size() == 2);
    CHECK(history->history[0].mode == "ranked-a");
    CHECK(history->history[0].players[1].score == 5);
    CHECK(history->history[1].players[0].score == 3);
    CHECK(history->history[0].ended_ms > 0);
}

TEST_CASE("The leaderboard ranks a mode's players by rating") {
    Someone server(k_ranked);
    server.service->offer_server(
        Server{.id = "ranked-server-b", .address = "127.0.0.1", .port = 27302, .mode = "ranked-b"});
    Someone ana(k_ranked);
    Someone ben(k_ranked);
    Someone cid(k_ranked);
    ana.service->find_match("ranked-b");
    ben.service->find_match("ranked-b");
    ana.take();
    ben.take();
    REQUIRE(ben.find(EventKind::MatchFound) != nullptr);
    server.service->set_server_players(2);
    const std::vector<Score> result{{.player = ana.id, .score = 1}, {.player = ben.id, .score = 4}};
    server.service->report_result(result);
    server.take();
    REQUIRE(server.find(EventKind::ResultRecorded) != nullptr);

    ana.service->request_leaderboard("ranked-b", LeaderboardRange::Top, 10);
    ana.take();
    const Event* top = ana.find(EventKind::LeaderboardFound);
    REQUIRE(top != nullptr);
    CHECK(top->text == "ranked-b");
    REQUIRE(top->leaderboard.size() == 2);
    CHECK(top->leaderboard[0].rank == 1);
    CHECK(top->leaderboard[0].player.id == ben.id);
    CHECK(top->leaderboard[1].player.id == ana.id);
    CHECK(top->leaderboard[1].rating.matches == 1);
    ana.service->request_leaderboard("ranked-b", LeaderboardRange::AroundMe, 1);
    ana.take();
    REQUIRE(ana.find(EventKind::LeaderboardFound) != nullptr);
    REQUIRE(ana.find(EventKind::LeaderboardFound)->leaderboard.size() == 1);
    CHECK(ana.find(EventKind::LeaderboardFound)->leaderboard[0].rank == 2);
    // Before a ranked match, no one is around a player.
    cid.service->request_leaderboard("ranked-b", LeaderboardRange::AroundMe, 5);
    cid.take();
    REQUIRE(cid.find(EventKind::LeaderboardFound) != nullptr);
    CHECK(cid.find(EventKind::LeaderboardFound)->leaderboard.empty());

    // Now 320 apart, they aren't paired at once; their gap widens by 1000 a second here.
    server.service->set_server_players(0);
    ana.service->find_match("ranked-b");
    ben.service->find_match("ranked-b");
    ana.take();
    ben.take();
    CHECK(ana.find(EventKind::MatchFound) == nullptr);
    CHECK(ben.find(EventKind::MatchFound) == nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    ana.take();
    ben.take();
    CHECK(ana.find(EventKind::MatchFound) != nullptr);
    CHECK(ben.find(EventKind::MatchFound) != nullptr);
}

TEST_CASE("An unranked mode is matched at once, and has no results") {
    Someone server(k_ranked);
    server.service->offer_server(
        Server{.id = "unranked-server", .address = "127.0.0.1", .port = 27303, .mode = "casual"});
    Someone ana(k_ranked);
    ana.service->find_match("casual");
    ana.take();
    REQUIRE(ana.find(EventKind::MatchFound) != nullptr);
    const std::vector<Score> result{{.player = ana.id, .score = 1}};
    server.service->report_result(result);
    server.take();
    CHECK(server.find(EventKind::Failed) != nullptr);
}

namespace {

DataEntry entry(std::string key, std::string value, std::string version = "",
                DataKind kind = DataKind::Player, std::string player = "") {
    return DataEntry{.player = std::move(player),
                     .kind = kind,
                     .key = std::move(key),
                     .value = std::move(value),
                     .version = std::move(version)};
}

// The one event a call answers with.
Event only(OnlineService& service) {
    const std::vector<Event> events = poll(service);
    REQUIRE(events.size() == 1);
    return events.front();
}

std::string sign_in(OnlineService& service) {
    REQUIRE(service.start({}).has_value());
    service.sign_in();
    for (const Event& event : poll(service)) {
        if (event.kind == EventKind::SignedIn) {
            return event.player;
        }
    }
    return {};
}

} // namespace

TEST_CASE("A player's data is saved, loaded, changed and removed, never over an unseen copy") {
    const auto ana = make();
    const std::string id = sign_in(*ana);
    REQUIRE_FALSE(id.empty());
    CHECK(ana->player_data());
    ana->load_data(1, {});
    Event event = only(*ana);
    CHECK(event.kind == EventKind::DataLoaded);
    CHECK(event.ticket == 1);
    CHECK(event.from.id == id);
    CHECK(event.data.empty());

    const std::vector<DataEntry> first{entry("deck", "[1,2]"), entry("options", "{}")};
    ana->save_data(2, first);
    event = only(*ana);
    REQUIRE(event.kind == EventKind::DataSaved);
    REQUIRE(event.data.size() == 2);
    const std::string version = event.data[0].version;
    CHECK_FALSE(version.empty());

    // As another device would, not having seen the deck: nothing is saved, the options neither.
    const std::vector<DataEntry> blind{entry("options", "{\"a\":1}", event.data[1].version),
                                       entry("deck", "[9]")};
    ana->save_data(3, blind);
    event = only(*ana);
    REQUIRE(event.kind == EventKind::DataConflict);
    REQUIRE(event.data.size() == 1);
    CHECK(event.data[0].value == "[1,2]");
    CHECK(event.data[0].version == version);

    ana->save_data(4, std::vector{entry("deck", "", version)});
    event = only(*ana);
    CHECK(event.kind == EventKind::DataSaved);
    CHECK(event.data.at(0).version.empty());
    const std::vector<std::string> keys{"deck", "options"};
    ana->load_data(5, keys);
    event = only(*ana);
    REQUIRE(event.data.size() == 1);
    CHECK(event.data[0].key == "options");
    CHECK(event.data[0].value == "{}");
}

TEST_CASE("Only a server gives players data, to several at once or to none") {
    const auto ana = make();
    const auto ben = make();
    const auto server = make();
    const std::string ana_id = sign_in(*ana);
    const std::string ben_id = sign_in(*ben);
    ana->save_data(1, std::vector{entry("coins", "999", "", DataKind::Server)});
    CHECK(only(*ana).kind == EventKind::Failed);

    server->save_player_data(2, std::vector{entry("coins", "5", "", DataKind::Server, ana_id),
                                            entry("coins", "7", "", DataKind::Server, ben_id)});
    Event event = only(*server);
    REQUIRE(event.kind == EventKind::DataSaved);
    const std::string ana_version = event.data.at(0).version;
    ben->load_data(3, {});
    event = only(*ben);
    REQUIRE(event.data.size() == 1);
    CHECK(event.data[0].kind == DataKind::Server);
    CHECK(event.data[0].value == "7");

    // One out of date holds back the other.
    server->save_player_data(
        4, std::vector{entry("coins", "10", ana_version, DataKind::Server, ana_id),
                       entry("coins", "14", "old", DataKind::Server, ben_id)});
    event = only(*server);
    CHECK(event.kind == EventKind::DataConflict);
    REQUIRE(event.data.size() == 1);
    CHECK(event.data[0].player == ben_id);
    server->load_player_data(5, ana_id, {});
    event = only(*server);
    CHECK(event.from.id == ana_id);
    CHECK(event.data.at(0).value == "5");

    server->save_player_data(6, std::vector{entry("coins", "1", "", DataKind::Server, "nobody")});
    CHECK(only(*server).kind == EventKind::Failed);
    server->save_player_data(7, std::vector{entry("deck", "1", "", DataKind::Player, ana_id)});
    CHECK(only(*server).kind == EventKind::Failed);
}

TEST_CASE("A player's data has limits") {
    const auto ana = make();
    REQUIRE_FALSE(sign_in(*ana).empty());
    for (std::size_t i = 0; i < k_most_data_entries; ++i) {
        ana->save_data(1, std::vector{entry("key" + std::to_string(i), "x")});
        CHECK(only(*ana).kind == EventKind::DataSaved);
    }
    ana->save_data(1, std::vector{entry("one_more", "x")});
    CHECK(only(*ana).kind == EventKind::Failed);

    const auto problem = [](DataEntry one) {
        return !data_problem(std::vector{std::move(one)}, false).empty();
    };
    CHECK_FALSE(problem(entry("a.b-c_1", "caf\u00e9 \U0001F0A1")));
    CHECK_FALSE(problem(entry("a", std::string(k_longest_data_value, 'x'))));
    CHECK(problem(entry("a", std::string(k_longest_data_value + 1, 'x'))));
    CHECK(problem(entry("", "x")));
    CHECK(problem(entry("a b", "x")));
    CHECK(problem(entry(std::string(65, 'a'), "x")));
    CHECK(problem(entry("a", std::string("a\0b", 3))));
    CHECK(problem(entry("a", "\xC3")));
    CHECK(problem(entry("a", "\xC0\xAF")));
    CHECK(problem(entry("a", "\xED\xA0\x80")));
    CHECK(problem(entry("a", "\xF4\x90\x80\x80")));
    CHECK_FALSE(data_problem({}, false).empty());
    CHECK_FALSE(data_problem(std::vector(9, entry("a", "x")), false).empty());
    CHECK_FALSE(data_problem(std::vector(2, entry("a", "x")), false).empty());
    std::vector<DataEntry> large;
    for (int i = 0; i < 5; ++i) {
        large.push_back(entry("k" + std::to_string(i), std::string(k_longest_data_value, 'x')));
    }
    CHECK_FALSE(data_problem(large, false).empty());
    large.pop_back();
    CHECK(data_problem(large, false).empty());
}

namespace {

// The last event of `kind` at the next poll; fails the test when there is none.
Event the(OnlineService& service, EventKind kind) {
    for (const Event& event : poll(service)) {
        if (event.kind == kind) {
            return event;
        }
    }
    FAIL("no such event");
    return {};
}

std::unique_ptr<OnlineService> device(Files& files, const std::string& name) {
    auto service = make();
    REQUIRE(service->start({.files = files.user_files(), .device_file = name}).has_value());
    return service;
}

player_account::Proof proof_of(std::string name) {
    return {.account = "test", .token = std::move(name)};
}

} // namespace

TEST_CASE("A recovery code finds the player on another device, for good") {
    Files files;
    const auto old_phone = device(files, "code-old.txt");
    old_phone->sign_in();
    const std::string player = the(*old_phone, EventKind::SignedIn).player;
    old_phone->request_accounts();
    CHECK_FALSE(the(*old_phone, EventKind::AccountsFound).accounts.recoverable());
    old_phone->request_recovery_code();
    const std::string code = the(*old_phone, EventKind::RecoveryCode).text;
    CHECK(code.size() == 19);
    old_phone->request_accounts();
    CHECK(the(*old_phone, EventKind::AccountsFound).accounts.recovery_code);

    {
        const auto new_phone = device(files, "code-new.txt");
        new_phone->sign_in();
        CHECK(the(*new_phone, EventKind::SignedIn).player != player);
        const std::string before = files.stored["code-new.txt"];
        for (const char* wrong : {"", "-- --", "AAAA-AAAA-AAAA-AAAA"}) {
            new_phone->sign_in_with_code(wrong);
            CHECK(the(*new_phone, EventKind::NoSuchPlayer).text.empty());
        }
        CHECK(files.stored["code-new.txt"] == before);
        std::string typed = " " + code;
        for (char& c : typed) {
            c = c == '-' ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        new_phone->sign_in_with_code(typed);
        CHECK(the(*new_phone, EventKind::SignedIn).player == player);
        CHECK(files.stored["code-new.txt"] != before);
    }
    const auto next_day = device(files, "code-new.txt");
    next_day->sign_in();
    CHECK(the(*next_day, EventKind::SignedIn).player == player);

    // A new code ends the one before.
    next_day->request_recovery_code();
    const std::string newer = the(*next_day, EventKind::RecoveryCode).text;
    const auto third = device(files, "code-third.txt");
    third->sign_in_with_code(code);
    CHECK(the(*third, EventKind::NoSuchPlayer).kind == EventKind::NoSuchPlayer);
    third->sign_in_with_code(newer);
    CHECK(the(*third, EventKind::SignedIn).player == player);
}

TEST_CASE("A store account is one player's, and finds them") {
    Files files;
    const auto ana = device(files, "link-ana.txt");
    const auto ben = device(files, "link-ben.txt");
    ana->sign_in();
    const std::string player = the(*ana, EventKind::SignedIn).player;
    ben->sign_in_with(proof_of("link-ana"));
    CHECK(the(*ben, EventKind::NoSuchPlayer).text == "test");
    ana->link_account(proof_of("link-ana"));
    CHECK(the(*ana, EventKind::AccountLinked).text == "test");
    ben->link_account(proof_of("link-ana"));
    CHECK(the(*ben, EventKind::AccountInUse).text == "test");
    ana->request_accounts();
    CHECK(the(*ana, EventKind::AccountsFound).accounts.accounts ==
          std::vector<std::string>{"test"});

    // Switching leaves the lobby the player before was in.
    ben->create_lobby({.mode = "duo"});
    (void)the(*ben, EventKind::LobbyChanged);
    ben->sign_in_with(proof_of("link-ana"));
    const std::vector<Event> events = poll(*ben);
    CHECK(
        std::ranges::any_of(events, [](const Event& e) { return e.kind == EventKind::LobbyLeft; }));
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().kind == EventKind::SignedIn);
    CHECK(events.back().player == player);

    ana->unlink_account("test");
    CHECK(the(*ana, EventKind::AccountUnlinked).text == "test");
    const auto third = device(files, "link-third.txt");
    third->sign_in_with(proof_of("link-ana"));
    CHECK(the(*third, EventKind::NoSuchPlayer).text == "test");
    third->sign_in_with(player_account::Proof{});
    CHECK(the(*third, EventKind::Failed).kind == EventKind::Failed);
}

TEST_CASE("A deleted player is gone, and no new one is made until asked") {
    Files files;
    const auto ana = device(files, "delete-ana.txt");
    const auto ben = device(files, "delete-ben.txt");
    const auto tablet = device(files, "delete-tablet.txt");
    for (const auto& [service, name] :
         {std::pair{ana.get(), "DeleteAna"}, std::pair{ben.get(), "DeleteBen"}}) {
        service->set_name(name);
        service->set_activity(Activity::Online);
        (void)the(*service, EventKind::NameSet);
    }
    ana->add_friend("DeleteBen");
    ben->add_friend("DeleteAna");
    CHECK(the(*ben, EventKind::FriendsChanged).friends.size() == 1);
    ana->request_recovery_code();
    const std::string code = the(*ana, EventKind::RecoveryCode).text;
    tablet->sign_in_with_code(code);
    const std::string player = the(*tablet, EventKind::SignedIn).player;

    ana->delete_player();
    CHECK(the(*ana, EventKind::PlayerDeleted).kind == EventKind::PlayerDeleted);
    CHECK(the(*ben, EventKind::FriendsChanged).friends.empty());
    ana->set_activity(Activity::Online);
    CHECK(poll(*ana).empty());
    const auto other = device(files, "delete-other.txt");
    other->sign_in_with_code(code);
    CHECK(the(*other, EventKind::NoSuchPlayer).text.empty());
    ben->set_name("DeleteAna");
    CHECK(the(*ben, EventKind::NameSet).player_name == "DeleteAna");
    ana->sign_in();
    CHECK(the(*ana, EventKind::SignedIn).player != player);
    // Their other device finds out when it next asks for anything.
    tablet->request_accounts();
    CHECK(the(*tablet, EventKind::SignedIn).player != player);
}

TEST_CASE("A banned player isn't reached by their code") {
    Files files;
    const auto ana = device(files, "ban-ana.txt");
    ana->sign_in();
    const std::string player = the(*ana, EventKind::SignedIn).player;
    ana->request_recovery_code();
    const std::string code = the(*ana, EventKind::RecoveryCode).text;
    const auto server = device(files, "ban-server.txt");
    server->ban(player, "testing", 5);
    const auto other = device(files, "ban-other.txt");
    other->sign_in_with_code(code);
    CHECK(the(*other, EventKind::Failed).message.find("Banned") != std::string::npos);
}
