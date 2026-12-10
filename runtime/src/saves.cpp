#include "dream/runtime/saves.h"

#include "dream/runtime/app.h"
#include "dream/runtime/cloud_saves.h"

#include <charconv>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

// A save in the cloud carries its version in front of the data, as the cloud keeps bytes only.
constexpr std::string_view k_cloud_magic = "dreamsave";

std::string to_cloud(std::uint32_t version, std::string_view data) {
    std::string text = std::format("{} {}\n", k_cloud_magic, version);
    text += data;
    return text;
}

core::Result<std::pair<std::uint32_t, std::string>> from_cloud(std::string_view text) {
    const core::Error malformed{core::ErrorCode::ParseError,
                                "The cloud's copy isn't a save of this game"};
    const std::size_t line_end = text.find('\n');
    if (line_end == std::string_view::npos ||
        !text.substr(0, line_end).starts_with(std::format("{} ", k_cloud_magic))) {
        return malformed;
    }
    const std::string_view number =
        text.substr(k_cloud_magic.size() + 1, line_end - k_cloud_magic.size() - 1);
    std::uint32_t version = 0;
    const auto [last, error] =
        std::from_chars(number.data(), number.data() + number.size(), version);
    if (error != std::errc{} || last != number.data() + number.size() || version == 0) {
        return malformed;
    }
    return std::pair{version, std::string(text.substr(line_end + 1))};
}

} // namespace

core::Result<void> Saves::initialize(App& app, std::uint32_t version) {
    if (!app.has_module<save_storage::SaveStorage>()) {
        return core::Error{core::ErrorCode::NotFound,
                           "The project lists no save_storage module, such as \"local_files\""};
    }
    core::Result<std::unique_ptr<save_storage::SaveStorage>> storage =
        app.create_module<save_storage::SaveStorage>();
    if (!storage.has_value()) {
        return storage.error();
    }
    return initialize(app, version, std::move(storage).value());
}

core::Result<void> Saves::initialize(App& app, std::uint32_t version,
                                     std::unique_ptr<save_storage::SaveStorage> storage) {
    if (storage == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Saves need a storage"};
    }
    if (version == 0) {
        return core::Error{core::ErrorCode::InvalidArgument, "Save versions start at 1"};
    }
    if (const core::Result<void> started = storage->start(app.files().user_files());
        !started.has_value()) {
        return started.error();
    }
    m_storage = std::move(storage);
    m_version = version;
    return {};
}

void Saves::add_migration(std::uint32_t from, SaveMigration migration) {
    m_migrations[from] = std::move(migration);
}

bool Saves::cloud_available() const {
    return m_cloud != nullptr && m_cloud->available();
}

core::Result<void> Saves::save(std::string_view slot, std::string_view data,
                               std::string_view description) {
    if (m_storage == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Saves were not initialized"};
    }
    if (const core::Result<void> written = m_storage->write(slot, m_version, data, description);
        !written.has_value()) {
        return written;
    }
    if (cloud_available()) {
        m_cloud->save(slot, to_cloud(m_version, data), description);
    }
    return {};
}

core::Result<std::uint32_t> Saves::migrate(std::string& data, std::uint32_t version) const {
    if (version > m_version) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("The save is from a newer version of the game (save "
                                       "format {}, this one reads up to {})",
                                       version, m_version)};
    }
    const std::uint32_t from = version;
    for (; version < m_version; ++version) {
        const auto found = m_migrations.find(version);
        if (found == m_migrations.end()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Nothing upgrades saves from version {}", version)};
        }
        if (const core::Result<void> upgraded = found->second(data); !upgraded.has_value()) {
            return upgraded.error();
        }
    }
    return from < m_version ? from : 0;
}

core::Result<LoadedSave> Saves::load(std::string_view slot) const {
    if (m_storage == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Saves were not initialized"};
    }
    core::Result<save_storage::Save> read = m_storage->read(slot);
    if (!read.has_value()) {
        return read.error();
    }
    save_storage::Save save = std::move(read).value();
    const core::Result<std::uint32_t> migrated = migrate(save.data, save.info.version);
    if (!migrated.has_value()) {
        return migrated.error();
    }
    return LoadedSave{.data = std::move(save.data),
                      .info = std::move(save.info),
                      .from_backup = save.from_backup,
                      .migrated_from = migrated.value()};
}

core::Result<void> Saves::remove(std::string_view slot) {
    if (m_storage == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Saves were not initialized"};
    }
    return m_storage->remove(slot);
}

void Saves::download(std::string_view slot) {
    if (!cloud_available()) {
        m_unanswered.push_back(SaveEvent{.kind = SaveEventKind::NotInCloud,
                                         .slot = std::string(slot),
                                         .message = "There is no cloud"});
        return;
    }
    m_downloading.emplace(slot);
    m_cloud->load(slot);
}

void Saves::resolve(std::string_view slot, cloud_saves::Keep keep) {
    if (!cloud_available()) {
        return;
    }
    if (keep == cloud_saves::Keep::Theirs) {
        m_downloading.emplace(slot);
    }
    m_cloud->resolve(slot, keep);
}

void Saves::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_cloud == nullptr) {
        return;
    }
    for (const cloud_saves::Event& event : m_cloud->events()) {
        const auto downloading = m_downloading.find(event.slot);
        if (downloading == m_downloading.end()) {
            continue;
        }
        switch (event.kind) {
        case cloud_saves::EventKind::Loaded: {
            m_downloading.erase(downloading);
            core::Result<std::pair<std::uint32_t, std::string>> parsed = from_cloud(event.data);
            if (!parsed.has_value()) {
                m_events.push_back(SaveEvent{.kind = SaveEventKind::Failed,
                                             .slot = event.slot,
                                             .message = parsed.error().message});
                break;
            }
            auto [version, data] = std::move(parsed).value();
            core::Result<void> kept{};
            if (const core::Result<std::uint32_t> migrated = migrate(data, version);
                !migrated.has_value()) {
                kept = migrated.error();
            } else {
                kept = m_storage->write(event.slot, m_version, data, event.info.description);
            }
            m_events.push_back(
                kept.has_value() ? SaveEvent{.kind = SaveEventKind::Downloaded, .slot = event.slot}
                                 : SaveEvent{.kind = SaveEventKind::Failed,
                                             .slot = event.slot,
                                             .message = kept.error().message});
            break;
        }
        case cloud_saves::EventKind::Missing:
            m_downloading.erase(downloading);
            m_events.push_back(SaveEvent{.kind = SaveEventKind::NotInCloud, .slot = event.slot});
            break;
        case cloud_saves::EventKind::Failed:
            m_downloading.erase(downloading);
            m_events.push_back(SaveEvent{
                .kind = SaveEventKind::Failed, .slot = event.slot, .message = event.message});
            break;
        default:
            break;
        }
    }
}

} // namespace dream::runtime
