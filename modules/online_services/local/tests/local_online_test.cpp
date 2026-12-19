#include "dream/core/config.h"
#include "dream/core/sha256.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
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
