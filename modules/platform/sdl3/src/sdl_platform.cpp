#include "display_modes.h"
#include "dream/core/archive.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/platform/platform.h"
#include "http_post.h"
#include "websocket.h"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#if defined(SDL_PLATFORM_ANDROID)
#include <android/native_window.h>
#include <dlfcn.h>
#include <jni.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace platform;

// How often a paused program checks for app events. Short enough to feel instant on return.
constexpr Sint32 k_wait_slice_ms = 50;

core::Error sdl_error(core::ErrorCode code, std::string_view action) {
    return core::Error{code, std::format("{}: {}", action, SDL_GetError())};
}

Key offset_key(Key first, int offset) {
    return static_cast<Key>(static_cast<int>(first) + offset);
}

Key translate_scancode(SDL_Scancode scancode) {
    if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z) {
        return offset_key(Key::A, scancode - SDL_SCANCODE_A);
    }
    if (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9) {
        return offset_key(Key::Digit1, scancode - SDL_SCANCODE_1);
    }
    if (scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F12) {
        return offset_key(Key::F1, scancode - SDL_SCANCODE_F1);
    }

    switch (scancode) {
    case SDL_SCANCODE_0:
        return Key::Digit0;
    case SDL_SCANCODE_SPACE:
        return Key::Space;
    case SDL_SCANCODE_RETURN:
        return Key::Enter;
    case SDL_SCANCODE_ESCAPE:
        return Key::Escape;
    case SDL_SCANCODE_TAB:
        return Key::Tab;
    case SDL_SCANCODE_BACKSPACE:
        return Key::Backspace;
    case SDL_SCANCODE_DELETE:
        return Key::Delete;
    case SDL_SCANCODE_HOME:
        return Key::Home;
    case SDL_SCANCODE_END:
        return Key::End;
    case SDL_SCANCODE_LEFT:
        return Key::Left;
    case SDL_SCANCODE_RIGHT:
        return Key::Right;
    case SDL_SCANCODE_UP:
        return Key::Up;
    case SDL_SCANCODE_DOWN:
        return Key::Down;
    case SDL_SCANCODE_LSHIFT:
        return Key::LeftShift;
    case SDL_SCANCODE_RSHIFT:
        return Key::RightShift;
    case SDL_SCANCODE_LCTRL:
        return Key::LeftControl;
    case SDL_SCANCODE_RCTRL:
        return Key::RightControl;
    case SDL_SCANCODE_LALT:
        return Key::LeftAlt;
    case SDL_SCANCODE_RALT:
        return Key::RightAlt;
    case SDL_SCANCODE_AC_BACK:
        return Key::Back;
    default:
        return Key::Unknown;
    }
}

std::optional<PointerButton> translate_mouse_button(Uint8 button) {
    switch (button) {
    case SDL_BUTTON_LEFT:
        return PointerButton::Left;
    case SDL_BUTTON_RIGHT:
        return PointerButton::Right;
    case SDL_BUTTON_MIDDLE:
        return PointerButton::Middle;
    default:
        return std::nullopt;
    }
}

class SdlPlatform final : public Platform {
public:
    SdlPlatform(std::string organization, std::string application)
        : m_organization(std::move(organization)), m_application(std::move(application)) {
        SDL_AddEventWatch(&SdlPlatform::watch_app_event, this);
    }

    ~SdlPlatform() override {
        SDL_RemoveEventWatch(&SdlPlatform::watch_app_event, this);
#if defined(SDL_PLATFORM_APPLE)
        if (m_metal_view != nullptr) {
            SDL_Metal_DestroyView(m_metal_view);
        }
#endif
        if (m_window != nullptr) {
            SDL_DestroyWindow(m_window);
        }
        SDL_Quit();
    }

    SdlPlatform(const SdlPlatform&) = delete;
    SdlPlatform& operator=(const SdlPlatform&) = delete;

