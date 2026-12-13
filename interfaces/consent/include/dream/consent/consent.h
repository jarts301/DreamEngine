#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dream::consent {

// What the player agrees to about their data (ADR 0108). The runtime's Consent keeps the player's
// answers, given on the game's own screen or in the settings menu, and whatever sends data asks it
// first. A module of this interface is for the purposes that must be asked with a form that isn't
// the game's: Apple's tracking prompt, or an ad network's consent form. As with the store services
// (ADR 0094), nothing waits: results arrive as events, gathered once a frame by poll. The engine's
// backends are `null`, which has no form, and `local`, which plays one's answers; a game adds
// Apple's or Google's as a module of its own (ADR 0083, 0093).

enum class Purpose : std::uint8_t {
    // Events about how the game is played, sent to its makers.
    Analytics,
    // Reports of crashes, which describe the device.
    CrashReports,
    // Ads chosen from what is known of the player, which may follow them across apps.
    PersonalizedAds,
};

inline constexpr std::array<Purpose, 3> k_purposes{Purpose::Analytics, Purpose::CrashReports,
                                                   Purpose::PersonalizedAds};

// A purpose's name in configurations and files, such as "crash_reports".
[[nodiscard]] constexpr std::string_view to_string(Purpose purpose) noexcept {
    switch (purpose) {
    case Purpose::Analytics:
        return "analytics";
    case Purpose::CrashReports:
        return "crash_reports";
    case Purpose::PersonalizedAds:
        return "personalized_ads";
    }
    return "analytics";
}

enum class EventKind : std::uint8_t {
    // The player's answer about `purpose` is `granted`: just given, or given before and unchanged.
    Answered,
    // The form couldn't be shown, for `message`. The player's earlier answers stand.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    Purpose purpose = Purpose::Analytics;
    bool granted = false;
    std::string message;
};

class ConsentService {
public:
    static constexpr std::string_view k_module_interface = "consent";

    virtual ~ConsentService() = default;

    // Whether `purpose` is asked with this module's form, and so can be answered nowhere else.
    [[nodiscard]] virtual bool covers(Purpose purpose) const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Shows the form if the player must still be asked, and gives the answers as they stand
    // otherwise, which the player may have changed in the system's settings. Answered with
    // Answered for each purpose it covers, or Failed.
    virtual void request() = 0;

    // Shows the form again, or the system's setting for it, for a player who wants to change their
    // answer. Answered as request is.
    virtual void review() = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::consent
