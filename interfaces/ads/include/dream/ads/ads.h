#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dream::ads {

// Ads in a game (ADR 0096): banners, full-screen ads between levels, and rewarded ads the player
// chooses to watch for something in the game. As with the other store services (ADR 0094),
// nothing waits: a game asks for an ad to be loaded, shows it once it has, and the results arrive
// as events, gathered once a frame by poll. Each placement, a place in the game where an ad goes,
// has its format and reward set where the ad network's are, in its dashboard or the
// configuration; the game names only the placement. The engine's backends are `null`, which has no
// ads, and `local`, which plays an ad's events without showing one; a game adds an ad network's as
// a module of its own (ADR 0083, 0093).

enum class EventKind {
    // `placement` has an ad ready to show, chosen from what is known of the player if
    // `personalized`.
    Loaded,
    // `placement`'s ad is on screen. A full-screen ad covers the game until Closed: pause its
    // play and sound in between.
    Shown,
    // The player earned `placement`'s reward, `amount` of `reward`, by watching its ad. Comes
    // before Closed; a player who closes the ad early gets Closed alone.
    Rewarded,
    // `placement`'s ad is off screen. A full-screen ad must be loaded again before it shows again.
    Closed,
    // A request about `placement` failed, for `message`: there was no ad to load, as happens
    // often, or nothing loaded to show.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    std::string placement;
    std::string reward;
    std::int64_t amount = 0;
    bool personalized = false;
    std::string message;
};

class AdService {
public:
    static constexpr std::string_view k_module_interface = "ads";

    virtual ~AdService() = default;

    // Whether there is a service behind it. `null` has none: nothing loads.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Whether ads may be chosen for this player from what is known of them, which needs their
    // consent where the law asks for it. False until set: ads are then chosen without it. Applies
    // to ads loaded after it is set.
    virtual void set_personalized(bool personalized) = 0;

    // Loads an ad for `placement`. Answered with Loaded or Failed.
    virtual void load(std::string_view placement) = 0;

    // Shows `placement`'s loaded ad. Answered with Shown, then Rewarded for a rewarded ad watched
    // to its end, then Closed once it is off screen; or Failed, also when nothing was loaded.
    virtual void show(std::string_view placement) = 0;

    // Takes `placement`'s banner off screen. Answered with Closed, or nothing when none is shown.
    virtual void hide(std::string_view placement) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::ads
