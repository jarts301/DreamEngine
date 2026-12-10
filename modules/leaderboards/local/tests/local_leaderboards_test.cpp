#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/leaderboards/leaderboards.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_leaderboards_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::leaderboards;

namespace {

// A user folder in memory, shared by the services a test starts, as runs of a game share one.
struct Folder {
    std::map<std::string, std::string, std::less<>> files;
    bool fail_writes = false;

    core::UserFiles user_files() {
        return core::UserFiles{
            .read = [this](std::string_view path) -> core::Result<std::string> {
                const auto found = files.find(path);
                if (found == files.end()) {
                    return core::Error{core::ErrorCode::NotFound, "No such file"};
                }
                return found->second;
            },
            .write = [this](std::string_view path, std::string_view text) -> core::Result<void> {
                if (fail_writes) {
                    return core::Error{core::ErrorCode::IoError, "The disk is full"};
                }
                files[std::string(path)] = std::string(text);
                return {};
            }};
    }
};

constexpr std::string_view k_config = R"(
[leaderboards.local]
player = "You"

[leaderboards.local.boards.distance]
others = ["Ana 500", "Bo 300", "Cy 100", "Di 50"]

[leaderboards.local.boards.time]
order = "lowest"
others = ["Ana Maria 40"]
)";

core::Result<std::unique_ptr<LeaderboardService>> create(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_leaderboards_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<LeaderboardService>(std::vector<std::string>{"local"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::unique_ptr<LeaderboardService> start(Folder& folder) {
    auto created = create(k_config);
    REQUIRE(created.has_value());
    std::unique_ptr<LeaderboardService> service = std::move(created).value();
    REQUIRE(service->start(folder.user_files()).has_value());
    return service;
}

std::vector<Event> poll(LeaderboardService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Local leaderboards list the others' scores, best first, before the player has one") {
    Folder folder;
    const auto service = start(folder);
    CHECK(service->available());
    service->request_scores("distance", Range::Top, 3);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Scores);
    CHECK(events[0].board == "distance");
    CHECK_FALSE(events[0].player.has_value());
    REQUIRE(events[0].entries.size() == 3);
    CHECK(events[0].entries[0].player == "Ana");
    CHECK(events[0].entries[0].rank == 1);
    CHECK(events[0].entries[2].score == 100);
    CHECK(events[0].entries[2].rank == 3);
}

TEST_CASE("Local leaderboards answer at the next poll, not at once") {
    Folder folder;
    const auto service = start(folder);
    service->submit("distance", 10);
    std::vector<Event> events;
    service->poll(events);
    CHECK(events.size() == 1);
    service->poll(events);
    CHECK(events.size() == 1);
}

TEST_CASE("Local leaderboards keep the player's best score and rank it among the others") {
    Folder folder;
    const auto service = start(folder);
    service->submit("distance", 200);
    service->submit("distance", 150);
    service->submit("distance", 400);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 3);
    CHECK(events[0].kind == EventKind::Submitted);
    REQUIRE(events[0].player.has_value());
    CHECK(events[0].player->player == "You");
    CHECK(events[0].player->score == 200);
    CHECK(events[0].player->rank == 3);
    CHECK(events[0].player->is_player);
    CHECK(events[1].player->score == 200);
    CHECK(events[2].player->score == 400);
    CHECK(events[2].player->rank == 2);
}

TEST_CASE("Local leaderboards rank low scores first on a board that asks for it") {
    Folder folder;
    const auto service = start(folder);
    service->submit("time", 45);
    service->submit("time", 60);
    service->submit("time", 30);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 3);
    CHECK(events[0].player->rank == 2);
    CHECK(events[1].player->score == 45);
    CHECK(events[2].player->score == 30);
    CHECK(events[2].player->rank == 1);
}

TEST_CASE("Local leaderboards rank equal scores in the order they got there") {
    Folder folder;
    const auto service = start(folder);
    service->submit("distance", 300);
    service->request_scores("distance", Range::Top, 10);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    REQUIRE(events[1].entries.size() == 5);
    CHECK(events[1].entries[1].player == "Bo");
    CHECK(events[1].entries[2].player == "You");
    CHECK(events[1].entries[2].rank == 3);
}

