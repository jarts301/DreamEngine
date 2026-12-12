// Achievements kept in the game's user folder (ADR 0094), for games without a store's, and to try
// a game's achievements before it has one. The configuration lists them:
//
//     [achievements.local]
//     ids = ["first_win", "hundred_coins"]
//
// Their state is saved in user:/achievements_local.txt, one line per achievement started: its id
// and its progress, 1 once unlocked. Results arrive at the next poll, as a store's would arrive
// later.

#include "dream/achievements/achievements.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/numbers.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace achievements;

constexpr std::string_view k_file = "achievements_local.txt";

class LocalAchievements final : public AchievementService {
public:
    explicit LocalAchievements(std::vector<std::string> ids) : m_ids(std::move(ids)) {}

    bool available() const override {
        return true;
    }

    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        core::Result<std::string> text = m_files.read(k_file);
        if (!text.has_value()) {
            if (text.error().code == core::ErrorCode::NotFound) {
                return {};
            }
            return text.error();
        }
        // A line that doesn't read, or names an achievement no longer listed, is left out.
        std::string_view rest = text.value();
        while (!rest.empty()) {
            const std::size_t end = std::min(rest.find('\n'), rest.size());
            const std::string_view line = rest.substr(0, end);
            rest.remove_prefix(std::min(end + 1, rest.size()));
            const std::size_t space = line.find(' ');
            if (space == std::string_view::npos) {
                continue;
            }
            const std::string_view id = line.substr(0, space);
            const std::string_view number = line.substr(space + 1);
            double progress = 0.0;
            // core's parse_number, as Apple's library reads floats only from macOS 26 (ADR 0084).
            const auto [last, error] =
                core::parse_number(number.data(), number.data() + number.size(), progress);
            if (error == std::errc{} && listed(id)) {
                m_progress[std::string(id)] = std::clamp(progress, 0.0, 1.0);
            }
        }
        return {};
    }

    void request_list() override {
        Event event{.kind = EventKind::Listed};
        for (const std::string& id : m_ids) {
            const double progress = progress_of(id);
            event.list.push_back(
                Achievement{.id = id, .unlocked = progress >= 1.0, .progress = progress});
        }
        m_events.push_back(std::move(event));
    }

    void unlock(std::string_view id) override {
        set_progress(id, 1.0);
    }

    void set_progress(std::string_view id, double progress) override {
        if (!listed(id)) {
            m_events.push_back(Event{.kind = EventKind::Failed,
                                     .id = std::string(id),
                                     .message = std::format("There is no achievement '{}'", id)});
            return;
        }
        progress = std::clamp(progress, 0.0, 1.0);
        const double before = progress_of(id);
        if (progress > before) {
            m_progress[std::string(id)] = progress;
            if (const core::Result<void> saved = save(); !saved.has_value()) {
                m_progress[std::string(id)] = before;
                m_events.push_back(Event{.kind = EventKind::Failed,
                                         .id = std::string(id),
                                         .message = saved.error().message});
                return;
            }
        }
        const double now = progress_of(id);
        m_events.push_back(Event{.kind = now >= 1.0 ? EventKind::Unlocked : EventKind::Progressed,
                                 .id = std::string(id),
                                 .progress = now});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    [[nodiscard]] bool listed(std::string_view id) const {
        return std::ranges::find(m_ids, id) != m_ids.end();
    }

    [[nodiscard]] double progress_of(std::string_view id) const {
        const auto found = m_progress.find(id);
        return found != m_progress.end() ? found->second : 0.0;
    }

    [[nodiscard]] core::Result<void> save() const {
        if (!m_files.write) {
            return core::Error{core::ErrorCode::IoError, "Achievements were not started"};
        }
        std::string text;
        for (const auto& [id, progress] : m_progress) {
            text += std::format("{} {}\n", id, progress);
        }
        return m_files.write(k_file, text);
    }

    std::vector<std::string> m_ids;
    std::map<std::string, double, std::less<>> m_progress;
    core::UserFiles m_files;
    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<AchievementService>> create(const core::Config& config) {
    std::vector<std::string> ids;
    if (config.contains("achievements.local.ids")) {
        const auto listed = config.get_string_list("achievements.local.ids");
        if (!listed.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'achievements.local.ids' must be a list of names"};
        }
        for (const std::string_view id : *listed) {
            if (id.empty() || id.find_first_of(" \t\r\n") != std::string_view::npos) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("Achievement '{}' needs a name without spaces", id)};
            }
            ids.emplace_back(id);
        }
    }
    return std::unique_ptr<AchievementService>{std::make_unique<LocalAchievements>(std::move(ids))};
}

} // namespace

[[nodiscard]] core::Result<void> register_achievements_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<AchievementService>{.name = "local", .create = &create});
}

} // namespace dream::modules
