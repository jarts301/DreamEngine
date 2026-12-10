#include "dream/runtime/app.h"
#include "dream/runtime/cloud_saves.h"
#include "dream/runtime/saves.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

const core::Config k_config = core::Config::parse("").value();

// Saves in memory, shared with the test, which can mark the next read as from a backup.
struct Stored {
    std::map<std::string, save_storage::Save, std::less<>> saves;
    bool next_from_backup = false;
};

class FakeStorage final : public save_storage::SaveStorage {
public:
    explicit FakeStorage(Stored& stored) : m_stored(stored) {}

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }
    core::Result<void> write(std::string_view slot, std::uint32_t version, std::string_view data,
                             std::string_view description) override {
        m_stored.saves[std::string(slot)] = save_storage::Save{
            .info = {.version = version, .description = std::string(description)},
            .data = std::string(data)};
        return {};
    }
    core::Result<save_storage::Save> read(std::string_view slot) const override {
        const auto found = m_stored.saves.find(slot);
        if (found == m_stored.saves.end()) {
            return core::Error{core::ErrorCode::NotFound, "Nothing saved"};
        }
        save_storage::Save save = found->second;
        save.from_backup = m_stored.next_from_backup;
        return save;
    }
    core::Result<void> remove(std::string_view slot) override {
        m_stored.saves.erase(std::string(slot));
        return {};
    }

private:
    Stored& m_stored;
};

// A cloud in memory, answering at the next poll.
class FakeCloud final : public cloud_saves::CloudSaveService {
public:
    explicit FakeCloud(std::map<std::string, std::string, std::less<>>& slots) : m_slots(slots) {}

    bool available() const override {
        return true;
    }
    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }
    void request_list() override {}
    void load(std::string_view slot) override {
        const auto found = m_slots.find(slot);
        if (found == m_slots.end()) {
            m_events.push_back(cloud_saves::Event{.kind = cloud_saves::EventKind::Missing,
                                                  .slot = std::string(slot)});
            return;
        }
        m_events.push_back(cloud_saves::Event{.kind = cloud_saves::EventKind::Loaded,
                                              .slot = std::string(slot),
                                              .info = {.description = "From the cloud"},
                                              .data = found->second});
    }
    void save(std::string_view slot, std::string_view data,
              std::string_view /*description*/) override {
        m_slots[std::string(slot)] = std::string(data);
        m_events.push_back(
            cloud_saves::Event{.kind = cloud_saves::EventKind::Saved, .slot = std::string(slot)});
    }
    void resolve(std::string_view /*slot*/, cloud_saves::Keep /*keep*/) override {}
    void remove(std::string_view /*slot*/) override {}
    void poll(std::vector<cloud_saves::Event>& events) override {
        events.insert(events.end(), m_events.begin(), m_events.end());
        m_events.clear();
    }

private:
    std::map<std::string, std::string, std::less<>>& m_slots;
    std::vector<cloud_saves::Event> m_events;
};

// Version 1 held "count N"; version 2 "runs=N"; version 3 adds a line "best=0".
void add_migrations(Saves& saves) {
    saves.add_migration(1, [](std::string& data) -> core::Result<void> {
        if (!data.starts_with("count ")) {
            return core::Error{core::ErrorCode::ParseError, "Not a version 1 save"};
        }
        data = "runs=" + data.substr(6);
        return {};
    });
    saves.add_migration(2, [](std::string& data) -> core::Result<void> {
        data += "\nbest=0";
        return {};
    });
}

} // namespace

TEST_CASE("Saves need a save_storage module") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Saves saves;
    const core::Result<void> initialized = saves.initialize(app, 1);
    REQUIRE_FALSE(initialized.has_value());
    CHECK(initialized.error().code == core::ErrorCode::NotFound);
    CHECK_FALSE(saves.save("slot1", "x").has_value());
    CHECK_FALSE(saves.load("slot1").has_value());
}

TEST_CASE("Saves keep data in the current version, and load it unchanged") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Stored stored;
    Saves saves;
    REQUIRE(saves.initialize(app, 3, std::make_unique<FakeStorage>(stored)).has_value());
    CHECK_FALSE(saves.initialize(app, 0, std::make_unique<FakeStorage>(stored)).has_value());
    REQUIRE(saves.save("slot1", "runs=4\nbest=9", "Run 4").has_value());
    CHECK(stored.saves["slot1"].info.version == 3);
    const core::Result<LoadedSave> loaded = saves.load("slot1");
    REQUIRE(loaded.has_value());
    CHECK(loaded.value().data == "runs=4\nbest=9");
    CHECK(loaded.value().info.description == "Run 4");
    CHECK(loaded.value().migrated_from == 0);
    CHECK_FALSE(loaded.value().from_backup);
    CHECK(saves.load("other").error().code == core::ErrorCode::NotFound);
}

