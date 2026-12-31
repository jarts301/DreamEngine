// A platform for dedicated servers (ADR 0117): no window, no input and no display, but real files
// and a program that runs until it is told to stop. Assets are read from assets.pak or the assets
// folder next to the program, as on PC; user files go to a data folder; and Ctrl+C, SIGINT or
// SIGTERM, as `docker stop` and systemd send, ask the game to quit, so it shuts down cleanly.
//
// Settings, under [platform.headless]:
//   assets       the assets: a folder, or an archive whose name ends with .pak. By default
//                assets.pak next to the program, or else the assets folder there.
//   data         the folder for user files, such as saves; "data" next to the program by default,
//                but on iOS, whose app bundles are read-only, the app's Library/Application
//                Support, where the sdl3 platform keeps them.
//   frame_limit  frames to run before quitting, for checks; by default it runs until stopped.
//   health_file  a file written every few seconds while the main loop runs, for a container's
//                health check (ADR 0130): a server whose loop stopped, or hangs, stops writing it.
//                None by default; tools/server/Dockerfile gives "/tmp/dream-health".
// Relative paths are from the program's folder.

#include "dream/core/archive.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/platform/platform.h"
#include "system_http/system_http.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach-o/dyld.h>
#endif

namespace dream::modules {
namespace {

using namespace platform;
namespace fs = std::filesystem;

// Set from a signal handler, or on Windows from the console's own thread.
std::atomic<bool> g_quit_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free);

void on_stop_signal(int /*signal*/) {
    g_quit_requested.store(true);
}

#if defined(_WIN32)
BOOL WINAPI on_console_event(DWORD event) {
    switch (event) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        g_quit_requested.store(true);
        return TRUE;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        // Windows ends the process when this returns, so the game gets a moment to stop first.
        g_quit_requested.store(true);
        Sleep(3000);
        return TRUE;
    default:
        return FALSE;
    }
}
#endif

void listen_for_stop() {
    std::signal(SIGINT, &on_stop_signal);
    std::signal(SIGTERM, &on_stop_signal);
#if defined(_WIN32)
    SetConsoleCtrlHandler(&on_console_event, TRUE);
#endif
}

// The folder the program is in, ending with a separator.
std::optional<fs::path> find_program_folder() {
#if defined(_WIN32)
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            return std::nullopt;
        }
        if (length < path.size()) {
            path.resize(length);
            break;
        }
        path.resize(path.size() * 2);
    }
    return fs::path(path).parent_path() / "";
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) {
        return std::nullopt;
    }
    std::error_code error;
    const fs::path program = fs::canonical(path.c_str(), error);
    return error ? std::nullopt : std::optional<fs::path>(program.parent_path() / "");
#else
    std::error_code error;
    const fs::path program = fs::read_symlink("/proc/self/exe", error);
    return error ? std::nullopt : std::optional<fs::path>(program.parent_path() / "");
#endif
}

core::Result<std::vector<std::byte>> read_whole_file(const fs::path& path, std::string_view name) {
    std::error_code error;
    if (fs::status(path, error).type() == fs::file_type::not_found) {
        return core::Error{core::ErrorCode::NotFound, std::format("No such file: {}", name)};
    }
    std::ifstream file(path, std::ios::binary);
    // Linux opens a folder as a file, which then can't be read.
    if (!file || fs::is_directory(path, error)) {
        return core::Error{core::ErrorCode::IoError, std::format("Could not read '{}'", name)};
    }
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)),
                            std::istreambuf_iterator<char>());
    if (file.bad()) {
        return core::Error{core::ErrorCode::IoError, std::format("Could not read '{}'", name)};
    }
    std::vector<std::byte> contents(bytes.size());
    std::memcpy(contents.data(), bytes.data(), bytes.size());
    return contents;
}

