#pragma once

#include "dream/asset_source/asset_source.h"
#include "dream/core/asset_database.h"
#include "dream/core/clock.h"
#include "dream/core/config.h"
#include "dream/core/crash_handler.h"
#include "dream/core/module_project.h"
#include "dream/core/result.h"
#include "dream/input_device/input_device.h"
#include "dream/platform/platform.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/game.h"
#include "dream/runtime/hot_reload.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/memory_budget.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/virtual_file_system.h"
#include "dream/vibration/vibration.h"

#include <cstdint>
#include <format>
#include <memory>
#include <vector>
#include <span>
#include <string>
#include <string_view>

namespace dream::runtime {

// Published as a frame starts being recorded, before Game::on_render and outside any render pass,
// for work that isn't the game's own, such as measuring the GPU (ADR 0105).
struct FrameRecording {
    rhi::CommandList& commands;
};

// Published once a frame before the game's update, when nothing is being recorded and what loaded
// in the background is in place, for work that creates or frees what the graphics card has, such as
// streamed textures (ADR 0195).
struct BetweenFrames {};

// Published for each time the device gives from rhi::Device::take_gpu_frame_seconds: how long the
// GPU took over a frame, a few frames late. Never on a device that can't tell.
struct GpuFrameMeasured {
    double seconds = 0.0;
};

// Published once the window exists and before Game::on_start, for what runs beside the game and
// needs the player's files, such as crash uploads (ADR 0108).
struct AppStarting {};

// Runs a game's main loop and gives it access to the engine.
//
// The window and frame rate come from the project configuration:
//
//     [app]
//     title = "My Game"
//     width = 1280
//     height = 720
//     max_fps = 60     # 0 means no limit. Defaults to 60, or no limit with a graphics device,
//                      # whose vertical sync already sets the pace.
//     max_fps_on_battery = 60   # Optional: a lower limit while the device runs on battery,
//                               # checked every few seconds. 0, the default, keeps max_fps.
//     fixed_rate = 60  # How many times per second Game::on_fixed_update runs. Defaults to 60.
//
// With a profiler installed, it also records frame timing and resources (see
// docs/adr/0016-profiling-resources.md), sampling memory and CPU use this often:
//
//     [profiler]
//     sample_rate = 10  # Times per second. Frame timing and the heap are recorded every frame.
//
// It watches memory as [memory] sets out (see MemorySettings), so the game can free memory before
// it runs out. When the pressure rises, Game::on_low_memory is called, and every change is
// published as MemoryPressureChanged. See docs/reports/memory-budgets.md.
//
// What loads in the background (ADR 0170) takes this much of each frame:
//
//     [loading]
//     threads = 2         # Loading threads. Defaults to 2, or 1 on a PC with up to 4 cores.
//     milliseconds = 2.0  # How long a frame may spend on what only the main thread can do.
//
// The frame it is on goes into crash reports, and [crash_report] simulate crashes it on purpose
// (see CrashReportConfig).
//
// When the project lists an `input_device` module, such as `input_device = ["sdl3_gamepad",
// "null"]`, it reads the gamepads every frame and feeds them to the input actions (ADR 0035). When
// it lists a `vibration` module, App::vibrate shakes the phone (ADR 0155).
class App {
public:
    // `config` must outlive this object. `device` is null for a program that draws nothing.
    // `modules`, which must also outlive it, lets engine systems such as physics create their
    // backends. Without it they can still be given one directly.
    App(std::unique_ptr<platform::Platform> platform, const core::Config& config,
        std::unique_ptr<rhi::Device> device = nullptr, const core::ModuleProject* modules = nullptr);

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // Returns when the game ends. Call once.
    [[nodiscard]] core::Result<void> run(Game& game);

    // Ends the main loop after the current frame.
    void request_quit() noexcept {
        m_running = false;
    }

    // At most this many frames a second from the next frame on, 0 for no limit but the screen's
    // own, such as a player's choice to save battery (ADR 0105). It starts as app.max_fps, and
    // app.max_fps_on_battery still lowers it while the device is unplugged.
    void set_frame_limit(std::uint32_t frames_per_second) noexcept {
        m_frame_limit = frames_per_second;
    }
    [[nodiscard]] std::uint32_t frame_limit() const noexcept {
        return m_frame_limit;
    }

    [[nodiscard]] const InputActions& input() const noexcept {
        return m_input;
    }

    // For rebinding actions while the game runs (ADR 0074).
    [[nodiscard]] InputActions& input() noexcept {
        return m_input;
    }

