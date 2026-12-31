#pragma once

#include "dream/platform/platform.h"

#include <algorithm>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime::tests {

// One step of a script: an event, or std::nullopt for "no more events this frame".
using Step = std::optional<platform::Event>;
inline constexpr std::nullopt_t k_end_of_frame = std::nullopt;

// Plays back a fixed list of events, then asks to quit. Shared state lives in a struct the test
// keeps, because the App takes ownership of the platform.
struct FakeState {
    std::deque<Step> script;
    int wait_calls = 0;
    std::optional<platform::WindowSettings> window;
    platform::SurfaceSize size{640, 480};
    platform::NativeWindow native_window;
    float display_scale = 1.0f;
    std::optional<platform::SurfaceRect> safe_area;
    // Whether typing is on, in which field, and whether the system has an on-screen keyboard.
    bool text_input = false;
    platform::TextInput text_field;
    bool screen_keyboard = false;
    std::map<std::string, std::vector<std::byte>, std::less<>> assets;
    std::map<std::string, std::vector<std::byte>, std::less<>> user_files;
    // User files that exist and can't be read, as while another program holds them.
    std::vector<std::string> unreadable;
    // What file_version reports for assets, once a test turns it on: the version given here, 1 for
    // other assets that exist, and 0 for missing ones. Off, it reports nothing, as an APK does.
    bool reports_versions = false;
    std::map<std::string, std::int64_t, std::less<>> asset_versions;
    // What program_folder reports, nothing unless a test sets it.
    std::optional<std::string> program_folder;
    // Display modes: whether the platform has them, the screen's resolutions, and each mode set,
    // in order. Setting a Fullscreen size not listed fails, as on a real screen.
    bool display_modes = false;
    std::vector<platform::Resolution> resolutions;
    std::vector<std::pair<platform::DisplayMode, platform::Resolution>> display_mode_calls;
    // The window's, as set or as the system's own controls would change it.
    platform::DisplayMode display_mode = platform::DisplayMode::Windowed;
    // What preferred_languages reports, empty unless a test sets it.
    std::vector<std::string> preferred_languages;
    // What on_battery reports, and the refresh rates asked of the display, in order.
    std::optional<bool> on_battery;
    std::vector<float> frame_rate_hints;
    // Whether there is a mouse to capture, and each time it was captured or let go of.
    bool has_mouse = true;
    std::vector<bool> mouse_captures;
    // What post_http answers, and the URLs it was sent, in order.
    int http_status = 200;
    bool http_offline = false;
    std::vector<std::string> http_urls;
};

class FakePlatform final : public platform::Platform {
public:
    explicit FakePlatform(FakeState& state) : m_state(state) {}

    core::Result<void> create_window(const platform::WindowSettings& settings) override {
        m_state.window = settings;
        return {};
    }

    platform::SurfaceSize surface_size() const override {
        return m_state.size;
    }

    platform::NativeWindow native_window() const override {
        return m_state.native_window;
    }

    float display_scale() const override {
        return m_state.display_scale;
    }

    void set_text_input(const std::optional<platform::TextInput>& input) override {
        m_state.text_input = input.has_value();
        m_state.text_field = input.value_or(platform::TextInput{});
    }

    bool has_screen_keyboard() const override {
        return m_state.screen_keyboard;
    }

    platform::SurfaceRect safe_area() const override {
        return m_state.safe_area.value_or(
            platform::SurfaceRect{0, 0, m_state.size.width, m_state.size.height});
    }

    std::optional<platform::Event> poll_event() override {
        if (m_state.script.empty()) {
            return platform::QuitRequested{};
        }
        Step step = std::move(m_state.script.front());
        m_state.script.pop_front();
        return step;
    }

    platform::Event wait_event() override {
        ++m_state.wait_calls;
        while (!m_state.script.empty()) {
            Step step = std::move(m_state.script.front());
            m_state.script.pop_front();
            if (step.has_value()) {
                return *step;
            }
        }
        return platform::QuitRequested{};
    }

    core::Result<std::vector<std::byte>> read_file(platform::FileRoot root,
                                                   std::string_view path) override {
        if (root == platform::FileRoot::User &&
            std::ranges::find(m_state.unreadable, path) != m_state.unreadable.end()) {
            return core::Error{core::ErrorCode::IoError, std::format("Could not read '{}'", path)};
        }
        const auto& files = root == platform::FileRoot::Assets ? m_state.assets : m_state.user_files;
        const auto file = files.find(path);
        if (file == files.end()) {
            return core::Error{core::ErrorCode::NotFound, std::format("Not found: {}", path)};
        }
        return file->second;
    }

    bool supports_mouse_capture() const override {
        return m_state.has_mouse;
    }

    void set_mouse_captured(bool captured) override {
        m_state.mouse_captures.push_back(captured);
    }

    bool supports_display_modes() const override {
        return m_state.display_modes;
    }

    std::vector<platform::Resolution> fullscreen_resolutions() const override {
        if (!m_state.display_modes) {
            return {};
        }
        return m_state.resolutions;
    }

    core::Result<void> set_display_mode(platform::DisplayMode mode,
                                        platform::Resolution size) override {
        if (!m_state.display_modes) {
            return Platform::set_display_mode(mode, size);
        }
        if (mode == platform::DisplayMode::Fullscreen && size.width != 0 &&
            std::ranges::none_of(m_state.resolutions, [&](const platform::Resolution& listed) {
                return listed.width == size.width && listed.height == size.height;
            })) {
            return core::Error{core::ErrorCode::InvalidArgument, "No such resolution"};
        }
        m_state.display_mode_calls.emplace_back(mode, size);
        m_state.display_mode = mode;
        return {};
    }

    std::optional<platform::DisplayMode> display_mode() const override {
        return m_state.display_modes ? std::optional(m_state.display_mode) : std::nullopt;
    }

    std::vector<std::string> preferred_languages() const override {
        return m_state.preferred_languages;
    }

    std::optional<bool> on_battery() override {
        return m_state.on_battery;
    }

    core::Result<platform::HttpResponse> post_http(const platform::HttpRequest& request) override {
        m_state.http_urls.push_back(request.url);
        if (m_state.http_offline) {
            return core::Error{core::ErrorCode::IoError, "offline"};
        }
        return platform::HttpResponse{.status = m_state.http_status, .body = {}};
    }

    void set_frame_rate_hint(float frames_per_second) override {
        m_state.frame_rate_hints.push_back(frames_per_second);
    }

    std::optional<std::string> program_folder() const override {
        return m_state.program_folder;
    }

    std::optional<std::int64_t> file_version(platform::FileRoot root,
                                             std::string_view path) override {
        if (!m_state.reports_versions || root != platform::FileRoot::Assets) {
            return std::nullopt;
        }
        if (const auto version = m_state.asset_versions.find(path);
            version != m_state.asset_versions.end()) {
            return version->second;
        }
        return m_state.assets.contains(path) ? 1 : 0;
    }

    core::Result<void> write_user_file(std::string_view path,
                                       std::span<const std::byte> data) override {
        m_state.user_files.insert_or_assign(std::string(path),
                                            std::vector<std::byte>(data.begin(), data.end()));
        return {};
    }

private:
    FakeState& m_state;
};

} // namespace dream::runtime::tests
