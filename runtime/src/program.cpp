#include "dream/runtime/program.h"

#include "dream/core/crash_handler.h"
#include "dream/core/log.h"
#include "dream/core/version.h"
#include "dream/core/module_project.h"
#include "dream/platform/platform.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/app.h"
#include "dream/runtime/consent.h"
#include "dream/runtime/crash_reports.h"
#include "dream/runtime/crash_uploads.h"
#include "dream/runtime/game.h"
#include "dream/runtime/profiling.h"

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

// An environment variable's value, or nothing when it isn't set.
std::optional<std::string> environment_variable(const char* name) {
#if defined(_MSC_VER)
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return std::nullopt;
    }
    std::string text(value);
    std::free(value);
    return text;
#else
    const char* const value = std::getenv(name);
    return value == nullptr ? std::nullopt : std::optional<std::string>(value);
#endif
}

// Whether a setting's value is a secret, which logs don't show: any key, secret, password or token
// (ADR 0130), such as relay.secret or online_services.nakama.http_key.
bool secret_setting(std::string_view key) {
    std::string lower(key);
    for (char& c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return lower.find("key") != std::string::npos || lower.find("secret") != std::string::npos ||
           lower.find("password") != std::string::npos || lower.find("token") != std::string::npos;
}

// Settings given when the program starts (ADR 0117), put over its configuration: those in the
// files DREAM_SETTINGS_FILES names, separated by semicolons, such as secrets a container is given
// (ADR 0130); then those in the DREAM_SETTINGS environment variable, separated by semicolons or new
// lines; then those on the command line, which win. An argument without `=` is the program's own,
// such as the editor's project folder; one with `=` that isn't a setting stops the program, rather
// than leave a misspelt setting unseen. Logs name every setting, but show no secret's value.
core::Result<void> apply_startup_settings(core::ModuleProject& project) {
    if (const std::optional<std::string> files = environment_variable("DREAM_SETTINGS_FILES");
        files.has_value()) {
        std::string_view rest(*files);
        while (!rest.empty()) {
            const std::size_t end = rest.find(';');
            std::string_view name = rest.substr(0, end);
            while (!name.empty() && (name.back() == ' ' || name.back() == '\r')) {
                name.remove_suffix(1);
            }
            while (!name.empty() && name.front() == ' ') {
                name.remove_prefix(1);
            }
            rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
            if (name.empty()) {
                continue;
            }
            std::ifstream file{std::filesystem::path(std::u8string(name.begin(), name.end())),
                               std::ios::binary};
            if (!file) {
                return core::Error{core::ErrorCode::NotFound,
                                   std::format("Could not read settings file '{}'", name)};
            }
            const std::string text{std::istreambuf_iterator<char>(file),
                                   std::istreambuf_iterator<char>()};
            const core::Result<core::Config> parsed = core::Config::parse(text);
            if (!parsed.has_value()) {
                return core::Error{parsed.error().code, std::format("Settings file '{}': {}", name,
                                                                    parsed.error().message)};
            }
            project.override_settings(parsed.value());
            DREAM_LOG_INFO("Settings from '{}'", name);
        }
    }
    std::vector<std::string> settings;
    const std::optional<std::string> variable = environment_variable("DREAM_SETTINGS");
    if (variable.has_value()) {
        std::string_view rest(*variable);
        while (!rest.empty()) {
            const std::size_t end = rest.find_first_of(";\n");
            std::string_view one = rest.substr(0, end);
            while (!one.empty() && (one.back() == '\r' || one.back() == ' ')) {
                one.remove_suffix(1);
            }
            while (!one.empty() && one.front() == ' ') {
                one.remove_prefix(1);
            }
            if (!one.empty()) {
                settings.emplace_back(one);
            }
            rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        }
    }
    for (const std::string& argument : program_arguments()) {
        // The editor's project folder may have an = in it, but never starts like a setting.
        const std::size_t equals = argument.find('=');
        if (equals != std::string::npos &&
            argument.substr(0, equals).find_first_of("/\\:") == std::string::npos) {
            settings.push_back(argument);
        }
    }
    for (const std::string& setting : settings) {
        const core::Result<core::Config> parsed = core::Config::parse_setting(setting);
        if (!parsed.has_value()) {
            return parsed.error();
        }
        project.override_settings(parsed.value());
        const std::string_view key = std::string_view(setting).substr(0, setting.find('='));
        if (secret_setting(key)) {
            DREAM_LOG_INFO("Setting {}=(hidden)", key);
        } else {
            DREAM_LOG_INFO("Setting {}", setting);
        }
    }
    return {};
}

} // namespace