    // Where save_bindings keeps the player's bindings, which run reads over the configuration's.
    static constexpr std::string_view k_bindings_path = "user:/input_bindings.toml";

    // Writes the actions whose bindings the player changed to k_bindings_path, or empties it when
    // none differ from the configuration.
    [[nodiscard]] core::Result<void> save_bindings();

    // Every connected gamepad, as of this frame, for games that tell players apart; most games
    // only need input(). Empty without an input_device module.
    [[nodiscard]] std::span<const input_device::GamepadState> gamepads() const {
        return m_gamepads != nullptr ? m_gamepads->gamepads()
                                     : std::span<const input_device::GamepadState>{};
    }

    // See input_device::InputDevice::rumble. False without an input_device module.
    bool rumble(std::uint32_t gamepad, float low, float high, std::uint32_t milliseconds) {
        return m_gamepads != nullptr && m_gamepads->rumble(gamepad, low, high, milliseconds);
    }

    // Vibrates the phone the game runs on: see vibration::Vibration::vibrate. False without a
    // `vibration` module, and where the device can't.
    bool vibrate(float strength, std::uint32_t milliseconds) {
        return m_vibration != nullptr && m_vibration->vibrate(strength, milliseconds);
    }
    // Whether vibrate does anything here, for showing the player's choice to turn it off.
    [[nodiscard]] bool can_vibrate() const {
        return m_vibration != nullptr && m_vibration->available();
    }

    // The build's asset database (ADR 0047): every asset, what it needs, and its bundle. Empty for
    // a game whose build made none, or before run starts.
    [[nodiscard]] const core::AssetDatabase& asset_database() const noexcept {
        return m_asset_database;
    }

    // The project's asset_source module, through which assets are read, to mount and unmount
    // bundles. Null when the project lists none, or before run starts.
    [[nodiscard]] asset_source::AssetSource* asset_source() noexcept {
        return m_asset_source.get();
    }

    [[nodiscard]] VirtualFileSystem& files() noexcept {
        return m_files;
    }

    [[nodiscard]] AssetManager& assets() noexcept {
        return m_assets;
    }

    [[nodiscard]] SceneLoader& scenes() noexcept {
        return m_scenes;
    }

    // Every platform event, such as platform::SurfaceResized, is also published here.
    [[nodiscard]] EventBus& events() noexcept {
        return m_events;
    }

    [[nodiscard]] const core::Config& config() const noexcept {
        return m_config;
    }

    // Null if the project has no graphics module.
    [[nodiscard]] rhi::Device* device() noexcept {
        return m_device.get();
    }

    [[nodiscard]] platform::SurfaceSize surface_size() const noexcept {
        return m_surface_size;
    }

    // Hides the mouse's pointer and holds it, for looking around with InputActions::mouse_moved
    // (ADR 0159). Let go of it while a menu is shown. Does nothing where there is no mouse.
    void set_mouse_captured(bool captured) {
        if (captured != m_mouse_captured && m_platform->supports_mouse_capture()) {
            m_platform->set_mouse_captured(captured);
            m_mouse_captured = captured;
        }
    }
    [[nodiscard]] bool mouse_captured() const noexcept {
        return m_mouse_captured;
    }

    // The platform module, for what App doesn't wrap, such as Platform::post_http.
    [[nodiscard]] platform::Platform& platform() noexcept {
        return *m_platform;
    }

    // See platform::Platform::display_scale.
    [[nodiscard]] float display_scale() const {
        return m_platform->display_scale();
    }

    // See platform::Platform::safe_area.
    [[nodiscard]] platform::SurfaceRect safe_area() const {
        return m_platform->safe_area();
    }

    // Given the field typed in, typing arrives as platform::TextEntered events, and touch screens
    // show their keyboard; given nothing, typing is off. See platform::Platform::set_text_input.
    void set_text_input(const std::optional<platform::TextInput>& input) {
        m_platform->set_text_input(input);
    }

    // See platform::Platform::has_screen_keyboard.
    [[nodiscard]] bool has_screen_keyboard() const {
        return m_platform->has_screen_keyboard();
    }

    // How close the game is to running out of memory, as of the last check.
    [[nodiscard]] MemoryPressure memory_pressure() const noexcept {
        return m_memory_pressure;
    }

    [[nodiscard]] double fixed_step_seconds() const noexcept {
        return m_fixed_steps.step_seconds();
    }

    // How long the game has run, adding up its frames' delta_seconds: it stops while the app is
    // paused, and a frame that took long counts as a quarter of a second at most.
    [[nodiscard]] double running_seconds() const noexcept {
        return m_running_seconds;
    }