// A path made of `relative`'s parts, which never climbs out of `root`.
core::Result<fs::path> inside(const fs::path& root, std::string_view relative) {
    if (relative.empty() || relative.front() == '/' || relative.find(':') != std::string_view::npos) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("'{}' isn't a relative path", relative)};
    }
    fs::path path = root;
    std::size_t start = 0;
    while (start <= relative.size()) {
        const std::size_t end = relative.find('/', start);
        const std::string_view part =
            relative.substr(start, end == std::string_view::npos ? end : end - start);
        if (part.empty() || part == "." || part == "..") {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' has an empty, . or .. part", relative)};
        }
        path /= fs::path(std::u8string(part.begin(), part.end()));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return path;
}

// The system_http library's WebSocket, as the platform's.
class SystemSocket final : public WebSocket {
public:
    explicit SystemSocket(std::unique_ptr<system_http::WebSocket> socket)
        : m_socket(std::move(socket)) {}

    core::Result<void> send_text(std::string_view text) override {
        std::string error;
        if (!m_socket->send_text(text, error)) {
            return core::Error{core::ErrorCode::IoError, std::move(error)};
        }
        return {};
    }

    core::Result<std::string> receive() override {
        std::string message;
        std::string error;
        if (!m_socket->receive(message, error)) {
            return core::Error{core::ErrorCode::IoError, std::move(error)};
        }
        return message;
    }

    void close() override {
        m_socket->close();
    }

private:
    std::unique_ptr<system_http::WebSocket> m_socket;
};

class HeadlessPlatform final : public Platform {
public:
    // `archive` is the assets' archive, or empty to read them from the `assets` folder.
    HeadlessPlatform(std::optional<fs::path> program_folder, fs::path assets, fs::path archive,
                     fs::path data, std::int64_t frame_limit, fs::path health_file)
        : m_program_folder(std::move(program_folder)), m_assets(std::move(assets)),
          m_archive_path(std::move(archive)), m_data(std::move(data)), m_frames_left(frame_limit),
          m_health_file(std::move(health_file)) {
        listen_for_stop();
    }

    // With the system's HTTP client, so a server can reach online services (ADR 0119).
    core::Result<HttpResponse> post_http(const HttpRequest& request) override {
        system_http::Response response;
        std::string error;
        if (!system_http::post(system_http::Request{.url = request.url,
                                                    .headers = request.headers,
                                                    .body = request.body,
                                                    .timeout_seconds = request.timeout_seconds},
                               response, error)) {
            return core::Error{core::ErrorCode::IoError, std::move(error)};
        }
        return HttpResponse{.status = response.status, .body = std::move(response.body)};
    }

    // With the system's own WebSockets (ADR 0133), so a scripted player can use realtime online
    // services.
    core::Result<std::unique_ptr<WebSocket>>
    open_websocket(const WebSocketRequest& request) override {
        std::string error;
        std::unique_ptr<system_http::WebSocket> socket = system_http::open_websocket(
            system_http::SocketRequest{.url = request.url,
                                       .headers = request.headers,
                                       .timeout_seconds = request.timeout_seconds},
            error);
        if (socket == nullptr) {
            return core::Error{core::ErrorCode::IoError, std::move(error)};
        }
        std::unique_ptr<WebSocket> opened = std::make_unique<SystemSocket>(std::move(socket));
        return opened;
    }

    ~HeadlessPlatform() override {
        std::signal(SIGINT, SIG_DFL);
        std::signal(SIGTERM, SIG_DFL);
#if defined(_WIN32)
        SetConsoleCtrlHandler(&on_console_event, FALSE);
#endif
        g_quit_requested.store(false);
    }

    HeadlessPlatform(const HeadlessPlatform&) = delete;
    HeadlessPlatform& operator=(const HeadlessPlatform&) = delete;

