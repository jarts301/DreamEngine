// Online services within one program (ADR 0119), for tests and a game's own checks. Signing in
// always works. Matchmaking answers at the next poll with the newest server of the mode offered in
// this program, whose players are none, or else with the one in the settings:
//
//     [online_services.local]
//     address = "127.0.0.1"
//     port = 27015
//     server_key = ""          # The server's key, when it encrypts.

#include "dream/core/config.h"
#include "dream/core/json_text.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace online_services;

// The servers offered in this program, by any instance.
struct Offered {
    Server server;
    std::uint32_t players = 0;
    const void* owner = nullptr;
};

std::mutex& offered_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::vector<Offered>& offered() {
    static std::vector<Offered> servers;
    return servers;
}

class LocalOnline final : public OnlineService {
public:
    explicit LocalOnline(std::optional<Match> configured) : m_configured(std::move(configured)) {}

    ~LocalOnline() override {
        const std::scoped_lock lock(offered_mutex());
        std::erase_if(offered(), [this](const Offered& entry) { return entry.owner == this; });
    }

    bool available() const override {
        return true;
    }

    core::Result<void> start(const Context& context) override {
        core::Result<std::string> kept = context.files.read
                                             ? context.files.read(context.device_file)
                                             : core::Result<std::string>{core::Error{
                                                   core::ErrorCode::NotFound, "no files"}};
        if (kept.has_value() && !kept.value().empty()) {
            m_device = kept.value();
        } else {
            m_device = core::random_id();
            if (context.files.write) {
                if (core::Result<void> written = context.files.write(context.device_file, m_device);
                    !written.has_value()) {
                    return written.error();
                }
            }
        }
        return {};
    }

    void sign_in() override {
        m_signed_in = true;
        m_pending.push_back(Event{.kind = EventKind::SignedIn, .player = player()});
    }

    void find_match(std::string_view mode) override {
        if (!m_signed_in) {
            sign_in();
        }
        m_searching = std::string(mode);
    }

    void cancel_match() override {
        if (m_searching.has_value()) {
            m_searching.reset();
            m_pending.push_back(Event{.kind = EventKind::Cancelled});
        }
    }

    void offer_server(const Server& server) override {
        const std::scoped_lock lock(offered_mutex());
        std::erase_if(offered(), [this](const Offered& entry) { return entry.owner == this; });
        offered().push_back(Offered{.server = server, .owner = this});
    }

    void set_server_players(std::uint32_t players) override {
        const std::scoped_lock lock(offered_mutex());
        for (Offered& entry : offered()) {
            if (entry.owner == this) {
                entry.players = players;
            }
        }
    }

    void poll(std::vector<Event>& events) override {
        if (m_searching.has_value()) {
            events_for_search(*m_searching);
            m_searching.reset();
        }
        for (Event& event : m_pending) {
            events.push_back(std::move(event));
        }
        m_pending.clear();
    }

private:
    [[nodiscard]] std::string player() const {
        return "local-" + m_device.substr(0, 8);
    }

    void events_for_search(const std::string& mode) {
        std::optional<Match> found;
        {
            const std::scoped_lock lock(offered_mutex());
            for (auto entry = offered().rbegin(); entry != offered().rend(); ++entry) {
                if (entry->server.mode == mode) {
                    found = Match{.address = entry->server.address,
                                  .port = entry->server.port,
                                  .server_key = entry->server.server_key};
                    break;
                }
            }
        }
        if (!found.has_value()) {
            found = m_configured;
        }
        if (!found.has_value()) {
            m_pending.push_back(Event{.kind = EventKind::Failed,
                                      .message = std::format("No server plays '{}'", mode)});
            return;
        }
        m_pending.push_back(Event{.kind = EventKind::MatchFound, .player = player(),
                                  .match = *found});
    }

    std::optional<Match> m_configured;
    std::string m_device;
    bool m_signed_in = false;
    std::optional<std::string> m_searching;
    std::vector<Event> m_pending;
};

core::Result<std::unique_ptr<OnlineService>> create(const core::Config& config) {
    std::optional<Match> configured;
    if (const std::optional<std::string_view> address =
            config.get_string("online_services.local.address");
        address.has_value()) {
        const std::int64_t port = config.get_int("online_services.local.port").value_or(0);
        if (port <= 0 || port > 65535) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'online_services.local.port' must be from 1 to 65535"};
        }
        configured = Match{
            .address = std::string(*address),
            .port = static_cast<std::uint16_t>(port),
            .server_key =
                std::string(config.get_string("online_services.local.server_key").value_or("")),
        };
    }
    return std::unique_ptr<OnlineService>{std::make_unique<LocalOnline>(std::move(configured))};
}

} // namespace

[[nodiscard]] core::Result<void> register_online_services_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<OnlineService>{.name = "local", .create = &create});
}

} // namespace dream::modules