    // How far this frame is between the last fixed update and the next, from 0 to 1.
    [[nodiscard]] double fixed_step_alpha() const noexcept {
        return m_fixed_steps.alpha();
    }

    // Whether the project configuration lists backends for `Interface` on this platform, for
    // subsystems a project may leave out.
    template <core::ModuleInterface Interface> [[nodiscard]] bool has_module() const {
        return m_modules != nullptr && m_modules->is_configured<Interface>();
    }

    // Whether the project lists a backend for `Interface` that does something: one is listed, and
    // `null` isn't the first.
    template <core::ModuleInterface Interface> [[nodiscard]] bool uses_module() const {
        if (m_modules == nullptr) {
            return false;
        }
        const std::span<const std::string> backends = m_modules->backends<Interface>();
        return !backends.empty() && backends.front() != "null";
    }

    // The platform the project was built for, such as "windows" or "ios", or empty without a
    // module project.
    [[nodiscard]] std::string_view platform_name() const noexcept {
        return m_modules != nullptr ? m_modules->platform() : std::string_view{};
    }

    // Creates the backend for `Interface` that the project configuration selects for this platform.
    template <core::ModuleInterface Interface>
    [[nodiscard]] core::Result<std::unique_ptr<Interface>> create_module() const {
        if (m_modules == nullptr) {
            return core::Error{core::ErrorCode::NotFound,
                               "This program has no module project to create backends from"};
        }
        core::Result<core::CreatedModule<Interface>> created = m_modules->create<Interface>();
        if (!created.has_value()) {
            return created.error();
        }
        // Crash reports name the backends in use.
        core::set_crash_detail(std::format("{} module", Interface::k_module_interface),
                               created.value().name);
        return std::move(created.value().instance);
    }

    // Creates every backend the project configuration lists for `Interface`, in order, for
    // interfaces of which a program uses several at once, such as editor panels.
    template <core::ModuleInterface Interface>
    [[nodiscard]] std::vector<std::unique_ptr<Interface>> create_modules() const {
        std::vector<std::unique_ptr<Interface>> instances;
        if (m_modules == nullptr) {
            return instances;
        }
        for (core::CreatedModule<Interface>& created : m_modules->create_all<Interface>()) {
            instances.push_back(std::move(created.instance));
        }
        return instances;
    }

private:
    [[nodiscard]] bool can_update() const noexcept {
        return !m_paused && m_has_surface;
    }

    void pump_events(Game& game);
    void handle_event(Game& game, const platform::Event& event);
    [[nodiscard]] core::Result<void> attach_surface();
    // Reads the asset database, and starts the project's asset source, if it lists one.
    [[nodiscard]] core::Result<void> start_asset_source();
    // `started` is whether Game::on_start has run, and so whether the game can be told.
    void handle_memory_pressure(Game& game, const MemoryPressureChanged& change, bool started);
    // Adds the time spent waiting on the device to `wait_seconds`. True if a frame was drawn and
    // presented.
    [[nodiscard]] core::Result<bool> render_frame(Game& game, double& wait_seconds);

    // Declared in this order so the device is destroyed before the window it draws to.
    std::unique_ptr<platform::Platform> m_platform;
    bool m_mouse_captured = false;
    std::unique_ptr<rhi::Device> m_device;
    const core::Config& m_config;
    const core::ModuleProject* m_modules;
    VirtualFileSystem m_files;
    core::AssetDatabase m_asset_database;
    std::unique_ptr<asset_source::AssetSource> m_asset_source;
    AssetManager m_assets;
    SceneLoader m_scenes;
    EventBus m_events;
    InputActions m_input;
    // After the platform, so it goes first: it may use the platform's library.
    std::unique_ptr<input_device::InputDevice> m_gamepads;
    std::unique_ptr<vibration::Vibration> m_vibration;
    platform::SurfaceSize m_surface_size;
    core::FixedTimestep m_fixed_steps;
    double m_running_seconds = 0.0;
    bool m_running = true;
    bool m_paused = false;
    bool m_has_surface = true;
    bool m_surface_attached = false;
    // The refresh rate asked of the display for the frame-rate limit, 0 for none.
    float m_frame_rate_hint = 0.0f;
    std::uint32_t m_frame_limit = 0;
    MemoryPressure m_memory_pressure = MemoryPressure::Normal;
    bool m_refuse_loads_when_critical = true;
};

} // namespace dream::runtime
