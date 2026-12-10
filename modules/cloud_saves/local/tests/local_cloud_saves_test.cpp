#include "dream/cloud_saves/cloud_saves.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <format>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_cloud_saves_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::cloud_saves;

namespace {

// A user folder in memory, shared by the services a test starts, as a cloud is shared by devices.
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

core::Result<std::unique_ptr<CloudSaveService>> create(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_cloud_saves_local(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    auto created = registry.create<CloudSaveService>(std::vector<std::string>{"local"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::unique_ptr<CloudSaveService> start(Folder& folder, std::string_view device = "") {
    auto created =
        create(device.empty() ? "" : std::format("[cloud_saves.local]\ndevice = \"{}\"", device));
    REQUIRE(created.has_value());
    std::unique_ptr<CloudSaveService> service = std::move(created).value();
    REQUIRE(service->start(folder.user_files()).has_value());
    return service;
}

std::vector<Event> poll(CloudSaveService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Local cloud saves start empty") {
    Folder folder;
    const auto service = start(folder);
    CHECK(service->available());
    service->request_list();
    service->load("slot1");
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Listed);
    CHECK(events[0].slots.empty());
    CHECK(events[1].kind == EventKind::Missing);
    CHECK(events[1].slot == "slot1");
}

TEST_CASE("Local cloud saves answer at the next poll, not at once") {
    Folder folder;
    const auto service = start(folder);
    service->save("slot1", "data", "");
    std::vector<Event> events;
    service->poll(events);
    CHECK(events.size() == 1);
    service->poll(events);
    CHECK(events.size() == 1);
}

TEST_CASE("Local cloud saves save, list and load slots, bytes and all") {
    Folder folder;
    const auto service = start(folder);
    const std::string data("level=3\n\0\xff", 10);
    service->save("slot1", data, "Level 3\nin the woods");
    service->save("autosave", "x", "");
    service->request_list();
    service->load("slot1");
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 4);
    CHECK(events[0].kind == EventKind::Saved);
    CHECK(events[0].info.name == "slot1");
    CHECK(events[0].info.size == 10);
    CHECK(events[0].info.description == "Level 3 in the woods");
    CHECK(events[0].info.saved_at > 1'700'000'000);
    REQUIRE(events[2].slots.size() == 2);
    CHECK(events[2].slots[0].name == "autosave");
    CHECK(events[2].slots[1].description == "Level 3 in the woods");
    CHECK(events[3].kind == EventKind::Loaded);
    CHECK(events[3].data == data);
    CHECK(events[3].info.size == 10);
}

TEST_CASE("Local cloud saves are kept between runs, and a device saves over its own") {
    Folder folder;
    {
        const auto first_run = start(folder);
        first_run->save("slot1", "one", "First");
    }
    const auto second_run = start(folder);
    second_run->save("slot1", "two", "Second");
    second_run->load("slot1");
    const std::vector<Event> events = poll(*second_run);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Saved);
    CHECK(events[1].data == "two");
    CHECK(events[1].info.description == "Second");
}

TEST_CASE("Local cloud saves report a conflict when another device saved since") {
    Folder folder;
    const auto laptop = start(folder, "laptop");
    const auto phone = start(folder, "phone");
    laptop->save("slot1", "laptop 1", "Laptop");
    CHECK(poll(*laptop)[0].kind == EventKind::Saved);

    // The phone never loaded the laptop's save, so saving over it is a conflict.
    phone->save("slot1", "phone 1", "Phone");
    std::vector<Event> events = poll(*phone);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Conflict);
    CHECK(events[0].slot == "slot1");
    CHECK(events[0].data == "laptop 1");
    CHECK(events[0].info.description == "Laptop");

    // Keeping its own replaces the laptop's, which the laptop then hasn't seen.
    phone->resolve("slot1", Keep::Mine);
    events = poll(*phone);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Saved);
    CHECK(events[0].info.description == "Phone");

    laptop->save("slot1", "laptop 2", "Laptop again");
    events = poll(*laptop);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Conflict);
    CHECK(events[0].data == "phone 1");