int run_program() {
    core::Result<core::ModuleProject> project =
        core::ModuleProject::load(core::generated_module_project());
    if (!project.has_value()) {
        DREAM_LOG_ERROR("{}", project.error().message);
        return 1;
    }
    if (const core::Result<void> applied = apply_startup_settings(project.value());
        !applied.has_value()) {
        DREAM_LOG_ERROR("{}", applied.error().message);
        return 1;
    }

    // Installed first and removed last, so a crash anywhere in between is reported, including while
    // starting up and shutting down.
    const core::Result<CrashReportConfig> crash_config =
        CrashReportConfig::from_config(project.value().config());
    if (!crash_config.has_value()) {
        DREAM_LOG_ERROR("{}", crash_config.error().message);
        return 1;
    }
    const std::filesystem::path crash_folder = crash_config.value().folder(project.value().config());
    std::unique_ptr<core::CrashHandler> crash_handler;
    if (crash_config.value().enabled) {
        core::Result<std::unique_ptr<core::CrashHandler>> installed =
            core::CrashHandler::install(core::CrashReportSettings{
                .directory = crash_folder,
                .application = std::string(
                    project.value().config().get_string("app.title").value_or("Dream Engine")),
                .version = std::string(game_version()),
                .minidump = crash_config.value().minidump,
            });
        if (installed.has_value()) {
            crash_handler = std::move(installed).value();
            DREAM_LOG_INFO("Crash reports are kept in '{}'",
                           crash_handler->directory().generic_string());
        } else {
            // A game without crash reports still runs.
            DREAM_LOG_WARNING("Crash reports are off: {}", installed.error().message);
        }
    }
    core::set_crash_detail("Module lists", std::format("[modules.{}]", project.value().platform()));
    DREAM_LOG_INFO("{} {}, on DreamEngine {}",
                   project.value().config().get_string("app.title").value_or("Dream Engine"),
                   game_version().empty() ? std::string_view("(no version)") : game_version(),
                   core::engine_version_text());

    // Started before everything else and ended after it, so it sees every zone, including those of
    // threads that other systems start and stop. Ending it saves the profile.
    const core::Result<ProfilerSession> profiling = ProfilerSession::start(project.value());
    if (!profiling.has_value()) {
        DREAM_LOG_ERROR("{}", profiling.error().message);
        return 1;
    }

    core::Result<core::CreatedModule<platform::Platform>> created =
        project.value().create<platform::Platform>();
    if (!created.has_value()) {
        DREAM_LOG_ERROR("{}", created.error().message);
        return 1;
    }
    core::set_crash_detail("platform module", created.value().name);

    std::unique_ptr<rhi::Device> device;
    if (project.value().is_configured<rhi::Device>()) {
        core::Result<core::CreatedModule<rhi::Device>> created_device =
            project.value().create<rhi::Device>();
        if (!created_device.has_value()) {
            DREAM_LOG_ERROR("{}", created_device.error().message);
            return 1;
        }
        core::set_crash_detail("rhi module", created_device.value().name);
        device = std::move(created_device.value().instance);
    }

    App app(std::move(created.value().instance), project.value().config(), std::move(device),
            &project.value());

    // Created after the App so it is destroyed first, while the GPU resources it holds are valid.
    const std::unique_ptr<Game> game = create_game();
    if (game == nullptr) {
        DREAM_LOG_ERROR("create_game returned null");
        return 1;
    }

    // Reports that earlier runs saved, uploaded in the background while the game runs (ADR 0043).
    // Destroyed before the game and the App, waiting for an upload under way.
    // They wait for the player to allow it (ADR 0108): their answer is read once the window exists,
    // which is when the player's files can be.
    std::unique_ptr<CrashUploads> crash_uploads;
    Subscription uploads_start;
    Subscription uploads_consent;
    if (project.value().is_configured<crash_upload::CrashUploader>()) {
        core::Result<CrashUploads::Settings> settings =
            CrashUploads::read_settings(project.value().config());
        if (!settings.has_value()) {
            DREAM_LOG_ERROR("{}", settings.error().message);
            return 1;
        }
        settings.value().directory = crash_folder;
        settings.value().application = std::string(
            project.value().config().get_string("app.title").value_or("Dream Engine"));
        settings.value().platform = std::string(project.value().platform());
        settings.value().allowed = false;
        core::Result<core::CreatedModule<crash_upload::CrashUploader>> uploader =
            project.value().create<crash_upload::CrashUploader>();
        if (uploader.has_value()) {
            crash_uploads = std::make_unique<CrashUploads>(std::move(uploader.value().instance),
                                                           app.platform(), settings.value());
            uploads_start = app.events().subscribe<AppStarting>(
                [&app, uploads = crash_uploads.get()](const AppStarting&) {
                    uploads->set_allowed(
                        Consent::allowed_at_start(app, consent::Purpose::CrashReports));
                });
            uploads_consent = app.events().subscribe<ConsentChanged>(
                [uploads = crash_uploads.get()](const ConsentChanged& change) {
                    if (change.purpose == consent::Purpose::CrashReports) {
                        uploads->set_allowed(change.allowed);
                    }
                });
        } else {
            // A game whose uploads can't be set up still runs.
            DREAM_LOG_WARNING("Crash reports won't be uploaded: {}", uploader.error().message);
        }
    }

    if (const core::Result<void> result = app.run(*game); !result.has_value()) {
        DREAM_LOG_ERROR("{}", result.error().message);
        return 1;
    }
    return 0;
}

} // namespace dream::runtime
