#include "dream/runtime/crash_reports.h"

#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if !TARGET_OS_IPHONE
#include <mach-o/dyld.h>

#include <cstdint>
#include <vector>
#endif
#endif

namespace dream::runtime {
namespace {

core::Error setting_error(std::string_view key, std::string_view problem) {
    return core::Error{core::ErrorCode::InvalidArgument,
                       std::format("Setting 'crash_report.{}' {}", key, problem)};
}

std::filesystem::path utf8_path(std::string_view text) {
    std::u8string utf8;
    for (const char c : text) {
        utf8.push_back(static_cast<char8_t>(c));
    }
    return std::filesystem::path(utf8);
}

#if defined(__APPLE__) && !TARGET_OS_IPHONE
std::filesystem::path executable_path() {
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size + 1, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return {};
    }
    std::error_code error;
    std::filesystem::path path = std::filesystem::weakly_canonical(buffer.data(), error);
    return error ? std::filesystem::path(buffer.data()) : path;
}
#endif

} // namespace

std::optional<std::filesystem::path>
CrashReportConfig::packaged_mac_folder(const std::filesystem::path& directory,
                                       const std::filesystem::path& executable,
                                       const std::filesystem::path& home,
                                       const core::Config& config) {
    // <name>.app/Contents/MacOS/<program>
    const std::filesystem::path macos = executable.parent_path();
    const std::filesystem::path contents = macos.parent_path();
    if (directory.is_absolute() || home.empty() || macos.filename() != "MacOS" ||
        contents.filename() != "Contents" || contents.parent_path().extension() != ".app") {
        return std::nullopt;
    }
    // As SDL_GetPrefPath, which gives the platform's "user:/" folder, makes it.
    std::filesystem::path folder = home / "Library" / "Application Support";
    const std::string_view organization =
        config.get_string("app.organization").value_or("DreamEngine");
    if (!organization.empty()) {
        folder /= utf8_path(organization);
    }
    return folder / utf8_path(config.get_string("app.name").value_or("DreamGame")) / directory;
}

std::filesystem::path CrashReportConfig::folder([[maybe_unused]] const core::Config& config) const {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    const char* const home = std::getenv("HOME");
    if (std::optional<std::filesystem::path> packaged = packaged_mac_folder(
            directory, executable_path(), home != nullptr ? home : "", config)) {
        return *packaged;
    }
#endif
    return directory;
}

core::Result<CrashReportConfig> CrashReportConfig::from_config(const core::Config& config) {
    CrashReportConfig settings;

    for (const auto& [key, value] : {std::pair{"enabled", &settings.enabled},
                                     std::pair{"minidump", &settings.minidump}}) {
        const std::string full_key = std::format("crash_report.{}", key);
        if (config.contains(full_key)) {
            const std::optional<bool> read = config.get_bool(full_key);
            if (!read.has_value()) {
                return setting_error(key, "must be true or false");
            }
            *value = *read;
        }
    }

    if (config.contains("crash_report.directory")) {
        const std::optional<std::string_view> directory =
            config.get_string("crash_report.directory");
        if (!directory.has_value() || directory->empty()) {
            return setting_error("directory", "must be the path of a folder");
        }
        // Configuration text is UTF-8, which a char8_t string keeps on Windows.
        settings.directory = utf8_path(*directory);
    }

    if (config.contains("crash_report.simulate")) {
        const std::optional<std::string_view> name = config.get_string("crash_report.simulate");
        if (!name.has_value()) {
            return setting_error("simulate", "must be a string");
        }
        if (*name != "none") {
            settings.simulate = core::crash_kind_from_name(*name);
            if (!settings.simulate.has_value()) {
                return setting_error(
                    "simulate", std::format("has the unknown value '{}'. Use \"none\", "
                                            "\"null_pointer\", \"divide_by_zero\", "
                                            "\"stack_overflow\", \"abort\", \"assert\" or "
                                            "\"terminate\"",
                                            *name));
            }
        }
    }

    if (config.contains("crash_report.simulate_after_frames")) {
        const std::optional<std::int64_t> frames =
            config.get_int("crash_report.simulate_after_frames");
        if (!frames.has_value() || *frames < 0) {
            return setting_error("simulate_after_frames", "must be a whole number, 0 or more");
        }
        settings.simulate_after_frames = static_cast<std::uint64_t>(*frames);
    }
    return settings;
}

} // namespace dream::runtime