    // Keeping theirs loads the phone's, after which saving is no conflict.
    laptop->resolve("slot1", Keep::Theirs);
    laptop->save("slot1", "laptop 3", "Laptop at last");
    laptop->load("slot1");
    events = poll(*laptop);
    REQUIRE(events.size() == 3);
    CHECK(events[0].kind == EventKind::Loaded);
    CHECK(events[0].data == "phone 1");
    CHECK(events[1].kind == EventKind::Saved);
    CHECK(events[2].data == "laptop 3");
}

TEST_CASE("Local cloud saves don't conflict once a device has loaded the other's save") {
    Folder folder;
    const auto laptop = start(folder, "laptop");
    const auto phone = start(folder, "phone");
    laptop->save("slot1", "laptop", "");
    phone->load("slot1");
    phone->save("slot1", "phone", "");
    const std::vector<Event> events = poll(*phone);
    REQUIRE(events.size() == 2);
    CHECK(events[0].data == "laptop");
    CHECK(events[1].kind == EventKind::Saved);
}

TEST_CASE("Local cloud saves refuse to resolve a slot without a conflict") {
    Folder folder;
    const auto service = start(folder);
    service->resolve("slot1", Keep::Mine);
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
    CHECK(events[0].slot == "slot1");
}

TEST_CASE("Local cloud saves remove slots, also from other devices' view") {
    Folder folder;
    const auto laptop = start(folder, "laptop");
    const auto phone = start(folder, "phone");
    laptop->save("slot1", "laptop", "");
    laptop->remove("slot1");
    laptop->remove("never_saved");
    phone->load("slot1");
    phone->save("slot1", "phone", "");
    std::vector<Event> events = poll(*laptop);
    REQUIRE(events.size() == 3);
    CHECK(events[1].kind == EventKind::Removed);
    CHECK(events[2].kind == EventKind::Removed);
    events = poll(*phone);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::Missing);
    CHECK(events[1].kind == EventKind::Saved);
}

TEST_CASE("Local cloud saves empty the data of versions they replace") {
    Folder folder;
    const auto service = start(folder);
    service->save("slot1", "first", "");
    service->save("slot1", "second", "");
    CHECK(folder.files["cloud_saves_local_slot1_1.bin"].empty());
    CHECK(folder.files["cloud_saves_local_slot1_2.bin"] == "second");
}

TEST_CASE("Local cloud saves refuse slot names that aren't safe as file names") {
    Folder folder;
    const auto service = start(folder);
    service->save("../slot", "x", "");
    service->load("two words");
    service->remove("");
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 3);
    for (const Event& event : events) {
        CHECK(event.kind == EventKind::Failed);
    }
    CHECK(folder.files.empty());
}

TEST_CASE("Local cloud saves report a failed save, and keep what the cloud had") {
    Folder folder;
    const auto service = start(folder);
    service->save("slot1", "kept", "");
    folder.fail_writes = true;
    service->save("slot1", "lost", "");
    folder.fail_writes = false;
    service->load("slot1");
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 3);
    CHECK(events[1].kind == EventKind::Failed);
    CHECK(events[1].message == "The disk is full");
    CHECK(events[2].data == "kept");
}

TEST_CASE("Local cloud saves skip index lines that don't read, and know a slot named next") {
    Folder folder;
    folder.files["cloud_saves_local.txt"] =
        "next 9\nnext 4 100 3 Named next\nbroken\nbad/name 5 100 1 x\nslot1 x 100 1 x\n";
    folder.files["cloud_saves_local_next_4.bin"] = "abc";
    const auto service = start(folder);
    service->request_list();
    service->load("next");
    service->save("other", "x", "");
    const std::vector<Event> events = poll(*service);
    REQUIRE(events.size() == 3);
    REQUIRE(events[0].slots.size() == 1);
    CHECK(events[0].slots[0].name == "next");
    CHECK(events[0].slots[0].description == "Named next");
    CHECK(events[1].data == "abc");
    CHECK(folder.files.contains("cloud_saves_local_other_9.bin"));
}

TEST_CASE("Local cloud saves refuse a device name that isn't safe as a file name") {
    CHECK_FALSE(create("[cloud_saves.local]\ndevice = \"my phone\"").has_value());
    CHECK_FALSE(create("[cloud_saves.local]\ndevice = 3").has_value());
}
