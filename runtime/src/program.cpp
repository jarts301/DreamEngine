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

#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace dream::runtime {
int run_program() {
    const core::Result<core::ModuleProject> project =
        core::ModuleProject::load(core::generated_module_project());
    if (!project.has_value()) {
        DREAM_LOG_ERROR("{}", project.error().message);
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
    {
        const core::Version engine = core::engine_version();
        DREAM_LOG_INFO("{} {}, on DreamEngine {}.{}.{}",
                       project.value().config().get_string("app.title").value_or("Dream Engine"),
                       game_version().empty() ? std::string_view("(no version)") : game_version(),
                       engine.major_number, engine.minor_number, engine.patch_number);
    }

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
