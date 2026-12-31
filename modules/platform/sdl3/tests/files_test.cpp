#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/platform/platform.h"

#include <SDL3/SDL.h>
#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_platform_sdl3(core::ModuleRegistry& registry);
} // namespace dream::modules

using namespace dream;
namespace fs = std::filesystem;

namespace {

std::unique_ptr<platform::Platform> create() {
    // No window is shown, and none is needed.
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    core::ModuleRegistry registry;
    REQUIRE(modules::register_platform_sdl3(registry).has_value());
    const std::string names[] = {"sdl3"};
    core::Result<core::CreatedModule<platform::Platform>> created =
        registry.create<platform::Platform>(names, core::Config{});
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

struct Removed {
    explicit Removed(fs::path given) : path(std::move(given)) {
        std::error_code error;
        fs::remove_all(path, error);
    }
    ~Removed() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    Removed(const Removed&) = delete;
    Removed& operator=(const Removed&) = delete;

    fs::path path;
};

} // namespace

TEST_CASE("The sdl3 platform tells a file that can't be read from one that isn't there") {
    const std::unique_ptr<platform::Platform> platform = create();
    const std::string base = platform->program_folder().value();
    const Removed folder(fs::path(std::u8string(base.begin(), base.end())) / "assets" /
                         "dream_sdl3_files_test");
    // A folder in a file's place is there, and never reads.
    fs::create_directories(folder.path / "held.toml");
    const auto held =
        platform->read_file(platform::FileRoot::Assets, "dream_sdl3_files_test/held.toml");
    REQUIRE_FALSE(held.has_value());
    CHECK(held.error().code == core::ErrorCode::IoError);
    const auto missing =
        platform->read_file(platform::FileRoot::Assets, "dream_sdl3_files_test/none.toml");
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == core::ErrorCode::NotFound);
}

TEST_CASE("The sdl3 platform reads a part of a file (ADR 0195)") {
    const std::unique_ptr<platform::Platform> platform = create();
    const std::string base = platform->program_folder().value();
    const Removed folder(fs::path(std::u8string(base.begin(), base.end())) / "assets" /
                         "dream_sdl3_parts_test");
    fs::create_directories(folder.path);
    std::ofstream(folder.path / "words.txt", std::ios::binary) << "one two three";
    const auto part = [&](std::uint64_t offset, std::size_t size) {
        return platform->read_file_part(platform::FileRoot::Assets,
                                        "dream_sdl3_parts_test/words.txt", offset, size);
    };
    const auto two = part(4, 3);
    REQUIRE(two.has_value());
    CHECK(std::string(reinterpret_cast<const char*>(two.value().data()), 3) == "two");
    CHECK(part(13, 0).value().empty());
    CHECK(part(8, 6).error().code == core::ErrorCode::IoError);
    CHECK(part(14, 0).error().code == core::ErrorCode::IoError);
    CHECK(
        platform->read_file_part(platform::FileRoot::Assets, "dream_sdl3_parts_test/none.txt", 0, 1)
            .error()
            .code == core::ErrorCode::NotFound);
}
