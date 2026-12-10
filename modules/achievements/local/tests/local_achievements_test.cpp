#include "dream/achievements/achievements.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_achievements_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::achievements;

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

std::unique_ptr<AchievementService>
start(Folder& folder,
      std::string_view config_text = "[achievements.local]\nids = [\"first\", \"steps\"]") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_achievements_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<AchievementService>(std::vector<std::string>{"local"}, config);
    REQUIRE(created.has_value());
    std::unique_ptr<AchievementService> service = std::move(created.value().instance);
    REQUIRE(service->start(folder.user_files()).has_value());
    return service;
}

std::vector<Event> poll(AchievementService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Local achievements list those the configuration names, none unlocked at first") {
    Folder folder;
    const auto service = start(folder);
    CHECK(service->available());
    service->request_list();
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Listed);
    REQUIRE(events[0].list.size() == 2);
    CHECK(events[0].list[0].id == "first");
    CHECK_FALSE(events[0].list[0].unlocked);
    CHECK(events[0].list[1].progress == 0.0);
}

TEST_CASE("Local achievements answer at the next poll, not at once") {
    Folder folder;
    const auto service = start(folder);
    service->unlock("first");
    std::vector<Event> events;
    service->poll(events);
    CHECK(events.size() == 1);
    service->poll(events);
    CHECK(events.size() == 1);
}

TEST_CASE("Local achievements unlock, keep progress, and never go back") {
    Folder folder;
    const auto service = start(folder);
    service->unlock("first");
    service->set_progress("steps", 0.5);
    service->set_progress("steps", 0.25);
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 3);
    CHECK(events[0].kind == EventKind::Unlocked);
    CHECK(events[0].id == "first");
    CHECK(events[1].kind == EventKind::Progressed);
    CHECK(events[1].progress == 0.5);
    CHECK(events[2].kind == EventKind::Progressed);
    CHECK(events[2].progress == 0.5);

    service->set_progress("steps", 1.0);
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Unlocked);
    CHECK(events[0].id == "steps");
}

TEST_CASE("Local achievements are kept between runs") {
    Folder folder;
    {
        const auto first_run = start(folder);
        first_run->unlock("first");
        first_run->set_progress("steps", 0.75);
    }
    const auto second_run = start(folder);
    second_run->request_list();
    const std::vector<Event> events = poll(*second_run);
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].list.size() == 2);
    CHECK(events[0].list[0].unlocked);
    CHECK_FALSE(events[0].list[1].unlocked);
    CHECK(events[0].list[1].progress == 0.75);
}

TEST_CASE("Local achievements refuse names the configuration doesn't list") {
    Folder folder;
    const auto service = start(folder);
    service->unlock("missing");
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].id == "missing");
    CHECK(folder.files.empty());
}

TEST_CASE("Local achievements report a failed save, and keep what they had") {
    Folder folder;
    const auto service = start(folder);
    folder.fail_writes = true;
    service->unlock("first");
    service->request_list();
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].message == "The disk is full");
    CHECK_FALSE(events[1].list[0].unlocked);
}

TEST_CASE("Local achievements skip saved lines that don't read or aren't listed any more") {
    Folder folder;
    folder.files["achievements_local.txt"] = "first 1\nold 1\nsteps lots\nbroken\n";
    const auto service = start(folder);
    service->request_list();
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].list[0].unlocked);
    CHECK(events[0].list[1].progress == 0.0);
}

TEST_CASE("Local achievements refuse names with spaces") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_achievements_local(registry).has_value());
    const core::Config config =
        core::Config::parse("[achievements.local]\nids = [\"two words\"]").value();
    CHECK_FALSE(
        registry.create<AchievementService>(std::vector<std::string>{"local"}, config).has_value());
}
