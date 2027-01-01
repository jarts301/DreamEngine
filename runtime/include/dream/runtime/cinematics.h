#pragma once

#include "dream/audio/audio.h"
#include "dream/cinematics/cinematics.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dream::runtime {

class App;
class Audio;
class Conversation;
class Physics3D;
class World;

// A cinematic's text, which the project's cinematics module reads.
struct CinematicAsset {
    std::string text;
};

// Plays scenes that run by themselves, such as a meeting or a door that gives way, with the
// project's cinematics module (ADR 0197). Typical use:
//
//     on_start:   cinematics.initialize(app, {.audio = &audio, .conversation = &talk});
//     the player comes in:
//                 cinematics.play("assets:/cinematics/meeting.cine.toml");
//     on_update:  physics.update_transforms(app.fixed_step_alpha());
//                 camera.update(app, seconds);
//                 if (input.was_pressed("skip")) { cinematics.skip(); }
//                 // After what moves the camera and people:
//                 cinematics.update(*world, seconds);
//                 animation.update(*world, seconds);
//                 faces.update(*world, seconds);           // If any.
//                 world->update_transforms();
//                 // And what the file has happen for the game:
//                 react_to(cinematics.events());
//
// It borrows the world's active camera, which mustn't have a parent, and gives it back: what the
// game does with the camera meanwhile shows again at the end. So the game's own camera goes on as
// always. While is_playing, leave the player's input out. What it shows on a Face goes at the end,
// for which Faces::update comes after this.
//
// People are entities by the names they have in the scene. One with an AnimatorGraph lends it for
// as long as it has clips of the cinematic, and gets it back at the end. Lights stay as the
// cinematic left them, and so do places.
class Cinematics {
public:
    // What it plays with. All may be null, and must outlive this otherwise: what needs one that
    // isn't there is left out.
    struct Uses {
        Audio* audio = nullptr;
        Conversation* conversation = nullptr;
        // Takes the bodies and characters of those it moves along.
        Physics3D* physics = nullptr;
    };

    Cinematics();
    ~Cinematics();
    Cinematics(const Cinematics&) = delete;
    Cinematics& operator=(const Cinematics&) = delete;

    // Creates the configured cinematics module. Fails if the project lists none.
    [[nodiscard]] core::Result<void> initialize(App& app, const Uses& uses);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, const Uses& uses,
                                                std::unique_ptr<cinematics::Cinematics> module);

    // Reads a cinematic and its sounds, such as behind a loading screen. play does it otherwise.
    [[nodiscard]] core::Result<void> load(std::string_view path);

    // Begins with the next update, in place of one that plays. When its file changes as it plays,
    // it begins again.
    [[nodiscard]] core::Result<void> play(std::string_view path);
    // With the next update: to its end, or to where the player has to answer, with everything left
    // as if it had been played.
    void skip() noexcept;
    // With the next update, and leaves people where they are.
    void stop() noexcept;

    // From play until the update in which it ends.
    [[nodiscard]] bool is_playing() const noexcept {
        return m_playing != nullptr;
    }
    // In seconds. Time stands still while it waits for the player.
    [[nodiscard]] float time() const noexcept;
    [[nodiscard]] float length() const noexcept;

    // Call once a frame.
    void update(World& world, float seconds);

    // What the file had happen for the game in the last update. Valid until the next.
    [[nodiscard]] std::span<const std::string> events() const noexcept {
        return m_events;
    }
    // One of its values now, such as how dark the screen is. `otherwise` while none plays that has
    // it.
    [[nodiscard]] float value(std::string_view name, float otherwise = 0.0f) const;

private:
    struct Loaded;
    class Actors;

    // The camera's own fields that a cinematic changes.
    struct CameraState {
        core::Vec3 position;
        core::Quat rotation;
        std::optional<core::Vec3> target;
        float fov = 60.0f;
        bool operator==(const CameraState&) const = default;
    };
    struct Placed {
        core::Vec3 position;
        core::Quat rotation;
    };
    // How an entity was animated before.
    struct Lent {
        std::optional<AnimatorGraph> graph;
        std::optional<Animator> animator;
        bool stays = false;
    };

    [[nodiscard]] core::Result<Loaded*> loaded(std::string_view path);
    [[nodiscard]] core::Result<void> read(Loaded& cinematic);
    // Gives everything back.
    void finish(World& world);
    void give_camera_back(World& world);

    App* m_app = nullptr;
    Uses m_uses;
    std::unique_ptr<cinematics::Cinematics> m_module;
    std::map<std::string, std::unique_ptr<Loaded>, std::less<>> m_loaded;

    Loaded* m_playing = nullptr;
    bool m_begins = false;
    bool m_skips = false;
    bool m_stops = false;
    // The World::id it plays in.
    std::uint64_t m_world = 0;

    // The game's camera, and what was last written over it.
    Entity m_camera = k_no_entity;
    CameraState m_own;
    std::optional<CameraState> m_written;
    std::unordered_map<Entity, Placed> m_came_from;
    std::unordered_map<Entity, Lent> m_lent;
    // What faces showed of a shape key before, or nothing for what the clips did.
    std::map<std::pair<Entity, std::string>, std::optional<float>> m_faces;
    // Those that a skip cuts off, and those that go on until the end.
    std::vector<audio::VoiceHandle> m_voices;
    std::vector<audio::VoiceHandle> m_looping;
    // The conversation's turn that the cinematic has come to. The player may be ahead of it.
    std::uint64_t m_turn = 0;

    std::vector<std::string> m_events;
    std::map<std::string, float, std::less<>> m_values;
    // Said once for each cinematic that plays.
    std::set<std::string, std::less<>> m_missing;
};

} // namespace dream::runtime
