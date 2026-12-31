#pragma once

#include "dream/core/result.h"
#include "dream/platform/event.h"
#include "dream/platform/native_window.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::platform {

// How a window shows itself on a desktop. Ignored where the window always fills the screen, such
// as on Android.
enum class WindowMode : std::uint8_t {
    // Shown, and given the keyboard, as a game should be.
    Normal,
    // Shown, but never takes the keyboard or comes to the front, so an unattended run, such as a
    // screenshot check, doesn't interrupt whoever is using the computer.
    Background,
    // Never shown. Drawing and screenshots still work where the graphics backend allows it.
    Hidden,
};

// Which ways up a phone or tablet shows the game (ADR 0089). Ignored on desktops.
enum class Orientation : std::uint8_t {
    // Turns with the device: landscape either way, and portrait.
    Any,
    // Landscape either way, turning between the two.
    Landscape,
    // Portrait, the right way up.
    Portrait,
};

struct WindowSettings {
    std::string title;

    // Ignored where the window always fills the screen, such as on Android.
    std::uint32_t width = 1280;
    std::uint32_t height = 720;
    WindowMode mode = WindowMode::Normal;

    // Whether the window draws at the screen's full resolution where it has more pixels than window
    // units, as Retina displays do: a 960x540 window there is 1920x1080 pixels. Off draws one pixel
    // a unit, which the system scales up, as screenshots compared with a reference need.
    bool high_pixel_density = true;

    Orientation orientation = Orientation::Any;

    // Whether a phone's status and navigation bars are hidden while the game is shown (ADR 0155).
    // The player brings them back for a moment by swiping from the screen's edge. Ignored on
    // desktops.
    bool hide_system_bars = false;
};

// A resolution the screen offers for Fullscreen, in pixels.
struct Resolution {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // Times a second the screen refreshes at; 0 when the platform doesn't say.
    float refresh_rate = 0.0f;

    friend bool operator==(const Resolution&, const Resolution&) = default;
};

enum class FileRoot : std::uint8_t {
    Assets, // Read-only files shipped with the game. Inside the APK on Android.
    User,   // Writable storage that survives between runs.
};

// The operating system, as seen by the engine: a window, its events and file storage.
//
// All functions must be called from the thread that created the Platform.
// An HTTPS request a platform sends for the engine, such as a crash report's upload (ADR 0043).
// Errors, which games log, name its URL without the query, as those of a WebSocketRequest do: it
// may hold a player's session or a server's key (ADR 0139).
struct HttpRequest {
    std::string url;
    // Name and value of each header, such as {"Content-Type", "application/json"}.
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<std::byte> body;
    // How long to wait for the server, for connecting and for its answer each.
    std::uint32_t timeout_seconds = 20;
};

struct HttpResponse {
    // The HTTP status, such as 200.
    int status = 0;
    std::string body;
};

// A WebSocket a platform opens for the engine (ADR 0133), such as online services' realtime one.
struct WebSocketRequest {
    // ws:// or wss://; http:// and https:// are taken as those.
    std::string url;
    // Name and value of each header sent with the opening request.
    std::vector<std::pair<std::string, std::string>> headers;
    // How long to wait for the server while opening it.
    std::uint32_t timeout_seconds = 20;
};

// Text messages each way over a WebSocket. Pings are answered without the engine seeing them.
class WebSocket {
public:
    WebSocket() = default;
    virtual ~WebSocket() = default;
    WebSocket(const WebSocket&) = delete;
    WebSocket& operator=(const WebSocket&) = delete;

    // Sends one text message. From any thread, though not from two at once.
    [[nodiscard]] virtual core::Result<void> send_text(std::string_view text) = 0;
    // Waits for the next message, up to 1 MB: an error once the socket closed or broke. From one
    // thread at a time.
    [[nodiscard]] virtual core::Result<std::string> receive() = 0;
    // Closes the socket, from any thread, which ends a receive that is waiting. Destroy it only
    // once no receive is waiting.
    virtual void close() = 0;
};

// The text field being typed in, for the system's keyboard to suit it and not hide it (ADR 0104).
struct TextInput {
    // What the field holds, which a touch screen's keyboard offers the keys for.
    enum class Kind : std::uint8_t { Text, Email, Number, Password };

