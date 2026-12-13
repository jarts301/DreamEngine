#pragma once

#include "dream/analytics/analytics.h"
#include "dream/core/clock.h"
#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/runtime/event_bus.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dream::runtime {

class App;
class Consent;

// Events about how the game is played, for its makers, through the project's analytics module
// (ADR 0108):
//
//     [modules.ios]
//     analytics = ["posthog"]     # Or "local_log", which only logs them, or "null".
//
//     [analytics]                 # All optional.
//     send_seconds = 30           # How often what was recorded is sent.
//     batch = 50                  # Sent sooner once there are this many, and no more at a time.
//     keep = 1000                 # Without a network, the newest this many wait.
//
//     m_analytics.initialize(app, m_consent);
//     m_analytics.record("level_won", {{"level", 3}, {"seconds", 41.5}, {"mode", "hard"}});
//     ...
//     m_analytics.update();       // Once a frame.
//
// Nothing is recorded unless the player allows it: see Consent. When they change their mind, what
// hasn't been sent is dropped, and the random id that told them apart is forgotten. Don't record
// what says who the player is, such as a name or an address.
//
// Batches go out on a thread of their own while the game runs, when it goes to the background, and
// when this is destroyed, which waits a few seconds at most for each request. Events still not
// sent then, as without a network, are lost.
class Analytics {
public:
    static constexpr std::string_view k_player_path = "user:/settings/analytics.toml";

    struct Settings {
        double send_seconds = 30.0;
        std::size_t batch = 50;
        std::size_t keep = 1000;
    };

    Analytics() = default;
    ~Analytics();

    Analytics(const Analytics&) = delete;
    Analytics& operator=(const Analytics&) = delete;

    // `consent` must be initialized already. Both must outlive this. A project that lists no
    // analytics module records nothing.
    [[nodiscard]] core::Result<void> initialize(App& app, const Consent& consent);
    [[nodiscard]] core::Result<void>
    initialize(App& app, const Consent& consent,
               std::unique_ptr<analytics::AnalyticsBackend> backend);

    // Records an event, if the player allows it.
    void record(std::string_view name, std::vector<analytics::Property> properties = {});

    // Sends what is due, and takes the results of what was sent.
    void update();

    // Sends what was recorded without waiting for its time.
    void flush() noexcept {
        m_flush = true;
    }

    // Whether events are being recorded: there is a module, and the player allows it.
    [[nodiscard]] bool recording() const noexcept {
        return m_recording;
    }

    // How many events were delivered, and how many wait to be.
    [[nodiscard]] std::size_t sent() const noexcept {
        return m_sent;
    }
    [[nodiscard]] std::size_t waiting() const noexcept {
        return m_waiting.size();
    }

    // Waits for the batch on its way, if any, and takes its result.
    void wait();

    [[nodiscard]] static core::Result<Settings> read_settings(const core::Config& config);

private:
    void set_recording(bool recording);
    // Moves a batch from what waits, and delivers it on a thread.
    void send();

    App* m_app = nullptr;
    std::unique_ptr<analytics::AnalyticsBackend> m_backend;
    Settings m_settings;
    analytics::Context m_context;
    bool m_recording = false;
    bool m_flush = false;
    // The last batch met no network, so the next waits for its time even if there are many.
    bool m_failed = false;
    core::TimePoint m_last_sent;
    std::vector<analytics::Event> m_waiting;
    std::size_t m_sent = 0;

    // The batch on its way. The thread alone touches it and m_result until m_done.
    std::vector<analytics::Event> m_batch;
    std::string m_batch_player;
    std::optional<core::Error> m_result;
    std::atomic<bool> m_done{false};
    std::thread m_thread;

    std::optional<Subscription> m_consent_changed;
    std::optional<Subscription> m_paused;
};

} // namespace dream::runtime