    core::Result<void> create_window(const WindowSettings& settings) override {
        SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
        if (settings.high_pixel_density) {
            flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
        }
#if defined(SDL_PLATFORM_APPLE)
        // Graphics on Apple platforms draw into a Metal layer, which Vulkan reaches through
        // MoltenVK. Only Apple's own video drivers have one: tests run with the dummy driver.
        const char* const driver = SDL_GetCurrentVideoDriver();
        const bool metal = driver != nullptr && (std::string_view(driver) == "cocoa" ||
                                                 std::string_view(driver) == "uikit");
        if (metal) {
            flags |= SDL_WINDOW_METAL;
        }
#endif
        // Phones and tablets: which ways up the game may be shown. SDL reads it as the window is
        // made, on iOS and Android alike; an iOS app's Info.plist names the same (ADR 0089).
        switch (settings.orientation) {
        case Orientation::Any:
            SDL_SetHint(SDL_HINT_ORIENTATIONS,
                        "LandscapeLeft LandscapeRight Portrait PortraitUpsideDown");
            break;
        case Orientation::Landscape:
            SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
            break;
        case Orientation::Portrait:
            SDL_SetHint(SDL_HINT_ORIENTATIONS, "Portrait");
            break;
        }
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
        // The window covers the screen either way: on phones SDL's full screen is about the bars.
        if (settings.hide_system_bars) {
            flags |= SDL_WINDOW_FULLSCREEN;
        }
#endif
        switch (settings.mode) {
        case WindowMode::Normal:
            break;
        case WindowMode::Background:
            // Shown without being activated, and never given the keyboard.
            SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
            flags |= SDL_WINDOW_NOT_FOCUSABLE;
            break;
        case WindowMode::Hidden:
            flags |= SDL_WINDOW_HIDDEN;
            break;
        }
        m_window = SDL_CreateWindow(settings.title.c_str(), static_cast<int>(settings.width),
                                    static_cast<int>(settings.height), flags);
        if (m_window == nullptr) {
            return sdl_error(core::ErrorCode::Unknown, "Could not create a window");
        }
#if defined(SDL_PLATFORM_APPLE)
        m_metal_view = metal ? SDL_Metal_CreateView(m_window) : nullptr;
        if (metal && m_metal_view == nullptr) {
            return sdl_error(core::ErrorCode::Unknown, "Could not create a Metal view");
        }
#endif
        return {};
    }

    SurfaceSize surface_size() const override {
        int width = 0;
        int height = 0;
        if (m_window != nullptr) {
            SDL_GetWindowSizeInPixels(m_window, &width, &height);
        }
        return SurfaceSize{static_cast<std::uint32_t>(std::max(width, 0)),
                           static_cast<std::uint32_t>(std::max(height, 0))};
    }

    NativeWindow native_window() const override {
        if (m_window == nullptr) {
            return {};
        }
        const SDL_PropertiesID properties = SDL_GetWindowProperties(m_window);

#if defined(SDL_PLATFORM_ANDROID)
        // Null while the app is in the background, because Android has taken the surface away.
        void* const window =
            SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
        return window != nullptr ? NativeWindow{AndroidWindow{window}} : NativeWindow{};
#elif defined(SDL_PLATFORM_WIN32)
        void* const window =
            SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
        void* const instance =
            SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
        return window != nullptr ? NativeWindow{Win32Window{instance, window}} : NativeWindow{};
#elif defined(SDL_PLATFORM_APPLE)
        (void)properties;
        void* const layer = m_metal_view != nullptr ? SDL_Metal_GetLayer(m_metal_view) : nullptr;
        return layer != nullptr ? NativeWindow{MetalLayer{layer}} : NativeWindow{};
#else
        return {};
#endif
    }

    float display_scale() const override {
        const float scale = m_window != nullptr ? SDL_GetWindowDisplayScale(m_window) : 0.0f;
        return scale > 0.0f ? scale : 1.0f;
    }

    SurfaceRect safe_area() const override {
        const SurfaceSize size = surface_size();
        SurfaceRect whole{0, 0, size.width, size.height};
        SDL_Rect area;
        if (m_window == nullptr || !SDL_GetWindowSafeArea(m_window, &area) || area.w <= 0 ||
            area.h <= 0) {
            return whole;
        }
        // SDL reports window units, which differ from pixels on high-DPI screens.
        const float density = SDL_GetWindowPixelDensity(m_window);
        const auto pixels = [density](int value) {
            return static_cast<std::int32_t>(std::lround(static_cast<float>(value) * density));
        };
        const std::int32_t left = std::clamp(pixels(area.x), 0, static_cast<std::int32_t>(size.width));
        const std::int32_t top = std::clamp(pixels(area.y), 0, static_cast<std::int32_t>(size.height));
        const std::int32_t right = std::clamp(pixels(area.x + area.w), left,
                                              static_cast<std::int32_t>(size.width));
        const std::int32_t bottom = std::clamp(pixels(area.y + area.h), top,
                                               static_cast<std::int32_t>(size.height));
        return SurfaceRect{left, top, static_cast<std::uint32_t>(right - left),
                           static_cast<std::uint32_t>(bottom - top)};
    }

