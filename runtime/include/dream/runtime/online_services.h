#pragma once

#include "dream/core/result.h"
#include "dream/online_services/online_services.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// The project's online services module, for a game and its dedicated server (ADR 0119).
// Initialize it once, call update once a frame, then read what arrived from events():
//
//     [modules.windows]
//     online_services = ["nakama", "null"]    # Or "local", within the program, for tests.
//
//     [online_services.nakama]
//     url = "https://nakama.example.com"
//
//     m_online.find_match("duo");
//     ...
//     m_online.update();
//     for (const online_services::Event& event : m_online.events()) {
//         if (event.kind == online_services::EventKind::MatchFound) { ...join event.match... }
//     }
//
// A project that lists no online_services module has none: every request is answered with
// Failed.
class OnlineServices {
public:
    OnlineServices() = default;

    OnlineServices(const OnlineServices&) = delete;
    OnlineServices& operator=(const OnlineServices&) = delete;

    // `device_file` is the user file that keeps this device's id: a program with more than one
    // player, as a test, gives each its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::string_view device_file = "online_device.txt");
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<online_services::OnlineService> service,
               std::string_view device_file = "online_device.txt");

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const online_services::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a service behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See online_services::OnlineService.
    void sign_in();
    void find_match(std::string_view mode);
    void cancel_match();
    void offer_server(const online_services::Server& server);
    void set_server_players(std::uint32_t players);

    // Null without a module, or before initialize.
    [[nodiscard]] online_services::OnlineService* service() noexcept {
        return m_service.get();
    }

private:
    void unanswered();

    std::unique_ptr<online_services::OnlineService> m_service;
    std::vector<online_services::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<online_services::Event> m_unanswered;
};

} // namespace dream::runtime