TEST_CASE("Saves upgrade older saves step by step") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Stored stored;
    Saves saves;
    REQUIRE(saves.initialize(app, 3, std::make_unique<FakeStorage>(stored)).has_value());
    add_migrations(saves);
    stored.saves["old"] = save_storage::Save{.info = {.version = 1}, .data = "count 5"};
    stored.saves["newer"] = save_storage::Save{.info = {.version = 2}, .data = "runs=7"};
    stored.next_from_backup = true;

    const core::Result<LoadedSave> old = saves.load("old");
    REQUIRE(old.has_value());
    CHECK(old.value().data == "runs=5\nbest=0");
    CHECK(old.value().migrated_from == 1);
    CHECK(old.value().from_backup);
    // Loading doesn't write: the slot stays old until the game saves it.
    CHECK(stored.saves["old"].info.version == 1);

    const core::Result<LoadedSave> newer = saves.load("newer");
    REQUIRE(newer.has_value());
    CHECK(newer.value().data == "runs=7\nbest=0");
    CHECK(newer.value().migrated_from == 2);
}

TEST_CASE("Saves refuse saves from a newer game, without a migration, or that a migration fails") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Stored stored;
    Saves saves;
    REQUIRE(saves.initialize(app, 2, std::make_unique<FakeStorage>(stored)).has_value());
    stored.saves["future"] = save_storage::Save{.info = {.version = 3}, .data = "?"};
    stored.saves["old"] = save_storage::Save{.info = {.version = 1}, .data = "count 1"};
    CHECK(saves.load("future").error().code == core::ErrorCode::InvalidArgument);
    CHECK(saves.load("old").error().code == core::ErrorCode::InvalidArgument);

    add_migrations(saves);
    stored.saves["broken"] = save_storage::Save{.info = {.version = 1}, .data = "nonsense"};
    CHECK(saves.load("old").has_value());
    CHECK(saves.load("broken").error().code == core::ErrorCode::ParseError);
}

TEST_CASE("Saves send each save to an attached cloud, and keep what they download") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    std::map<std::string, std::string, std::less<>> cloud_slots;
    CloudSaves cloud;
    REQUIRE(cloud.initialize(app, std::make_unique<FakeCloud>(cloud_slots)).has_value());
    Stored stored;
    Saves saves;
    REQUIRE(saves.initialize(app, 3, std::make_unique<FakeStorage>(stored)).has_value());
    add_migrations(saves);
    saves.attach_cloud(cloud);

    REQUIRE(saves.save("slot1", "runs=2\nbest=1").has_value());
    CHECK(cloud_slots["slot1"] == "dreamsave 3\nruns=2\nbest=1");

    // Another device's older game saved slot2 in version 1.
    cloud_slots["slot2"] = "dreamsave 1\ncount 8";
    cloud_slots["junk"] = "not a save";
    saves.download("slot2");
    saves.download("junk");
    saves.download("missing");
    cloud.update();
    saves.update();
    REQUIRE(saves.events().size() == 3);
    CHECK(saves.events()[0].kind == SaveEventKind::Downloaded);
    CHECK(saves.events()[0].slot == "slot2");
    CHECK(saves.events()[1].kind == SaveEventKind::Failed);
    CHECK(saves.events()[2].kind == SaveEventKind::NotInCloud);
    CHECK(stored.saves["slot2"].info.version == 3);
    CHECK(stored.saves["slot2"].info.description == "From the cloud");
    CHECK(saves.load("slot2").value().data == "runs=8\nbest=0");
    CHECK_FALSE(stored.saves.contains("junk"));

    // Events about slots it didn't download, such as Saved, are the cloud's, not its own.
    cloud.update();
    saves.update();
    CHECK(saves.events().empty());
}

TEST_CASE("Saves without a cloud stay on the device, and downloading finds nothing") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    Stored stored;
    Saves saves;
    REQUIRE(saves.initialize(app, 1, std::make_unique<FakeStorage>(stored)).has_value());
    REQUIRE(saves.save("slot1", "x").has_value());
    saves.download("slot1");
    saves.update();
    REQUIRE(saves.events().size() == 1);
    CHECK(saves.events()[0].kind == SaveEventKind::NotInCloud);
    REQUIRE(saves.remove("slot1").has_value());
    CHECK(saves.load("slot1").error().code == core::ErrorCode::NotFound);
}
