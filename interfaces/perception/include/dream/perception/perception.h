#pragma once

#include "dream/core/math/vector.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace dream::perception {

// Decides whom each watcher, such as an enemy, has noticed, by what it sees and hears, and how
// sure it is (ADR 0178). It knows of no walls: the runtime answers whether something is in the way.

struct Senses {
    // How far it sees, in meters, and how wide, in degrees from side to side.
    float sight = 14.0f;
    float angle = 110.0f;
    // It notices whoever is this near, wherever it looks.
    float close = 1.2f;
    // How well it hears: 1 hears a noise as far as the noise carries, 0 hears nothing.
    float hearing = 1.0f;
    // How long someone must be in plain sight to be noticed, right in front of it. Longer farther
    // away and to its sides.
    float notice_seconds = 0.3f;
    // How long it remembers someone it no longer sees or hears.
    float forget_seconds = 8.0f;
};

struct Watcher {
    // The same from one update to the next.
    std::uint64_t id = 0;
    core::Vec3 eyes;
    // Where it looks. Unit length.
    core::Vec3 forward{0.0f, 0.0f, -1.0f};
    Senses senses;
    // Whom it looks for, as bits.
    std::uint32_t groups = 0xFFFF'FFFF;
};

// Someone who can be noticed, such as the player.
struct Subject {
    std::uint64_t id = 0;
    // Places on them that can be seen, such as the head and the chest. One in sight is enough, but
    // more are noticed sooner.
    std::span<const core::Vec3> points;
    // How well they show: 0 can't be seen, 1 is plain, and less is for the dark or a hiding place.
    float visible = 1.0f;
    std::uint32_t groups = 1;
};

struct Noise {
    core::Vec3 position;
    // How far it carries, in meters, with nothing in between.
    float reach = 10.0f;
    // Who made it, or 0 for something else, such as a thrown bottle.
    std::uint64_t subject = 0;
    std::uint32_t groups = 1;
};

// What a watcher knows of a subject, or of noises that no subject made.
struct Awareness {
    // 0 for noises of no subject.
    std::uint64_t subject = 0;
    // From 0, nothing, to 1, when it has noticed them. It falls once they are out of sight.
    float level = 0.0f;
    // From when `level` gets to 1 until it is back at 0.
    bool noticed = false;
    // Now, in this update.
    bool sees = false;
    bool hears = false;
    // Where they were last seen or heard.
    core::Vec3 position;
    // How long ago that was.
    float seconds = 0.0f;
};

// Answers what is between two places.
class Sight {
public:
    virtual ~Sight() = default;

    // Whether nothing is in the way. `subject` is 0 when `to` isn't on one.
    [[nodiscard]] virtual bool clear(std::uint64_t watcher, core::Vec3 from, core::Vec3 to,
                                     std::uint64_t subject) = 0;
};

class Perception {
public:
    static constexpr std::string_view k_module_interface = "perception";

    virtual ~Perception() = default;

    // Moves on by `seconds`. `noises` are those since the last update. A watcher or a subject that
    // isn't given any more is forgotten.
    virtual void update(float seconds, std::span<const Watcher> watchers,
                        std::span<const Subject> subjects, std::span<const Noise> noises,
                        Sight& sight) = 0;

    // Everyone that this watcher knows something of, the surest first. Valid until the next call
    // of another function.
    [[nodiscard]] virtual std::span<const Awareness> known(std::uint64_t watcher) const = 0;

    // Has a watcher know where someone is at once, such as when it is hit or another tells it.
    virtual void tell(std::uint64_t watcher, std::uint64_t subject, core::Vec3 position) = 0;
    // Has it forget everyone, such as once it has given up looking.
    virtual void forget(std::uint64_t watcher) = 0;
};

} // namespace dream::perception