    void set_text_input(const std::optional<TextInput>& input) override {
        if (m_window == nullptr || input == m_text_input) {
            return;
        }
        const std::optional<TextInput> before = std::exchange(m_text_input, input);
        if (!input.has_value()) {
            if (has_screen_keyboard() && SDL_ScreenKeyboardShown(m_window)) {
                m_keyboard_hiding = true;
            }
            SDL_StopTextInput(m_window);
            return;
        }
        // SDL takes the area in window units. UIKit keeps it clear of the keyboard by itself.
        const float density = std::max(SDL_GetWindowPixelDensity(m_window), 0.01f);
        const auto units = [density](auto pixels) {
            return static_cast<int>(std::lround(static_cast<float>(pixels) / density));
        };
        const SDL_Rect area{units(input->area.x), units(input->area.y), units(input->area.width),
                            units(input->area.height)};
        SDL_SetTextInputArea(m_window, &area, 0);
        if (!before.has_value()) {
            // SDL shows nothing until the last keyboard has gone.
            if (!m_keyboard_hiding) {
                start_text_input();
            }
            return;
        }
        const bool same_field = before->field == input->field && before->kind == input->kind &&
                                before->multiline == input->multiline;
#if defined(SDL_PLATFORM_ANDROID)
        if (SDL_ScreenKeyboardShown(m_window)) {
            move_text_input(area, !same_field);
            return;
        }
#endif
        if (!same_field && !m_keyboard_hiding) {
            start_text_input();
        }
    }

    bool supports_mouse_capture() const override {
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
        return false;
#else
        return true;
#endif
    }

    void set_mouse_captured(bool captured) override {
        if (m_window == nullptr || !supports_mouse_capture()) {
            return;
        }
        if (!SDL_SetWindowRelativeMouseMode(m_window, captured)) {
            DREAM_LOG_WARNING("SDL could not {} the mouse: {}", captured ? "capture" : "let go of",
                              SDL_GetError());
        }
    }

    // On desktops SDL may still show the system's own, as Windows does on a tablet without keys.
    bool has_screen_keyboard() const override {
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
        return SDL_HasScreenKeyboardSupport();
#else
        return false;
#endif
    }

