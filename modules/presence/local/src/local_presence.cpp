// Presence logged and kept in the game's user folder (ADR 0096), to see what a game would show its
// players' friends before it has a store's. user:/presence_local.txt holds what is shown: the
// details, the state, the start time and the party, a line each, or nothing once cleared. Like a
// store's, it sends at most one update per poll, the last one set. To try a game's handling of
// failed updates:
//
//     [presence.local]
//     fail = true             # Every update fails; false if unset.

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/presence/presence.h"

#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace presence;

constexpr std::string_view k_file = "presence_local.txt";

std::string one_line(std::string_view text) {
    std::string line(text);
    for (char& c : line) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return line;
}

class LocalPresence final : public PresenceService {
public:
    explicit LocalPresence(bool fail) : m_fail(fail) {}

    bool available() const override {
        return true;
    }

    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        return {};
    }

    void set_status(const Status& status) override {
        m_pending = status;
        m_changed = true;
    }

    void clear() override {
        m_pending.reset();
        m_changed = true;
    }

    void poll(std::vector<Event>& events) override {
        if (!m_changed) {
            return;
        }
        m_changed = false;
        if (m_fail) {
            events.push_back(Event{.kind = EventKind::Failed,
                                   .message = "Presence fails, as [presence.local] fail asks"});
            return;
        }
        std::string text;
        if (m_pending.has_value()) {
            text = std::format("{}\n{}\n{}\n{}/{}\n", one_line(m_pending->details),
                               one_line(m_pending->state), m_pending->started_at,
                               m_pending->party_size, m_pending->party_max);
        }
        if (const core::Result<void> written =
                m_files.write ? m_files.write(k_file, text)
                              : core::Result<void>{core::Error{core::ErrorCode::IoError,
                                                               "Presence was not started"}};
            !written.has_value()) {
            events.push_back(Event{.kind = EventKind::Failed, .message = written.error().message});
            return;
        }
        if (m_pending.has_value()) {
            DREAM_LOG_INFO("Presence: {}{}{}", m_pending->details,
                           m_pending->state.empty() ? "" : ", ", m_pending->state);
            events.push_back(Event{.kind = EventKind::Shown, .status = *m_pending});
        } else {
            DREAM_LOG_INFO("Presence: cleared");
            events.push_back(Event{.kind = EventKind::Cleared});
        }
    }

private:
    bool m_fail = false;
    core::UserFiles m_files;
    std::optional<Status> m_pending;
    bool m_changed = false;
};

core::Result<std::unique_ptr<PresenceService>> create(const core::Config& config) {
    bool fail = false;
    if (config.contains("presence.local.fail")) {
        const std::optional<bool> value = config.get_bool("presence.local.fail");
        if (!value.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'presence.local.fail' must be true or false"};
        }
        fail = *value;
    }
    return std::unique_ptr<PresenceService>{std::make_unique<LocalPresence>(fail)};
}

} // namespace

[[nodiscard]] core::Result<void> register_presence_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<PresenceService>{.name = "local", .create = &create});
}

} // namespace dream::modules
