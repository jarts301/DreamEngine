#include "dream/core/archive.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/platform/platform.h"

#include <doctest/doctest.h>

#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_platform_headless(core::ModuleRegistry& registry);
} // namespace dream::modules

using namespace dream;
namespace fs = std::filesystem;

namespace {

std::vector<std::byte> bytes_of(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        bytes[index] = static_cast<std::byte>(text[index]);
    }
    return bytes;
}

std::string text_of(const std::vector<std::byte>& bytes) {
    std::string text;
    for (const std::byte b : bytes) {
        text.push_back(static_cast<char>(b));
    }
    return text;
}

// A folder of its own for one test, removed after it.
struct Folder {
    explicit Folder(std::string_view name)
        : path(fs::temp_directory_path() / std::format("dream_headless_{}", name)) {
        std::error_code error;
        fs::remove_all(path, error);
        fs::create_directories(path);
    }
    ~Folder() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    fs::path path;
};

std::unique_ptr<platform::Platform> create(std::string_view settings) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_platform_headless(registry).has_value());
    const core::Result<core::Config> config = core::Config::parse(settings);
    REQUIRE(config.has_value());
    const std::string names[] = {"headless"};
    core::Result<core::CreatedModule<platform::Platform>> created =
        registry.create<platform::Platform>(names, config.value());
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

std::string toml_path(const fs::path& path) {
    return path.generic_string();
}

} // namespace

TEST_CASE("The headless platform reads assets from a folder and keeps user files in another") {
    Folder folder("files");
    fs::create_directories(folder.path / "assets" / "scenes");
    std::ofstream(folder.path / "assets" / "scenes" / "range.toml") << "crates = 12";

    const std::unique_ptr<platform::Platform> platform = create(std::format(
        "[platform.headless]\nassets = '{}'\ndata = '{}'\n", toml_path(folder.path / "assets"),
        toml_path(folder.path / "data")));
    REQUIRE(platform->create_window(platform::WindowSettings{.width = 640, .height = 360})
                .has_value());
    CHECK(platform->surface_size().width == 640);
    CHECK(platform->program_folder().has_value());

    const auto scene = platform->read_file(platform::FileRoot::Assets, "scenes/range.toml");
    REQUIRE(scene.has_value());
    CHECK(text_of(scene.value()) == "crates = 12");
    CHECK_FALSE(platform->read_file(platform::FileRoot::Assets, "scenes/none.toml").has_value());
    CHECK(platform->file_version(platform::FileRoot::Assets, "scenes/range.toml").value_or(0) != 0);
    CHECK(platform->file_version(platform::FileRoot::Assets, "scenes/none.toml") == 0);
    // Never outside its folders.
    for (const char* const outside : {"../files", "/etc/passwd", "scenes/../../x", "C:/x", ""}) {
        CAPTURE(outside);
        CHECK_FALSE(platform->read_file(platform::FileRoot::Assets, outside).has_value());
    }

    REQUIRE(platform->write_user_file("saves/match.toml", bytes_of("round = 3")).has_value());
    CHECK(fs::is_regular_file(folder.path / "data" / "saves" / "match.toml"));
    const auto saved = platform->read_file(platform::FileRoot::User, "saves/match.toml");
    REQUIRE(saved.has_value());
    CHECK(text_of(saved.value()) == "round = 3");
    REQUIRE(platform->write_user_file("saves/match.toml", bytes_of("round = 4")).has_value());
    CHECK(text_of(platform->read_file(platform::FileRoot::User, "saves/match.toml").value()) ==
          "round = 4");
    CHECK_FALSE(platform->write_user_file("../escape.toml", bytes_of("no")).has_value());
}

TEST_CASE("The headless platform tells a file that can't be read from one that isn't there") {
    const Folder folder("unreadable");
    fs::create_directories(folder.path / "data" / "saves" / "slot.sav");
    const std::unique_ptr<platform::Platform> platform =
        create(std::format("[platform.headless]\ndata = '{}'\n", toml_path(folder.path / "data")));
    const auto missing = platform->read_file(platform::FileRoot::User, "saves/none.sav");
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == core::ErrorCode::NotFound);
    const auto nowhere = platform->read_file(platform::FileRoot::User, "none/none.sav");
    REQUIRE_FALSE(nowhere.has_value());
    CHECK(nowhere.error().code == core::ErrorCode::NotFound);
    // A folder in its place is there, and never reads.
    const auto unreadable = platform->read_file(platform::FileRoot::User, "saves/slot.sav");
    REQUIRE_FALSE(unreadable.has_value());
    CHECK(unreadable.error().code == core::ErrorCode::IoError);
    // Nor can it be replaced, which leaves nothing behind.
    CHECK_FALSE(platform->write_user_file("saves/slot.sav", bytes_of("new")).has_value());
    CHECK(fs::is_directory(folder.path / "data" / "saves" / "slot.sav"));
    CHECK_FALSE(fs::exists(folder.path / "data" / "saves" / "slot.sav.tmp"));
}

