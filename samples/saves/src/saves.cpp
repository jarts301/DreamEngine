// A game's saves (ADR 0097). The sample's save format is version 2, "runs=N"; version 1 was
// "count N", and a migration upgrades it. Each run it writes the slot as the old game would, loads
// and upgrades it, saves it again, damages the latest copy to load the older one, and downloads
// its copy from the cloud. Nothing is drawn; what happened is logged and printed when it stops.

#include "dream/runtime/saves.h"
#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/cloud_saves.h"
#include "dream/runtime/game.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace dream;

namespace {

constexpr std::uint32_t k_save_version = 2;
constexpr std::string_view k_slot = "progress";

std::optional<int> parse_runs(std::string_view data) {
    if (!data.starts_with("runs=")) {
        return std::nullopt;
    }
    int runs = 0;
    const auto [last, error] = std::from_chars(data.data() + 5, data.data() + data.size(), runs);
    if (error != std::errc{} || last != data.data() + data.size()) {
        return std::nullopt;
    }
    return runs;
}

std::string text_of(std::optional<int> number) {
    return number.has_value() ? std::to_string(*number) : std::string("none");
}

class SavesGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        m_quit_after_frames = app.config().get_int("saves_sample.quit_after_frames").value_or(0);
        if (const core::Result<void> started = m_cloud.initialize(app); !started.has_value()) {
            return started;
        }
        if (const core::Result<void> started = m_saves.initialize(app, k_save_version);
            !started.has_value()) {
            return started;
        }
        m_saves.add_migration(1, [](std::string& data) -> core::Result<void> {
            if (!data.starts_with("count ")) {
                return core::Error{core::ErrorCode::ParseError, "Not a version 1 save"};
            }
            data = "runs=" + data.substr(6);
            return {};
        });
        m_saves.attach_cloud(m_cloud);

        if (app.config().get_bool("saves_sample.write_old").value_or(false)) {
            // As the game's first version saved it.
            if (const core::Result<void> written =
                    m_saves.storage()->write(k_slot, 1, "count 5", "An old save");
                !written.has_value()) {
                return written;
            }
        }

        const core::Result<runtime::LoadedSave> loaded = m_saves.load(k_slot);
        int runs = 0;
        if (loaded.has_value()) {
            m_loaded = parse_runs(loaded.value().data);
            m_migrated_from = loaded.value().migrated_from;
            DREAM_LOG_INFO("Loaded '{}' (\"{}\"), saved in version {}: {}", k_slot,
                           loaded.value().info.description, loaded.value().info.version,
                           loaded.value().data);
            runs = m_loaded.value_or(0);
        } else if (loaded.error().code != core::ErrorCode::NotFound) {
            DREAM_LOG_WARNING("Loading '{}' failed: {}", k_slot, loaded.error().message);
            ++m_failed;
        }

        // Saved on the device, and sent to the cloud.
        const std::string data = std::format("runs={}", runs + 1);
        if (const core::Result<void> saved =
                m_saves.save(k_slot, data, std::format("Run {}", runs + 1));
            !saved.has_value()) {
            DREAM_LOG_WARNING("Saving '{}' failed: {}", k_slot, saved.error().message);
            ++m_failed;
        } else {
            m_saved = runs + 1;
        }

        if (app.config().get_bool("saves_sample.damage").value_or(false)) {
            damage_latest(app, data);
        }

        m_saves.download(k_slot);
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& /*time*/) override {
        ++m_frames;
        m_cloud.update();
        for (const cloud_saves::Event& event : m_cloud.events()) {
            if (event.kind == cloud_saves::EventKind::Conflict) {
                // Another device saved since: the sample keeps its own.
                m_saves.resolve(event.slot, cloud_saves::Keep::Mine);
            } else if (event.kind == cloud_saves::EventKind::Failed) {
                DREAM_LOG_WARNING("The cloud failed '{}': {}", event.slot, event.message);
                ++m_failed;
            }
        }
        m_saves.update();
        for (const runtime::SaveEvent& event : m_saves.events()) {
            switch (event.kind) {
            case runtime::SaveEventKind::Downloaded: {
                const core::Result<runtime::LoadedSave> downloaded = m_saves.load(event.slot);
                if (downloaded.has_value()) {
                    m_downloaded = parse_runs(downloaded.value().data);
                    DREAM_LOG_INFO("Downloaded '{}': {}", event.slot, downloaded.value().data);
                }
                break;
            }
            case runtime::SaveEventKind::NotInCloud:
                DREAM_LOG_INFO("'{}' isn't in the cloud", event.slot);
                break;
            case runtime::SaveEventKind::Failed:
                DREAM_LOG_WARNING("Downloading '{}' failed: {}", event.slot, event.message);
                ++m_failed;
                break;
            }
        }
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format(
            "saves: loaded={} migrated_from={} saved={} recovered={} backup={} downloaded={} "
            "failed={}",
            text_of(m_loaded), m_migrated_from, text_of(m_saved), text_of(m_recovered),
            m_from_backup ? "yes" : "no", text_of(m_downloaded), m_failed);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // Cuts short the copy just written, as a power cut while writing might, then loads the slot
    // again, which finds the older copy. Only `local_files` keeps copies in files.
    void damage_latest(runtime::App& app, std::string_view data) {
        for (const char copy : {'a', 'b'}) {
            const std::string path = std::format("user:/saves/{}.{}.sav", k_slot, copy);
            core::Result<std::vector<std::byte>> bytes = app.files().read(path);
            if (!bytes.has_value()) {
                continue;
            }
            const std::string text(reinterpret_cast<const char*>(bytes.value().data()),
                                   bytes.value().size());
            if (!text.ends_with(data)) {
                continue;
            }
            const std::span<const std::byte> half(bytes.value().data(), bytes.value().size() / 2);
            if (const core::Result<void> written = app.files().write(path, half);
                !written.has_value()) {
                ++m_failed;
                return;
            }
            const core::Result<runtime::LoadedSave> recovered = m_saves.load(k_slot);
            if (recovered.has_value()) {
                m_recovered = parse_runs(recovered.value().data);
                m_from_backup = recovered.value().from_backup;
                DREAM_LOG_INFO("The latest copy was damaged; the older one holds {}",
                               recovered.value().data);
            } else {
                ++m_failed;
            }
            return;
        }
    }

    runtime::CloudSaves m_cloud;
    runtime::Saves m_saves;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
    std::optional<int> m_loaded;
    std::uint32_t m_migrated_from = 0;
    std::optional<int> m_saved;
    std::optional<int> m_recovered;
    bool m_from_backup = false;
    std::optional<int> m_downloaded;
    int m_failed = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<SavesGame>();
}