TEST_CASE("Local leaderboards give the entries around the player, kept within the board") {
    Folder folder;
    const auto service = start(folder);
    service->submit("distance", 200);
    service->request_scores("distance", Range::AroundPlayer, 3);
    service->request_scores("distance", Range::AroundPlayer, 1);
    service->submit("distance", 1000);
    service->request_scores("distance", Range::AroundPlayer, 3);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 5);
    // Bo 300, You 200, Cy 100.
    REQUIRE(events[1].entries.size() == 3);
    CHECK(events[1].entries[0].player == "Bo");
    CHECK(events[1].entries[1].is_player);
    CHECK(events[1].entries[2].rank == 4);
    REQUIRE(events[2].entries.size() == 1);
    CHECK(events[2].entries[0].is_player);
    // First on the board, so the window starts there: You, Ana, Bo.
    REQUIRE(events[4].entries.size() == 3);
    CHECK(events[4].entries[0].is_player);
    CHECK(events[4].entries[2].player == "Bo");
}

TEST_CASE("Local leaderboards give the top around a player without a score") {
    Folder folder;
    const auto service = start(folder);
    service->request_scores("distance", Range::AroundPlayer, 2);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].entries.size() == 2);
    CHECK(events[0].entries[0].player == "Ana");
}

TEST_CASE("Local leaderboards are kept between runs") {
    Folder folder;
    {
        const auto first_run = start(folder);
        first_run->submit("distance", 250);
        first_run->submit("time", 35);
    }
    const auto second_run = start(folder);
    second_run->request_scores("time", Range::Top, 5);
    second_run->submit("distance", 10);
    const std::vector<Event> events = poll(*second_run);
    REQUIRE(events.size() == 2);
    REQUIRE(events[0].player.has_value());
    CHECK(events[0].player->score == 35);
    CHECK(events[0].entries[0].is_player);
    CHECK(events[0].entries[1].player == "Ana Maria");
    CHECK(events[1].player->score == 250);
}

TEST_CASE("Local leaderboards refuse boards the configuration doesn't list") {
    Folder folder;
    const auto service = start(folder);
    service->submit("missing", 1);
    service->request_scores("missing", Range::Top, 1);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].board == "missing");
    CHECK(events[1].kind == EventKind::Failed);
    CHECK(folder.files.empty());
}

TEST_CASE("Local leaderboards report a failed save, and keep what they had") {
    Folder folder;
    const auto service = start(folder);
    service->submit("distance", 200);
    folder.fail_writes = true;
    service->submit("distance", 400);
    service->submit("time", 20);
    service->request_scores("distance", Range::Top, 0);
    service->request_scores("time", Range::Top, 0);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 5);
    CHECK(events[1].kind == EventKind::Failed);
    CHECK(events[1].message == "The disk is full");
    CHECK(events[2].kind == EventKind::Failed);
    CHECK(events[3].player->score == 200);
    CHECK(events[3].entries.empty());
    CHECK_FALSE(events[4].player.has_value());
}

TEST_CASE("Local leaderboards skip saved lines that don't read or aren't listed any more") {
    Folder folder;
    folder.files["leaderboards_local.txt"] = "distance 70\nold 5\ntime fast\nbroken\n";
    const auto service = start(folder);
    service->request_scores("distance", Range::Top, 10);
    service->request_scores("time", Range::Top, 10);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].player->score == 70);
    CHECK(events[0].player->rank == 4);
    CHECK_FALSE(events[1].player.has_value());
}

TEST_CASE("Local leaderboards refuse a configuration they can't read") {
    CHECK_FALSE(create("[leaderboards.local.boards.a]\norder = \"sideways\"").has_value());
    CHECK_FALSE(create("[leaderboards.local.boards.a]\nothers = [\"Ana\"]").has_value());
    CHECK_FALSE(create("[leaderboards.local.boards.a]\nothers = [\"Ana lots\"]").has_value());
    CHECK_FALSE(create("[leaderboards.local]\nplayer = 3").has_value());
    CHECK(create("[leaderboards.local.boards.a]\nothers = [\"Ana -5\"]").has_value());
}