    core::Result<void> create_window(const WindowSettings& settings) override {
        // Nothing is shown, but the game may still ask how large its picture would be, such as
        // to aim from the middle of the screen.
        m_size = SurfaceSize{settings.width, settings.height};
        DREAM_LOG_INFO("Running without a window. Assets from '{}', files in '{}'",
                       m_archive_path.empty() ? m_assets.generic_string()
                                              : m_archive_path.generic_string(),
                       m_data.generic_string());
        return {};
    }

    SurfaceSize surface_size() const override {
        return m_size;
    }

    NativeWindow native_window() const override {
        return {};
    }

    float display_scale() const override {
        return 1.0f;
    }

    void set_text_input(const std::optional<TextInput>& /*input*/) override {}

    SurfaceRect safe_area() const override {
        return SurfaceRect{0, 0, m_size.width, m_size.height};
    }

    std::optional<Event> poll_event() override {
        // The main loop reads events until there are none, once a frame. Logs written to stdout
        // are flushed here, so a server's log reaches `docker logs` or the journal as it happens,
        // rather than when a buffer fills.
        if (g_quit_requested.load() || m_frames_left == 0) {
            if (!m_quit_sent) {
                m_quit_sent = true;
                DREAM_LOG_INFO("Stopping");
                return QuitRequested{};
            }
            return std::nullopt;
        }
        if (m_frames_left > 0) {
            --m_frames_left;
        }
        std::fflush(stdout);
        write_health();
        return std::nullopt;
    }

    Event wait_event() override {
        while (!g_quit_requested.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        m_quit_sent = true;
        return QuitRequested{};
    }

    core::Result<std::vector<std::byte>> read_file(FileRoot root, std::string_view path) override {
        if (root == FileRoot::Assets) {
            if (core::ArchiveReader* const archive = asset_archive()) {
                return archive->read(path);
            }
        }
        const core::Result<fs::path> full = inside(root == FileRoot::User ? m_data : m_assets, path);
        if (!full.has_value()) {
            return full.error();
        }
        return read_whole_file(full.value(), path);
    }

    core::Result<void> write_user_file(std::string_view path,
                                       std::span<const std::byte> data) override {
        const core::Result<fs::path> full = inside(m_data, path);
        if (!full.has_value()) {
            return full.error();
        }
        const fs::path& target = full.value();
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        if (error) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Could not create the folder for '{}': {}", path,
                                           error.message())};
        }
        // Writing to a temporary name first means a crash can't leave a half-written file.
        fs::path temporary = target;
        temporary += ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(data.data()),
                       static_cast<std::streamsize>(data.size()));
            // What a full disk has no room for may fail only here.
            file.close();
            if (!file) {
                fs::remove(temporary, error);
                return core::Error{core::ErrorCode::IoError,
                                   std::format("Could not write '{}'", path)};
            }
        }
        fs::rename(temporary, target, error);
        if (error) {
            const std::string reason = error.message();
            fs::remove(temporary, error);
            return core::Error{core::ErrorCode::IoError,
                               std::format("Could not replace '{}': {}", path, reason)};
        }
        return {};
    }

    std::optional<std::int64_t> file_version(FileRoot root, std::string_view path) override {
        if (root == FileRoot::Assets && asset_archive() != nullptr) {
            return std::nullopt;
        }
        const core::Result<fs::path> full = inside(root == FileRoot::User ? m_data : m_assets, path);
        if (!full.has_value()) {
            return std::nullopt;
        }
        std::error_code error;
        if (!fs::is_regular_file(full.value(), error)) {
            return 0;
        }
        const auto time = fs::last_write_time(full.value(), error);
        const auto ticks =
            error ? std::int64_t{1} : static_cast<std::int64_t>(time.time_since_epoch().count());
        // Never 0, which means a missing file.
        return ticks != 0 ? ticks : 1;
    }

    std::optional<std::string> program_folder() const override {
        return m_program_folder.has_value()
                   ? std::optional<std::string>(m_program_folder->generic_string())
                   : std::nullopt;
    }