    Kind kind = Kind::Text;
    // Whether Enter starts a new line, rather than finishing the field.
    bool multiline = false;
    // Where the field is on the surface, in pixels. Empty when not known.
    SurfaceRect area;
    // Tells fields apart: typing moves to another field when this changes.
    std::uint64_t field = 0;

    friend bool operator==(const TextInput& a, const TextInput& b) {
        return a.kind == b.kind && a.multiline == b.multiline && a.field == b.field &&
               a.area.x == b.area.x && a.area.y == b.area.y && a.area.width == b.area.width &&
               a.area.height == b.area.height;
    }
};

// `size` bytes of `file` from `offset` on, or IoError when it hasn't that many.
[[nodiscard]] inline core::Result<std::vector<std::byte>>
part_of(std::span<const std::byte> file, std::uint64_t offset, std::size_t size) {
    if (offset > file.size() || size > file.size() - offset) {
        return core::Error{core::ErrorCode::IoError,
                           "The file is shorter than what was asked of it"};
    }
    const auto part = file.subspan(static_cast<std::size_t>(offset), size);
    return std::vector<std::byte>(part.begin(), part.end());
}

class Platform {
public:
    static constexpr std::string_view k_module_interface = "platform";

    virtual ~Platform() = default;

    // Call once, before polling for events.
    [[nodiscard]] virtual core::Result<void> create_window(const WindowSettings& settings) = 0;

    [[nodiscard]] virtual SurfaceSize surface_size() const = 0;

    // Changes when a surface is lost and restored, so fetch it again after SurfaceRestored.
    [[nodiscard]] virtual NativeWindow native_window() const = 0;

    // How much larger than usual the system draws its own text and controls, such as 2 on many
    // phones. Interfaces multiply their sizes by this, so they stay readable on dense screens.
    [[nodiscard]] virtual float display_scale() const = 0;

    // While given a field, typing arrives as TextEntered events, and touch screens show their
    // keyboard, sliding the picture up where it would cover the field. Call it again as the field
    // moves or typing goes to another. If the player puts the keyboard away, TextInputClosed
    // arrives and typing is off. Without a field, typing is off.
    virtual void set_text_input(const std::optional<TextInput>& input) = 0;

    // Whether set_text_input shows a keyboard on the screen, as phones and tablets do.
    [[nodiscard]] virtual bool has_screen_keyboard() const {
        return false;
    }

    // The part of the surface that nothing covers, such as a phone's status bar, camera cutout or
    // rounded corners. Interfaces keep their contents inside it. The whole surface where nothing
    // covers it.
    [[nodiscard]] virtual SurfaceRect safe_area() const = 0;

    // Returns the next pending event, or nothing if there are none.
    [[nodiscard]] virtual std::optional<Event> poll_event() = 0;

    // Sleeps until an event arrives. Used while paused, to avoid draining the battery.
    [[nodiscard]] virtual Event wait_event() = 0;

    // `path` is relative to `root`, uses forward slashes, and has no "." or ".." parts. The error is
    // NotFound only for a file that isn't there, and IoError for one that is and can't be read, such
    // as while another program holds it: what keeps a player's files makes new ones for NotFound.
    [[nodiscard]] virtual core::Result<std::vector<std::byte>>
    read_file(FileRoot root, std::string_view path) = 0;

    // `size` of a file's bytes from `offset` on, for reading little of a large one (ADR 0195).
    // IoError when it hasn't that many. By default it reads the whole file.
    [[nodiscard]] virtual core::Result<std::vector<std::byte>>
    read_file_part(FileRoot root, std::string_view path, std::uint64_t offset, std::size_t size) {
        core::Result<std::vector<std::byte>> file = read_file(root, path);
        return file.has_value() ? part_of(file.value(), offset, size) : std::move(file);
    }

    // Writes into FileRoot::User, creating parent directories and replacing any existing file.
    [[nodiscard]] virtual core::Result<void> write_user_file(std::string_view path,
                                                             std::span<const std::byte> data) = 0;

    // An optional capability, for hot reloading: a number that changes whenever the file does,
    // such as its modification time, and 0 for a file that doesn't exist. Nothing when the platform
    // can't tell, which is the default, as for files inside an APK or an archive.
    [[nodiscard]] virtual std::optional<std::int64_t> file_version(FileRoot /*root*/,
                                                                   std::string_view /*path*/) {
        return std::nullopt;
    }

