#pragma once

#include "dream/cloud_saves/cloud_saves.h"
#include "dream/core/result.h"

#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// The project's cloud saves module, for a game (ADR 0095). Initialize it once, call update once a
// frame, then read what arrived from events():
//
//     [modules.windows]
//     cloud_saves = ["local"]         # Or a store's, from the game's own modules (ADR 0093).
//
//     m_cloud_saves.save("slot1", bytes, "Level 3");
//     ...
//     m_cloud_saves.update();
//     for (const cloud_saves::Event& event : m_cloud_saves.events()) {
//         if (event.kind == cloud_saves::EventKind::Conflict) {
//             // Show the player both, then:
//             m_cloud_saves.resolve(event.slot, cloud_saves::Keep::Mine);
//         }
//     }
//
// A project that lists no cloud saves module has no cloud: there are no slots, and saving fails.
// A game keeps its saves in its user folder as well, and uses the cloud to share them.
class CloudSaves {
public:
    CloudSaves() = default;

    CloudSaves(const CloudSaves&) = delete;
    CloudSaves& operator=(const CloudSaves&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<cloud_saves::CloudSaveService> service);

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const cloud_saves::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a cloud behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See cloud_saves::CloudSaveService.
    void request_list();
    void load(std::string_view slot);
    void save(std::string_view slot, std::string_view data, std::string_view description);
    void resolve(std::string_view slot, cloud_saves::Keep keep);
    void remove(std::string_view slot);

    // Null without a module, or before initialize.
    [[nodiscard]] cloud_saves::CloudSaveService* service() noexcept {
        return m_service.get();
    }

private:
    void answer(cloud_saves::EventKind kind, std::string_view slot);

    std::unique_ptr<cloud_saves::CloudSaveService> m_service;
    std::vector<cloud_saves::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<cloud_saves::Event> m_unanswered;
};

} // namespace dream::runtime