private:
    static constexpr std::chrono::seconds k_health_interval{5};

    // Says the main loop is running, at most every k_health_interval.
    void write_health() {
        if (m_health_file.empty()) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (m_health_written.has_value() && now - *m_health_written < k_health_interval) {
            return;
        }
        m_health_written = now;
        std::ofstream file(m_health_file, std::ios::binary | std::ios::trunc);
        file << "running\n";
        if (!file && !m_health_failed) {
            m_health_failed = true;
            DREAM_LOG_WARNING("Could not write the health file '{}'",
                              m_health_file.generic_string());
        }
    }

    // Opened once, at the first asset read.
    core::ArchiveReader* asset_archive() {
        if (!m_archive_checked && !m_archive_path.empty()) {
            m_archive_checked = true;
            core::Result<core::ArchiveReader> archive =
                core::ArchiveReader::open(m_archive_path.generic_string());
            if (archive.has_value()) {
                DREAM_LOG_INFO("Reading assets from {}, {} files", m_archive_path.generic_string(),
                               archive.value().file_count());
                m_archive.emplace(std::move(archive).value());
            } else {
                DREAM_LOG_ERROR("{}", archive.error().message);
            }
        }
        return m_archive.has_value() ? &*m_archive : nullptr;
    }

    std::optional<fs::path> m_program_folder;
    fs::path m_assets;
    fs::path m_archive_path;
    fs::path m_data;
    SurfaceSize m_size;
    std::int64_t m_frames_left;
    fs::path m_health_file;
    std::optional<std::chrono::steady_clock::time_point> m_health_written;
    bool m_health_failed = false;
    std::optional<core::ArchiveReader> m_archive;
    bool m_archive_checked = false;
    bool m_quit_sent = false;
};

// A path setting: as given when absolute, and else from the program's folder.
fs::path path_setting(std::string_view given, const std::optional<fs::path>& program_folder) {
    const fs::path path(std::u8string(given.begin(), given.end()));
    const fs::path full =
        path.is_absolute() || !program_folder.has_value() ? path : *program_folder / path;
    return full.lexically_normal();
}

// "data" next to the program; on iOS, the app's Library/Application Support, as HOME there is the
// app's own data folder and the program's is read-only.
fs::path default_data_folder(const std::optional<fs::path>& program_folder) {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    if (const char* const home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return (fs::path(home) / "Library" / "Application Support").lexically_normal();
    }
#endif
    return path_setting("data", program_folder);
}

core::Result<std::unique_ptr<Platform>> create(const core::Config& config) {
    const std::optional<fs::path> program_folder = find_program_folder();
    fs::path assets;
    fs::path archive;
    if (const std::optional<std::string_view> given =
            config.get_string("platform.headless.assets")) {
        const fs::path path = path_setting(*given, program_folder);
        (path.extension() == ".pak" ? archive : assets) = path;
    } else {
        std::error_code error;
        const fs::path packed = path_setting("assets.pak", program_folder);
        if (fs::is_regular_file(packed, error)) {
            archive = packed;
        } else {
            assets = path_setting("assets", program_folder);
        }
    }
    fs::path data;
    if (const std::optional<std::string_view> given = config.get_string("platform.headless.data")) {
        data = path_setting(*given, program_folder);
    } else {
        data = default_data_folder(program_folder);
    }
    const std::int64_t frame_limit = config.get_int("platform.headless.frame_limit").value_or(-1);
    fs::path health_file;
    if (const std::optional<std::string_view> given =
            config.get_string("platform.headless.health_file");
        given.has_value() && !given->empty()) {
        health_file = path_setting(*given, program_folder);
    }
    return std::unique_ptr<Platform>{std::make_unique<HeadlessPlatform>(
        program_folder, assets, archive, data, frame_limit, std::move(health_file))};
}

} // namespace

[[nodiscard]] core::Result<void> register_platform_headless(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Platform>{.name = "headless", .create = &create});
}

} // namespace dream::modules