    std::optional<Event> poll_event() override {
        SDL_PumpEvents();
        if (std::optional<Event> pending = take_pending()) {
            return pending;
        }

        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            translate_into_pending(event);
            if (std::optional<Event> pending = take_pending()) {
                return pending;
            }
        }
        return take_pending();
    }

    Event wait_event() override {
        while (true) {
            if (std::optional<Event> pending = take_pending()) {
                return *std::move(pending);
            }

            // SDL_WaitEvent would never wake for the app events, which skip SDL's queue.
            SDL_Event event;
            if (SDL_WaitEventTimeout(&event, k_wait_slice_ms)) {
                translate_into_pending(event);
            }
        }
    }

    core::Result<std::vector<std::byte>> read_file(FileRoot root, std::string_view path) override {
#if !defined(SDL_PLATFORM_ANDROID)
        // A packaged game has its assets in assets.pak next to the program, read in place of an
        // assets folder.
        if (root == FileRoot::Assets) {
            if (core::ArchiveReader* const archive = asset_archive()) {
                return archive->read(path);
            }
        }
#endif
        const core::Result<std::string> full_path = resolve(root, path);
        if (!full_path.has_value()) {
            return full_path.error();
        }

        std::size_t size = 0;
        void* const data = SDL_LoadFile(full_path.value().c_str(), &size);
        if (data == nullptr) {
            const std::string problem = SDL_GetError();
            return core::Error{is_there(root, full_path.value()) ? core::ErrorCode::IoError
                                                                 : core::ErrorCode::NotFound,
                               std::format("Could not read '{}': {}", path, problem)};
        }

        const auto* const bytes = static_cast<const std::byte*>(data);
        std::vector<std::byte> contents(bytes, bytes + size);
        SDL_free(data);
        return contents;
    }

    core::Result<std::vector<std::byte>> read_file_part(FileRoot root, std::string_view path,
                                                        std::uint64_t offset,
                                                        std::size_t size) override {
#if !defined(SDL_PLATFORM_ANDROID)
        if (root == FileRoot::Assets) {
            if (core::ArchiveReader* const archive = asset_archive()) {
                return archive->read_part(path, offset, size);
            }
        }
#endif
        const core::Result<std::string> full_path = resolve(root, path);
        if (!full_path.has_value()) {
            return full_path.error();
        }
        SDL_IOStream* const file = SDL_IOFromFile(full_path.value().c_str(), "rb");
        if (file == nullptr) {
            const std::string problem = SDL_GetError();
            return core::Error{is_there(root, full_path.value()) ? core::ErrorCode::IoError
                                                                 : core::ErrorCode::NotFound,
                               std::format("Could not read '{}': {}", path, problem)};
        }
        const Sint64 length = SDL_GetIOSize(file);
        const bool holds = length >= 0 && offset <= static_cast<std::uint64_t>(length) &&
                           size <= static_cast<std::uint64_t>(length) - offset;
        std::vector<std::byte> contents(holds ? size : 0);
        const bool read = holds &&
                          SDL_SeekIO(file, static_cast<Sint64>(offset), SDL_IO_SEEK_SET) >= 0 &&
                          SDL_ReadIO(file, contents.data(), size) == size;
        SDL_CloseIO(file);
        if (!read) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Could not read a part of '{}'", path)};
        }
        return contents;
    }

    // Desktops only: on phones and tablets the game always fills the screen, and SDL's dummy and
    // offscreen drivers, which tests use, have no screen to take.
    bool supports_display_modes() const override {
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
        return false;
#else
        const char* const driver = SDL_GetCurrentVideoDriver();
        return m_window != nullptr && driver != nullptr && std::string_view(driver) != "dummy" &&
               std::string_view(driver) != "offscreen";
#endif
    }

    std::vector<Resolution> fullscreen_resolutions() const override {
        std::vector<Resolution> resolutions;
        if (!supports_display_modes()) {
            return resolutions;
        }
        for (const SDL_DisplayMode& mode : display_modes()) {
            const Resolution resolution = sdl3::to_resolution(mode);
            // A screen lists a size once for each pixel format it has; one is enough here.
            if (std::ranges::find(resolutions, resolution) == resolutions.end()) {
                resolutions.push_back(resolution);
            }
        }
        return resolutions;
    }

    std::optional<DisplayMode> display_mode() const override {
        if (!supports_display_modes()) {
            return std::nullopt;
        }
        if ((SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) == 0) {
            return DisplayMode::Windowed;
        }
        return SDL_GetWindowFullscreenMode(m_window) != nullptr ? DisplayMode::Fullscreen
                                                                : DisplayMode::Borderless;
    }

    core::Result<void> set_display_mode(DisplayMode mode, Resolution size) override {
        if (!supports_display_modes()) {
            return Platform::set_display_mode(mode, size);
        }
        switch (mode) {
        case DisplayMode::Windowed:
            if (!SDL_SetWindowFullscreen(m_window, false)) {
                return sdl_error(core::ErrorCode::Unknown, "Could not leave full screen");
            }
            if (size.width != 0 && size.height != 0) {
                SDL_SetWindowSize(m_window, static_cast<int>(size.width),
                                  static_cast<int>(size.height));
                SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
            }
            break;
        case DisplayMode::Borderless:
            // No mode: the window covers the screen at the desktop's resolution.
            if (!SDL_SetWindowFullscreenMode(m_window, nullptr) ||
                !SDL_SetWindowFullscreen(m_window, true)) {
                return sdl_error(core::ErrorCode::Unknown, "Could not cover the screen");
            }
            break;
        case DisplayMode::Fullscreen: {
            const std::vector<SDL_DisplayMode> modes = display_modes();
            if (modes.empty()) {
                return core::Error{core::ErrorCode::Unknown, "The screen lists no modes"};
            }
            const SDL_DisplayMode* const chosen = sdl3::find_mode(modes, size);
            if (chosen == nullptr) {
                return core::Error{
                    core::ErrorCode::InvalidArgument,
                    std::format("The screen has no {}x{} mode", size.width, size.height)};
            }
            if (!SDL_SetWindowFullscreenMode(m_window, chosen) ||
                !SDL_SetWindowFullscreen(m_window, true)) {
                return sdl_error(core::ErrorCode::Unknown, "Could not take the screen");
            }
            break;
        }
        }
        // Waits for the window system to finish, so the new size is known when this returns.
        SDL_SyncWindow(m_window);
        return {};
    }

    std::vector<std::string> preferred_languages() const override {
        std::vector<std::string> languages;
        int count = 0;
        SDL_Locale** const locales = SDL_GetPreferredLocales(&count);
        if (locales == nullptr) {
            return languages;
        }
        for (int index = 0; index < count; ++index) {
            const SDL_Locale* const locale = locales[index];
            if (locale == nullptr || locale->language == nullptr) {
                continue;
            }
            std::string tag = locale->language;
            if (locale->country != nullptr && locale->country[0] != '\0') {
                tag += '-';
                tag += locale->country;
            }
            languages.push_back(std::move(tag));
        }
        SDL_free(static_cast<void*>(locales));
        return languages;
    }

    std::optional<bool> on_battery() override {
        int percent = 0;
        switch (SDL_GetPowerInfo(nullptr, &percent)) {
        case SDL_POWERSTATE_ON_BATTERY:
            return true;
        case SDL_POWERSTATE_NO_BATTERY:
        case SDL_POWERSTATE_CHARGING:
        case SDL_POWERSTATE_CHARGED:
            return false;
        default:
            return std::nullopt;
        }
    }

    // Android 11 and up let a window ask for a refresh rate. Looked up when called, since the
    // engine supports Android 10, which lacks it.
    void set_frame_rate_hint(float frames_per_second) override {
#if defined(SDL_PLATFORM_ANDROID)
        if (m_window == nullptr) {
            return;
        }
        auto* const native = static_cast<ANativeWindow*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(m_window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        using SetFrameRate = std::int32_t (*)(ANativeWindow*, float, std::int8_t);
        static const auto set_frame_rate =
            reinterpret_cast<SetFrameRate>(dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate"));
        if (native != nullptr && set_frame_rate != nullptr) {
            // ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT.
            static_cast<void>(set_frame_rate(native, frames_per_second, 0));
        }
#else
        static_cast<void>(frames_per_second);
#endif
    }

    core::Result<platform::HttpResponse> post_http(const platform::HttpRequest& request) override {
        return sdl3::post_http(request);
    }

    core::Result<std::unique_ptr<platform::WebSocket>>
    open_websocket(const platform::WebSocketRequest& request) override {
        return sdl3::open_websocket(request);
    }

    std::optional<std::string> program_folder() const override {
#if defined(SDL_PLATFORM_ANDROID)
        return std::nullopt;
#else
        const char* const base = SDL_GetBasePath();
        return base == nullptr ? std::nullopt : std::optional<std::string>(base);
#endif
    }

    // Modification times, in nanoseconds. Assets inside the APK or an archive have none.
    std::optional<std::int64_t> file_version(FileRoot root, std::string_view path) override {
#if defined(SDL_PLATFORM_ANDROID)
        if (root == FileRoot::Assets) {
            return std::nullopt;
        }
#else
        if (root == FileRoot::Assets && asset_archive() != nullptr) {
            return std::nullopt;
        }
#endif
        const core::Result<std::string> full_path = resolve(root, path);
        if (!full_path.has_value()) {
            return std::nullopt;
        }
        SDL_PathInfo info{};
        if (!SDL_GetPathInfo(full_path.value().c_str(), &info) ||
            info.type != SDL_PATHTYPE_FILE) {
            return 0;
        }
        // Never 0, which means a missing file.
        return info.modify_time != 0 ? info.modify_time : 1;
    }

    core::Result<void> write_user_file(std::string_view path,
                                       std::span<const std::byte> data) override {
        const core::Result<std::string> full_path = resolve(FileRoot::User, path);
        if (!full_path.has_value()) {
            return full_path.error();
        }

        const std::string& target = full_path.value();
        const std::string parent = target.substr(0, target.find_last_of('/'));
        if (!SDL_CreateDirectory(parent.c_str())) {
            return sdl_error(core::ErrorCode::IoError,
                             std::format("Could not create the folder for '{}'", path));
        }

        // Writing to a temporary name first means a crash can't leave a half-written file.
        const std::string temporary = target + ".tmp";
        std::string failed;
        if (!save_file(temporary, data)) {
            failed = "write";
        } else if (!SDL_RenamePath(temporary.c_str(), target.c_str())) {
            failed = "replace";
        } else {
            return {};
        }
        const core::Error error =
            sdl_error(core::ErrorCode::IoError, std::format("Could not {} '{}'", failed, path));
        SDL_RemovePath(temporary.c_str());
        return error;
    }

private:
    // As SDL_SaveFile, which doesn't tell when closing the file fails. The last of the data is only
    // written then, so on a full disk half a file would pass for a whole one.
    static bool save_file(const std::string& full_path, std::span<const std::byte> data) {
        SDL_IOStream* const stream = SDL_IOFromFile(full_path.c_str(), "wb");
        if (stream == nullptr) {
            return false;
        }
        const bool written = SDL_WriteIO(stream, data.data(), data.size()) == data.size();
        return SDL_CloseIO(stream) && written;
    }

    // Whether a file that couldn't be read exists. Not asked of an APK's, which nothing else holds.
    static bool is_there([[maybe_unused]] FileRoot root, const std::string& full_path) {
#if defined(SDL_PLATFORM_ANDROID)
        if (root == FileRoot::Assets) {
            return false;
        }
#endif
        return SDL_GetPathInfo(full_path.c_str(), nullptr);
    }

    core::Result<std::string> resolve(FileRoot root, std::string_view path) {
        if (root == FileRoot::User) {
            return user_root(path);
        }

#if defined(SDL_PLATFORM_ANDROID)
        // SDL looks up relative paths inside the APK.
        return std::string(path);
#else
        const char* const base = SDL_GetBasePath();
        if (base == nullptr) {
            return sdl_error(core::ErrorCode::IoError, "Could not find the program's folder");
        }
        return std::format("{}assets/{}", base, path);
#endif
    }

#if !defined(SDL_PLATFORM_ANDROID)
    // Looked for once, at the first asset read.
    core::ArchiveReader* asset_archive() {
        if (!m_archive_checked) {
            m_archive_checked = true;
            if (const char* const base = SDL_GetBasePath()) {
                core::Result<core::ArchiveReader> archive =
                    core::ArchiveReader::open(std::format("{}assets.pak", base));
                if (archive.has_value()) {
                    DREAM_LOG_INFO("Reading assets from assets.pak, {} files",
                                   archive.value().file_count());
                    m_archive.emplace(std::move(archive).value());
                } else if (archive.error().code != core::ErrorCode::NotFound) {
                    DREAM_LOG_ERROR("{}; reading the assets folder instead",
                                    archive.error().message);
                }
            }
        }
        return m_archive.has_value() ? &*m_archive : nullptr;
    }
#endif

    core::Result<std::string> user_root(std::string_view path) {
        if (m_user_root.empty()) {
            char* const root = SDL_GetPrefPath(m_organization.c_str(), m_application.c_str());
            if (root == nullptr) {
                return sdl_error(core::ErrorCode::IoError, "Could not find user storage");
            }
            m_user_root = root;
            SDL_free(root);
            std::ranges::replace(m_user_root, '\\', '/');
        }
        return std::format("{}{}", m_user_root, path);
    }

    // SDL never queues the app lifecycle events. It only hands them to event watchers, from inside
    // its event pump on Android and possibly from another thread elsewhere.
    static bool SDLCALL watch_app_event(void* user_data, SDL_Event* event) {
        auto* const self = static_cast<SdlPlatform*>(user_data);
        switch (event->type) {
        case SDL_EVENT_TERMINATING:
            self->push_pending(QuitRequested{});
            break;
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            self->push_pending(AppPaused{});
            break;
        case SDL_EVENT_DID_ENTER_BACKGROUND:
            self->push_pending(SurfaceLost{});
            break;
        case SDL_EVENT_WILL_ENTER_FOREGROUND:
            self->push_pending(SurfaceRestored{});
            break;
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            self->push_pending(AppResumed{});
            break;
        case SDL_EVENT_LOW_MEMORY:
            self->push_pending(LowMemory{});
            break;
        default:
            break;
        }
        return true;
    }

    // Starts typing in m_text_input's field, with the keyboard that suits it.
    void start_text_input() {
        const SDL_PropertiesID properties = SDL_CreateProperties();
        SDL_TextInputType type = SDL_TEXTINPUT_TYPE_TEXT;
        switch (m_text_input->kind) {
        case TextInput::Kind::Text:
            break;
        case TextInput::Kind::Email:
            type = SDL_TEXTINPUT_TYPE_TEXT_EMAIL;
            break;
        case TextInput::Kind::Number:
            type = SDL_TEXTINPUT_TYPE_NUMBER;
            break;
        case TextInput::Kind::Password:
            type = SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_HIDDEN;
            break;
        }
        const bool prose = m_text_input->kind == TextInput::Kind::Text;
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTINPUT_TYPE_NUMBER, type);
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER,
                              prose ? SDL_CAPITALIZE_SENTENCES : SDL_CAPITALIZE_NONE);
        SDL_SetBooleanProperty(properties, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, prose);
        SDL_SetBooleanProperty(properties, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN,
                               m_text_input->multiline);
#if defined(SDL_PLATFORM_ANDROID)
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTINPUT_ANDROID_INPUTTYPE_NUMBER,
                              android_input_type(*m_text_input));
