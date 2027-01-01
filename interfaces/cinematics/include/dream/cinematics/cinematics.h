#pragma once

#include "dream/core/handle.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace dream::cinematics {

// Decides what happens when in a scene that plays by itself: where the camera looks from, how
// people walk, and what is heard and said (ADR 0197). It only decides: runtime::Cinematics carries
// it out. How a cinematic is described is the module's own.

struct CinematicTag;
using CinematicHandle = core::Handle<CinematicTag>;

// Where the camera is, and what it looks at. Entities are named as in the scene.
struct View {
    core::Vec3 position;
    // Empty, or the entity that `position` counts from, which the camera then goes along with.
    std::string_view follow;
    core::Vec3 target;
    // The same for `target`.
    std::string_view look_at;
    float vertical_fov_degrees = 45.0f;
    // To the camera's right.
    float roll_degrees = 0.0f;
};

struct Framing {
    View view;
    // The view it comes from, which is there in place of `view` while `weight` is 0.
    std::optional<View> before;
    float weight = 1.0f;
    // How much of the picture is the cinematic's: 0 for the game's own camera.
    float share = 1.0f;
};

struct Placement {
    std::optional<core::Vec3> position;
    // As a scene's `rotation`.
    std::optional<core::Vec3> rotation_degrees;
    // Less than 1 on its way there from where it was.
    float weight = 1.0f;
    // For the first of a move: where it is now is where it was.
    bool begins = false;
};

struct Clip {
    std::string_view entity;
    std::string_view clip;
    float fade_seconds = 0.3f;
    float speed = 1.0f;
    bool loop = false;
    // Goes on after the cinematic.
    bool stays = false;
};

struct Light {
    std::optional<float> intensity;
    std::optional<core::Vec3> color;
};

struct Sound {
    // The asset.
    std::string_view sound;
    // Empty, or where it is heard from.
    std::string_view entity;
    // Empty, or one of the project's audio groups.
    std::string_view group;
    float volume = 1.0f;
    bool loop = false;
};

// What time stands still for.
enum class Until : std::uint8_t {
    // The player has gone past the line that is said, or answered it.
    Line,
    // The conversation is over.
    End,
};

// Who carries it out.
class Stage {
public:
    virtual ~Stage() = default;

    // Each update that it has the camera, after everything else that moves.
    virtual void frame(const Framing& framing) = 0;
    virtual void place(std::string_view entity, const Placement& placement) = 0;
    // `since` is how long ago it was to begin, in seconds.
    virtual void clip(const Clip& clip, float since) = 0;
    virtual void light(std::string_view entity, const Light& light) = 0;
    // How much of a shape key an entity's model shows, such as a smile (ADR 0198), until the
    // cinematic ends.
    virtual void face(std::string_view entity, std::string_view key, float weight) {
        (void)entity;
        (void)key;
        (void)weight;
    }
    virtual void sound(const Sound& sound) = 0;
    virtual void event(std::string_view name) = 0;
    // Such as how dark the screen is, for the game to use as it likes.
    virtual void value(std::string_view name, float value) = 0;

    // Begins a conversation at a place, or goes on to its next line for none, unless the player has
    // gone on to it already. False, changing nothing, while the player has to answer first: it is
    // asked again the next update.
    [[nodiscard]] virtual bool talk(std::string_view place) = 0;
    [[nodiscard]] virtual bool is_waiting(Until until) = 0;
};

// Plays one cinematic at a time. Not thread-safe.
class Cinematics {
public:
    static constexpr std::string_view k_module_interface = "cinematics";

    virtual ~Cinematics() = default;

    // Fails for a mistake in the file, and says where.
    [[nodiscard]] virtual core::Result<CinematicHandle> create_cinematic(std::string_view text) = 0;
    // Stops it, if it plays.
    virtual void destroy_cinematic(CinematicHandle cinematic) = 0;
    // The assets it plays. Valid until it is destroyed.
    [[nodiscard]] virtual std::span<const std::string> sounds(CinematicHandle cinematic) const = 0;
    // In seconds, without what the player makes it wait.
    [[nodiscard]] virtual float length(CinematicHandle cinematic) const = 0;

    // From its start, with the next update, in place of one that plays.
    virtual void play(CinematicHandle cinematic) = 0;
    // Leaves all as it is.
    virtual void stop() = 0;

    // Time goes on. `stage` may create cinematics, and call nothing else of this object.
    virtual void update(float seconds, Stage& stage) = 0;
    // Goes at once to the end, or to where the player has to answer. All is left as if it had been
    // played, without its sounds.
    virtual void skip(Stage& stage) = 0;

    [[nodiscard]] virtual bool is_playing() const = 0;
    [[nodiscard]] virtual float time() const = 0;
};

} // namespace dream::cinematics
