// What a program knows of itself: its arguments and version. Apart from run_program, so using them
// doesn't need a game to link.

#include "dream/runtime/program.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {
namespace {

std::vector<std::string>& arguments() {
    static std::vector<std::string> held;
    return held;
}

} // namespace

void set_program_arguments(int argc, const char* const* argv) {
    arguments().clear();
    for (int index = 1; index < argc; ++index) {
        if (argv[index] != nullptr) {
            arguments().emplace_back(argv[index]);
        }
    }
}

std::span<const std::string> program_arguments() noexcept {
    return arguments();
}

namespace {

std::string& version_text() {
    static std::string held;
    return held;
}

} // namespace

void set_game_version(std::string_view version) {
    version_text() = version;
}

std::string_view game_version() noexcept {
    return version_text();
}

} // namespace dream::runtime