#endif
        SDL_StartTextInputWithProperties(m_window, properties);
        SDL_DestroyProperties(properties);
        m_text_started = SDL_GetTicks();
    }

#if defined(SDL_PLATFORM_ANDROID)
    // As android.text.InputType has them.
    static int android_input_type(const TextInput& input) {
        constexpr int k_text = 0x1;
        constexpr int k_number = 0x2;
        constexpr int k_sentences = 0x4000;
        constexpr int k_autocorrect = 0x8000;
        constexpr int k_multiline = 0x20000;
        constexpr int k_email = 0x20;
        constexpr int k_password = 0x80;
        const int lines = input.multiline ? k_multiline : 0;
        switch (input.kind) {
        case TextInput::Kind::Email:
            return k_text | k_email | lines;
        case TextInput::Kind::Number:
            return k_number;
        case TextInput::Kind::Password:
            return k_text | k_password;
        case TextInput::Kind::Text:
            break;
        }
        return k_text | k_sentences | k_autocorrect | lines;
    }

    // Tells the keyboard showing that the field moved, or that typing goes to another, which SDL
    // does only by hiding it and showing it again.
    void move_text_input(const SDL_Rect& area, bool another_field) {
        auto* const env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        auto* const activity = static_cast<jobject>(SDL_GetAndroidActivity());
        if (env == nullptr || activity == nullptr) {
            return;
        }
        jclass const type = env->GetObjectClass(activity);
        jmethodID const move = env->GetStaticMethodID(type, "moveTextInput", "(IIIIIZ)V");
        if (move != nullptr) {
            env->CallStaticVoidMethod(type, move, android_input_type(*m_text_input), area.x,
                                      area.y, area.w, area.h,
                                      static_cast<jboolean>(another_field));
        }
        // A game's own activity may lack it.
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(type);
        env->DeleteLocalRef(activity);
    }
