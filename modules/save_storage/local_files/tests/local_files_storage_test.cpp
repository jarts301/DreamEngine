#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/save_storage/save_storage.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_save_storage_local_files(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::save_storage;

namespace {

// A user folder in memory, shared by the storages a test starts, as runs of a game share one.
struct Folder {
    std::map<std::string, std::string, std::less<>> files;
    bool fail_writes = false;
    bool fail_reads = false;

    core::UserFiles user_files() {
        return core::UserFiles{
            .read = [this](std::string_view path) -> core::Result<std::string> {
                if (fail_reads) {
                    return core::Error{core::ErrorCode::IoError, "The disk can't be read"};
                }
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

std::unique_ptr<SaveStorage> start(Folder& folder) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_save_storage_local_files(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<SaveStorage>(std::vector<std::string>{"local_files"}, config);
    REQUIRE(created.has_value());
    std::unique_ptr<SaveStorage> storage = std::move(created.value().instance);
    REQUIRE(storage->start(folder.user_files()).has_value());
    return storage;
}

std::string read_data(const SaveStorage& storage, std::string_view slot) {
    const core::Result<Save> save = storage.read(slot);
    REQUIRE(save.has_value());
    return save.value().data;
}

} // namespace

TEST_CASE("Local files find nothing in a slot never written") {
    Folder folder;
    const auto storage = start(folder);
    const core::Result<Save> save = storage->read("slot1");
    REQUIRE_FALSE(save.has_value());
    CHECK(save.error().code == core::ErrorCode::NotFound);
}

TEST_CASE("Local files keep a save, its version and description, bytes and all") {
    Folder folder;
    const auto storage = start(folder);
    const std::string data("level=3\n\0\xff end", 14);
    REQUIRE(storage->write("slot1", 2, data, "Level 3\nin the woods").has_value());
    const core::Result<Save> save = storage->read("slot1");
    REQUIRE(save.has_value());
    CHECK(save.value().data == data);
    CHECK(save.value().info.version == 2);
    CHECK(save.value().info.description == "Level 3 in the woods");
    CHECK(save.value().info.saved_at > 1'700'000'000);
    CHECK_FALSE(save.value().from_backup);
    CHECK(folder.files.contains("saves/slot1.a.sav"));
}

TEST_CASE("Local files write the two copies in turn, the latest read first") {
    Folder folder;
    const auto storage = start(folder);
    REQUIRE(storage->write("slot1", 1, "first", "").has_value());
    REQUIRE(storage->write("slot1", 1, "second", "").has_value());
    REQUIRE(storage->write("slot1", 1, "third", "").has_value());
    CHECK(folder.files["saves/slot1.a.sav"].ends_with("third"));
    CHECK(folder.files["saves/slot1.b.sav"].ends_with("second"));
    CHECK(read_data(*storage, "slot1") == "third");
}

TEST_CASE("Local files are kept between runs") {
    Folder folder;
    REQUIRE(start(folder)->write("slot1", 1, "kept", "").has_value());
    CHECK(read_data(*start(folder), "slot1") == "kept");
}

TEST_CASE("Local files read the older copy when the latest is damaged") {
    // Cut short, emptied by a power cut, one byte changed, or taken from another slot's file.
    const std::vector<void (*)(std::string&)> damages{
        [](std::string& text) { text.resize(text.size() / 2); },
        [](std::string& text) { text.assign(text.size(), '\0'); },
        [](std::string& text) { text.back() ^= 1; },
        [](std::string& text) { text.insert(text.find('\n'), "0"); },
    };
    for (const auto damage : damages) {
        Folder folder;
        const auto storage = start(folder);
        REQUIRE(storage->write("slot1", 1, "older", "").has_value());
        REQUIRE(storage->write("slot1", 1, "latest", "").has_value());
        damage(folder.files["saves/slot1.b.sav"]);
        const core::Result<Save> save = storage->read("slot1");
        REQUIRE(save.has_value());
        CHECK(save.value().data == "older");
        CHECK(save.value().from_backup);

        // The next save goes over the damaged copy, keeping the good one.
        REQUIRE(storage->write("slot1", 1, "repaired", "").has_value());
        CHECK(read_data(*storage, "slot1") == "repaired");
        CHECK(folder.files["saves/slot1.a.sav"].ends_with("older"));
        CHECK_FALSE(storage->read("slot1").value().from_backup);
    }
}

TEST_CASE("Local files report a slot whose every copy is damaged") {
    Folder folder;
    const auto storage = start(folder);
    REQUIRE(storage->write("slot1", 1, "only", "").has_value());
    folder.files["saves/slot1.a.sav"] = "dreamsave1 00000000\nnot a save";
    const core::Result<Save> save = storage->read("slot1");
    REQUIRE_FALSE(save.has_value());
    CHECK(save.error().code == core::ErrorCode::ParseError);

    // A new save still goes in, and reads.
    REQUIRE(storage->write("slot1", 1, "fresh", "").has_value());
    CHECK(read_data(*storage, "slot1") == "fresh");
}

TEST_CASE("Local files keep the slot as it was when a write fails") {
    Folder folder;
    const auto storage = start(folder);
    REQUIRE(storage->write("slot1", 1, "kept", "").has_value());
    folder.fail_writes = true;
    const core::Result<void> written = storage->write("slot1", 1, "lost", "");
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().message == "The disk is full");
    folder.fail_writes = false;
    CHECK(read_data(*storage, "slot1") == "kept");
}

TEST_CASE("Local files remove slots, which then read as never written") {
    Folder folder;
    const auto storage = start(folder);
    REQUIRE(storage->write("slot1", 1, "one", "").has_value());
    REQUIRE(storage->write("slot1", 1, "two", "").has_value());
    REQUIRE(storage->remove("slot1").has_value());
    CHECK(storage->read("slot1").error().code == core::ErrorCode::NotFound);
    REQUIRE(storage->write("slot1", 1, "again", "").has_value());
    CHECK(read_data(*storage, "slot1") == "again");
}

TEST_CASE("Local files refuse slot names that aren't safe as file names, and version 0") {
    Folder folder;
    const auto storage = start(folder);
    CHECK_FALSE(storage->write("../slot", 1, "x", "").has_value());
    CHECK_FALSE(storage->write("two words", 1, "x", "").has_value());
    CHECK_FALSE(storage->write("slot1", 0, "x", "").has_value());
    CHECK(storage->read("").error().code == core::ErrorCode::InvalidArgument);
    CHECK_FALSE(storage->remove("a/b").has_value());
    CHECK(folder.files.empty());
}

TEST_CASE("Local files report a folder they can't read, and don't write without reading it") {
    Folder folder;
    const auto storage = start(folder);
    REQUIRE(storage->write("slot1", 1, "kept", "").has_value());
    folder.fail_reads = true;
    const core::Result<Save> save = storage->read("slot1");
    REQUIRE_FALSE(save.has_value());
    CHECK(save.error().code == core::ErrorCode::IoError);
    CHECK_FALSE(storage->write("slot1", 1, "lost", "").has_value());
    folder.fail_reads = false;
    CHECK(read_data(*storage, "slot1") == "kept");
}
