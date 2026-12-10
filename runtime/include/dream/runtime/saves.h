#pragma once

#include "dream/cloud_saves/cloud_saves.h"
#include "dream/core/result.h"
#include "dream/save_storage/save_storage.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class CloudSaves;

// Upgrades a save's data from one version of the game's save format to the next, in place.
using SaveMigration = std::function<core::Result<void>(std::string& data)>;

struct LoadedSave {
    // In the current version, upgraded if it was saved in an older one.
    std::string data;
    save_storage::SaveInfo info;
    // See save_storage::Save::from_backup.
    bool from_backup = false;
    // The version it was saved in, when that was older than the current one; 0 otherwise.
    std::uint32_t migrated_from = 0;
};

enum class SaveEventKind {
    // `slot` was downloaded from the cloud and kept on the device, upgraded if it was older.
    Downloaded,
    // `slot` isn't in the cloud.
    NotInCloud,
    // Downloading `slot` failed, for `message`.
    Failed,
};

struct SaveEvent {
    SaveEventKind kind = SaveEventKind::Failed;
    std::string slot;
    std::string message;
};

// A game's saves (ADR 0097): kept on the device by the project's save_storage module, in the
// version of the game's save format they were written in, upgraded step by step when an older one
// is loaded, and copied to a store's cloud when one is attached.
//
//     [modules.windows]
//     save_storage = ["local_files"]
//
//     m_saves.initialize(app, 2);         // The current save format is version 2.
//     m_saves.add_migration(1, [](std::string& data) { ...; return core::Result<void>{}; });
//     m_saves.save("slot1", data, "Level 3");
//     core::Result<runtime::LoadedSave> loaded = m_saves.load("slot1");
//
// Saving and loading answer at once. With a cloud attached, each save is also sent to it, and
// download asks for the cloud's copy, which update keeps on the device when it arrives; call the
// cloud's update before this one's, each frame.
class Saves {
public:
    Saves() = default;

    Saves(const Saves&) = delete;
    Saves& operator=(const Saves&) = delete;

    // `version` is the game's current save format, from 1. Fails when the project lists no
    // save_storage module: a game that saves needs one.
    [[nodiscard]] core::Result<void> initialize(App& app, std::uint32_t version);
    [[nodiscard]] core::Result<void> initialize(App& app, std::uint32_t version,
                                                std::unique_ptr<save_storage::SaveStorage> storage);

    // How to upgrade data saved in version `from` to `from` + 1. Loading a save several versions
    // old runs each step in turn.
    void add_migration(std::uint32_t from, SaveMigration migration);

    // Keeps `data` in `slot` on the device, in the current version, and sends it to the cloud when
    // one is attached; the cloud's answer, such as a conflict, arrives among its events.
    [[nodiscard]] core::Result<void> save(std::string_view slot, std::string_view data,
                                          std::string_view description = {});

    // The slot's latest good copy, upgraded to the current version. Fails with NotFound when
    // nothing is saved there, ParseError when every copy is damaged, and InvalidArgument when it
    // was saved by a newer version of the game, or no migration upgrades it.
    [[nodiscard]] core::Result<LoadedSave> load(std::string_view slot) const;

    [[nodiscard]] core::Result<void> remove(std::string_view slot);

    // Sends saves to `cloud` from now on, which must outlive this object. Without one, or with one
    // that isn't available, saves stay on the device.
    void attach_cloud(CloudSaves& cloud) noexcept {
        m_cloud = &cloud;
    }

    // Asks the cloud for `slot`. Answered at an update with Downloaded, NotInCloud or Failed.
    void download(std::string_view slot);

    // Settles a conflict the cloud reported for `slot` on saving. Keep::Theirs downloads the
    // cloud's copy, as download does.
    void resolve(std::string_view slot, cloud_saves::Keep keep);

    // Keeps what the cloud sent since the last call, and gathers the results into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const SaveEvent> events() const noexcept {
        return m_events;
    }

    [[nodiscard]] std::uint32_t version() const noexcept {
        return m_version;
    }

    // Null before initialize.
    [[nodiscard]] save_storage::SaveStorage* storage() noexcept {
        return m_storage.get();
    }

private:
    [[nodiscard]] core::Result<std::uint32_t> migrate(std::string& data,
                                                      std::uint32_t version) const;
    [[nodiscard]] bool cloud_available() const;

    std::unique_ptr<save_storage::SaveStorage> m_storage;
    std::uint32_t m_version = 0;
    std::map<std::uint32_t, SaveMigration> m_migrations;
    CloudSaves* m_cloud = nullptr;
    std::set<std::string, std::less<>> m_downloading;
    std::vector<SaveEvent> m_events;
    // Answers given without a cloud, delivered at the next update.
    std::vector<SaveEvent> m_unanswered;
};

} // namespace dream::runtime
