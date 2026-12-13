#pragma once

#include "dream/core/result.h"
#include "dream/platform/platform.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dream::analytics {

// Events about how a game is played, such as a level finished, for its makers to learn from
// (ADR 0108). The runtime's Analytics gathers them, only once the player has agreed, and hands
// them over in batches. As with crash uploads (ADR 0043), a module only turns a batch into the
// requests its service takes; the runtime sends them through the platform, so a module needs no
// network code of its own and can be tested without a network.

using Value = std::variant<bool, std::int64_t, double, std::string>;

struct Property {
    std::string name;
    Value value;
};

struct Event {
    std::string name;
    std::vector<Property> properties;
    // When it happened, in milliseconds since 1970.
    std::int64_t unix_milliseconds = 0;
};

// What every event of a batch shares.
struct Context {
    std::string application;
    // The game's version, such as "1.4.2", or empty (ADR 0048).
    std::string application_version;
    // Such as "windows" or "ios".
    std::string platform;
    std::string engine_version;
    // Random, made when the player agreed and forgotten when they change their mind. It tells
    // players apart without saying who they are.
    std::string player;
    // Random, another for each run of the game.
    std::string session;
};

// Sends one request, and gives the answer. Fails when the network does.
using Sender = std::function<core::Result<platform::HttpResponse>(const platform::HttpRequest&)>;

class AnalyticsBackend {
public:
    static constexpr std::string_view k_module_interface = "analytics";

    virtual ~AnalyticsBackend() = default;

    // Whether this module takes events at all. `null` doesn't, so none are gathered.
    [[nodiscard]] virtual bool available() const = 0;

    // Delivers a batch, through `send` where it goes to a service. Called from a thread of the
    // runtime's, one batch at a time. A batch that fails with ErrorCode::IoError, as without a
    // network, is tried again later; any other failure means it never will be taken, and it is
    // dropped.
    [[nodiscard]] virtual core::Result<void> deliver(std::span<const Event> events,
                                                     const Context& context,
                                                     const Sender& send) = 0;
};

} // namespace dream::analytics