#endif

    // The system's keyboard left the screen: because it was told to, or because the player put it
    // away.
    std::optional<Event> keyboard_hidden() {
        if (!has_screen_keyboard()) {
            return std::nullopt;
        }
        if (std::exchange(m_keyboard_hiding, false)) {
            // A field may have been waiting for the last one's keyboard to go.
            if (m_text_input.has_value()) {
                start_text_input();
            }
            return std::nullopt;
        }
        // Android may tell of the last one leaving again, just after the next one was asked for.
        constexpr Uint64 k_settling_ms = 400;
        if (!m_text_input.has_value() || SDL_GetTicks() - m_text_started < k_settling_ms) {
            return std::nullopt;
        }
        m_text_input.reset();
        SDL_StopTextInput(m_window);
        return TextInputClosed{};
    }

    void push_pending(Event event) {
        const std::lock_guard lock(m_pending_mutex);
        m_pending.push_back(std::move(event));
    }

    std::optional<Event> take_pending() {
        const std::lock_guard lock(m_pending_mutex);
        if (m_pending.empty()) {
            return std::nullopt;
        }
        Event event = std::move(m_pending.front());
        m_pending.pop_front();
        return event;
    }

    // The window's screen's full screen modes, copied out of SDL's list, in order_modes' order.
    std::vector<SDL_DisplayMode> display_modes() const {
        std::vector<SDL_DisplayMode> modes;
        const SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
        int count = 0;
        SDL_DisplayMode** const listed =
            display != 0 ? SDL_GetFullscreenDisplayModes(display, &count) : nullptr;
        if (listed == nullptr) {
            return modes;
        }
        for (int index = 0; index < count; ++index) {
            if (listed[index] != nullptr) {
                modes.push_back(*listed[index]);
            }
        }
        SDL_free(static_cast<void*>(listed));
        return sdl3::order_modes(std::move(modes), SDL_GetDesktopDisplayMode(display));
    }

    void translate_into_pending(const SDL_Event& event) {
        if (std::optional<Event> translated = translate(event)) {
            push_pending(*std::move(translated));
        }
    }

    std::optional<Event> translate(const SDL_Event& event) {
        switch (event.type) {
        case SDL_EVENT_QUIT:
            return QuitRequested{};

#if !defined(SDL_PLATFORM_ANDROID)
        // Android reports these through the background events above.
        case SDL_EVENT_WINDOW_MINIMIZED:
            return AppPaused{};
        case SDL_EVENT_WINDOW_RESTORED:
            return AppResumed{};
#endif

        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            return SurfaceResized{surface_size()};

#if !defined(SDL_PLATFORM_ANDROID) && !defined(SDL_PLATFORM_IOS)
        // Also from the system's controls, such as a Mac's green button (ADR 0107). Full screen
        // without a mode of its own is Borderless: on a Mac, a space of its own.
        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
            return DisplayModeChanged{display_mode().value_or(DisplayMode::Borderless)};
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
            return DisplayModeChanged{DisplayMode::Windowed};
#endif

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const Key key = translate_scancode(event.key.scancode);
            if (event.key.repeat || key == Key::Unknown) {
                return std::nullopt;
            }
            return KeyChanged{key, event.key.down};
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const std::optional<PointerButton> button = translate_mouse_button(event.button.button);
            if (!button.has_value()) {
                return std::nullopt;
            }
            return PointerButtonChanged{*button, event.button.down};
        }

        case SDL_EVENT_MOUSE_MOTION: {
            // SDL reports the mouse in window units, which differ from pixels on high-DPI screens.
            const float density = m_window != nullptr ? SDL_GetWindowPixelDensity(m_window) : 1.0f;
            PointerMoved moved{event.motion.x * density, event.motion.y * density};
            if (m_window != nullptr && SDL_GetWindowRelativeMouseMode(m_window)) {
                moved.moved_x = event.motion.xrel;
                moved.moved_y = event.motion.yrel;
            }
            return moved;
        }

        case SDL_EVENT_MOUSE_WHEEL: {
            const float flip = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
            return PointerWheel{event.wheel.x * flip, event.wheel.y * flip};
        }

        case SDL_EVENT_TEXT_INPUT:
            return TextEntered{std::string(event.text.text != nullptr ? event.text.text : "")};

        case SDL_EVENT_SCREEN_KEYBOARD_HIDDEN:
            return keyboard_hidden();

        case SDL_EVENT_FINGER_DOWN:
            ++m_fingers_down;
            if (m_fingers_down != 1) {
                return std::nullopt;
            }
            // Report where the finger is before reporting the press.
            push_pending(finger_position(event));
            return PointerButtonChanged{PointerButton::Touch, true};

        case SDL_EVENT_FINGER_MOTION:
            return m_fingers_down == 1 ? std::optional<Event>(finger_position(event))
                                       : std::nullopt;

        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            m_fingers_down = std::max(m_fingers_down - 1, 0);
            if (m_fingers_down != 0) {
                return std::nullopt;
            }
            return PointerButtonChanged{PointerButton::Touch, false};

        default:
            return std::nullopt;
        }
    }

    Event finger_position(const SDL_Event& event) const {
        const SurfaceSize size = surface_size();
        return PointerMoved{event.tfinger.x * static_cast<float>(size.width),
                            event.tfinger.y * static_cast<float>(size.height)};
    }

    std::string m_organization;
    std::string m_application;
    std::string m_user_root;