    // An optional capability: the folder the program is in, ending with a separator, where a
    // packaged game on PC keeps its asset archives. Nothing where there is none to read files
    // from, which is the default, as on Android, whose assets are inside the APK.
    [[nodiscard]] virtual std::optional<std::string> program_folder() const {
        return std::nullopt;
    }

    // An optional capability: whether set_display_mode can change how the window takes the
    // screen. False where it can't, which is the default, as on phones, where the game always
    // fills the screen.
    [[nodiscard]] virtual bool supports_display_modes() const {
        return false;
    }

    // An optional capability: the resolutions the window's screen offers for Fullscreen, in pixels,
    // largest first. Before them all is the one a size of 0 takes: the largest too, but on a dense
    // screen, such as a Mac's Retina one, the desktop's own. Empty where there are none to choose,
    // which is the default.
    [[nodiscard]] virtual std::vector<Resolution> fullscreen_resolutions() const {
        return {};
    }

    // An optional capability: puts the window in `mode`. `size` is the window's size in window
    // units for Windowed, and the screen's resolution for Fullscreen, one of
    // fullscreen_resolutions; Borderless ignores it, and a size of 0 keeps the window's current one
    // or takes the first of fullscreen_resolutions. The surface's new size arrives as a
    // SurfaceResized event. Fails where supports_display_modes is false, which is the default.
    [[nodiscard]] virtual core::Result<void> set_display_mode(DisplayMode /*mode*/,
                                                              Resolution /*size*/) {
        return core::Error{core::ErrorCode::Unknown, "This platform can't change display modes"};
    }

    // An optional capability: the window's mode now, however it got there, such as through a
    // Mac's green button (ADR 0107). Nothing where supports_display_modes is false, the default.
    [[nodiscard]] virtual std::optional<DisplayMode> display_mode() const {
        return std::nullopt;
    }

    // An optional capability: the languages the player chose in the system's settings, most
    // preferred first, as language tags such as "es" or "pt-BR". Empty when the platform can't
    // tell, which is the default.
    [[nodiscard]] virtual std::vector<std::string> preferred_languages() const {
        return {};
    }

    // An optional capability: whether the device runs on its battery now, unplugged. Nothing when
    // the platform can't tell, which is the default. It may take a moment, so ask now and then.
    [[nodiscard]] virtual std::optional<bool> on_battery() {
        return std::nullopt;
    }

    // An optional capability: asks the display to refresh at about this many frames a second,
    // which saves power where the screen is faster than the game runs, as on 120 Hz phones; 0
    // lets the display choose again. Does nothing where the platform can't, which is the default.
    virtual void set_frame_rate_hint(float /*frames_per_second*/) {}

    // An optional capability: whether set_mouse_captured works. False where there is no mouse to
    // capture, which is the default, as on phones.
    [[nodiscard]] virtual bool supports_mouse_capture() const {
        return false;
    }

    // An optional capability, for looking around with the mouse (ADR 0159): while on, its pointer
    // is hidden and held, and PointerMoved events say how far the mouse moved. The system lets go
    // of it while another window is in front, and takes it again after.
    virtual void set_mouse_captured(bool /*captured*/) {}

    // An optional capability: sends a POST request and waits for the answer, from any thread.
    // Fails where the platform can't, which is the default, and when the network does. An Android
    // game needs its modules to ask for the INTERNET permission (dream_add_module).
    [[nodiscard]] virtual core::Result<HttpResponse> post_http(const HttpRequest& /*request*/) {
        return core::Error{core::ErrorCode::Unknown, "This platform can't send HTTP requests"};
    }

    // An optional capability: opens a WebSocket (ADR 0133) and waits until it is open, from any
    // thread. Fails where the platform can't, which is the default, and when the network does. An
    // Android game needs the INTERNET permission, as for post_http.
    [[nodiscard]] virtual core::Result<std::unique_ptr<WebSocket>>
    open_websocket(const WebSocketRequest& /*request*/) {
        return core::Error{core::ErrorCode::Unknown, "This platform can't open WebSockets"};
    }
};

} // namespace dream::platform