#if defined(__linux__)
TEST_CASE("The headless platform keeps the old file when the disk is full") {
    const Folder folder("full");
    fs::create_directories(folder.path / "data");
    const std::unique_ptr<platform::Platform> platform =
        create(std::format("[platform.headless]\ndata = '{}'\n", toml_path(folder.path / "data")));
    REQUIRE(platform->write_user_file("slot.sav", bytes_of("old")).has_value());
    // Taking the file's bytes, and failing as they are written out, which is when it closes.
    fs::create_symlink("/dev/full", folder.path / "data" / "slot.sav.tmp");
    REQUIRE_FALSE(platform->write_user_file("slot.sav", bytes_of("new")).has_value());
    const auto kept = platform->read_file(platform::FileRoot::User, "slot.sav");
    REQUIRE(kept.has_value());
    CHECK(text_of(kept.value()) == "old");
}
#endif

TEST_CASE("The headless platform reads assets from an archive") {
    Folder folder("archive");
    const fs::path archive_path = folder.path / "server.pak";
    {
        core::Result<core::ArchiveWriter> writer =
            core::ArchiveWriter::create(archive_path.generic_string());
        REQUIRE(writer.has_value());
        REQUIRE(writer.value().add("ui/hud.rml", bytes_of("<rml/>")).has_value());
        REQUIRE(writer.value().finish().has_value());
    }
    const std::unique_ptr<platform::Platform> platform =
        create(std::format("[platform.headless]\nassets = '{}'\n", toml_path(archive_path)));
    const auto hud = platform->read_file(platform::FileRoot::Assets, "ui/hud.rml");
    REQUIRE(hud.has_value());
    CHECK(text_of(hud.value()) == "<rml/>");
    // An archive's files have no versions to watch.
    CHECK_FALSE(platform->file_version(platform::FileRoot::Assets, "ui/hud.rml").has_value());
}

TEST_CASE("The headless platform writes a health file while its main loop runs") {
    const Folder folder("health");
    const fs::path health = folder.path / "health";
    const std::unique_ptr<platform::Platform> platform =
        create(std::format("[platform.headless]\nhealth_file = \"{}\"\n", toml_path(health)));
    CHECK_FALSE(fs::exists(health));
    CHECK_FALSE(platform->poll_event().has_value());
    CHECK(fs::is_regular_file(health));
    // Not again until a few seconds passed, so a fast loop doesn't write all the time.
    fs::remove(health);
    CHECK_FALSE(platform->poll_event().has_value());
    CHECK_FALSE(fs::exists(health));
}

TEST_CASE("The headless platform runs for its frame limit, or until it is stopped") {
    SUBCASE("a frame limit") {
        const std::unique_ptr<platform::Platform> platform =
            create("[platform.headless]\nframe_limit = 3\n");
        for (int frame = 0; frame < 3; ++frame) {
            CHECK_FALSE(platform->poll_event().has_value());
        }
        const std::optional<platform::Event> quit = platform->poll_event();
        REQUIRE(quit.has_value());
        CHECK(std::holds_alternative<platform::QuitRequested>(*quit));
        // Once.
        CHECK_FALSE(platform->poll_event().has_value());
    }
    SUBCASE("a signal, as docker stop sends") {
        const std::unique_ptr<platform::Platform> platform = create("");
        for (int frame = 0; frame < 100; ++frame) {
            CHECK_FALSE(platform->poll_event().has_value());
        }
        std::raise(SIGTERM);
        const std::optional<platform::Event> quit = platform->poll_event();
        REQUIRE(quit.has_value());
        CHECK(std::holds_alternative<platform::QuitRequested>(*quit));
    }
    SUBCASE("waiting, as a paused game does") {
        const std::unique_ptr<platform::Platform> platform = create("");
        std::raise(SIGINT);
        CHECK(std::holds_alternative<platform::QuitRequested>(platform->wait_event()));
    }
}