#if !defined(SDL_PLATFORM_ANDROID)
    std::optional<core::ArchiveReader> m_archive;
    bool m_archive_checked = false;
#endif
    SDL_Window* m_window = nullptr;
#if defined(SDL_PLATFORM_APPLE)
    // The view whose Metal layer the graphics device draws into, made with the window.
    SDL_MetalView m_metal_view = nullptr;
#endif
    std::mutex m_pending_mutex;
    std::deque<Event> m_pending;
    int m_fingers_down = 0;
    // The field typed in, whether the last keyboard is still leaving, and when typing started.
    std::optional<TextInput> m_text_input;
    bool m_keyboard_hiding = false;
    Uint64 m_text_started = 0;
};

core::Result<std::unique_ptr<Platform>> create(const core::Config& config) {
    SDL_SetMainReady();

    // By default SDL freezes the program inside its event functions while on Android's background,
    // so the game would only hear about the pause after coming back.
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");

    // Touches are reported as touches, so they don't also arrive as mouse clicks.
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        return sdl_error(core::ErrorCode::Unknown, "Could not start SDL");
    }

    return std::unique_ptr<Platform>{std::make_unique<SdlPlatform>(
        std::string(config.get_string("app.organization").value_or("DreamEngine")),
        std::string(config.get_string("app.name").value_or("DreamGame")))};
}

} // namespace

[[nodiscard]] core::Result<void> register_platform_sdl3(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Platform>{.name = "sdl3", .create = &create});
}

} // namespace dream::modules
