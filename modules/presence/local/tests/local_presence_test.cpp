#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/presence/presence.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_presence_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::presence;

namespace {

// A user folder in memory.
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

core::Result<std::unique_ptr<PresenceService>> create(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_presence_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<PresenceService>(std::vector<std::string>{"local"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::unique_ptr<PresenceService> start(Folder& folder, std::string_view config_text = "") {
    auto created = create(config_text);
    REQUIRE(created.has_value());
    std::unique_ptr<PresenceService> service = std::move(created).value();
    REQUIRE(service->start(folder.user_files()).has_value());
    return service;
}

std::vector<Event> poll(PresenceService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Local presence shows a status at the next poll, and keeps it in the user folder") {
    Folder folder;
    const auto service = start(folder);
    CHECK(service->available());
    service->set_status(Status{.details = "In level 3",
                               .state = "2 lives\nleft",
                               .started_at = 1'800'000'000,
                               .party_size = 2,
                               .party_max = 4});
    CHECK(folder.files.empty());
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Shown);
    CHECK(events[0].status.details == "In level 3");
    CHECK(events[0].status.party_max == 4);
    CHECK(folder.files["presence_local.txt"] == "In level 3\n2 lives left\n1800000000\n2/4\n");
    CHECK(poll(*service).empty());
}

TEST_CASE("Local presence sends the last status set between polls, once") {
    Folder folder;
    const auto service = start(folder);
    service->set_status(Status{.details = "In the menu"});
    service->set_status(Status{.details = "In level 1"});
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].status.details == "In level 1");

    service->set_status(Status{.details = "In level 2"});
    service->clear();
    events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Cleared);
    CHECK(folder.files["presence_local.txt"].empty());
}

TEST_CASE("Local presence reports a failed update") {
    Folder folder;
    const auto service = start(folder);
    folder.fail_writes = true;
    service->set_status(Status{.details = "In level 1"});
    std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].message == "The disk is full");

    Folder other;
    const auto failing = start(other, "[presence.local]\nfail = true");
    failing->clear();
    events = poll(*failing);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(other.files.empty());
}

TEST_CASE("Local presence refuses a configuration it can't read") {
    CHECK_FALSE(create("[presence.local]\nfail = \"yes\"").has_value());
}
