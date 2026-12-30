#pragma once

#include "dream/acoustics/acoustics.h"
#include "dream/audio/audio.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/physics3d/physics3d.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace dream::runtime {

class App;
class Audio;
class DebugLines;
class Physics3D;
class World;

// How a room echoes. A box around the entity's place, along the world's axes. In scene files, all
// of it but `half_extents` optional:
//
//     [entities.hall.sound_room]
//     half_extents = [8.0, 2.0, 5.0]
//     offset = [0.0, 2.0, 0.0]
//     echo = 0.6                     # How much, from 0 to 1.
//     seconds = 2.5                  # For how long.
//     softness = 0.3                 # From 0, as between tiles, to 1, as between curtains.
struct SoundRoom {
    core::Vec3 half_extents{5.0f, 1.5f, 5.0f};
    core::Vec3 offset;
    float echo = 0.3f;
    float seconds = 1.0f;
    float softness = 0.5f;
};

// A hole between the rooms at its two sides, or between a room and the open air, such as a doorway.
// Its sides are along its shortest edge. In scene files:
//
//     [entities.doorway.sound_opening]
//     half_extents = [0.6, 1.0, 0.1]
//     offset = [0.0, 1.0, 0.0]
//     open = 1.0                     # 0 while its door is closed.
struct SoundOpening {
    core::Vec3 half_extents{0.5f, 1.0f, 0.1f};
    core::Vec3 offset;
    // For the game to change with the door.
    float open = 1.0f;
};

// Has the placed sounds of Audio come through doors, sound muffled behind walls and echo as the
// room does, with the project's acoustics module (ADR 0181). Typical use:
//
//     on_start:   audio.initialize(app); acoustics.initialize(app, audio);   // before scenes
//                 acoustics.stop_at_walls(&physics, physics.layers({"level"}).value());
//     on_update:  audio.update(world.get(), seconds);
//
// It covers what is heard from a place, by play_at or a `spatial` source, and nothing else: music
// and the interface stay as they are. In a world without rooms, sounds are only muffled by what
// stands in the way.
class Acoustics {
public:
    Acoustics() = default;
    ~Acoustics();
    Acoustics(const Acoustics&) = delete;
    Acoustics& operator=(const Acoustics&) = delete;

    // Creates the configured acoustics module, and registers the scene components. Fails if the
    // project lists none. Audio::update runs it from then on.
    [[nodiscard]] core::Result<void> initialize(App& app, Audio& audio);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, Audio& audio,
                                                std::unique_ptr<acoustics::Acoustics> module);

    // Bodies in these layers muffle what is behind them in the same room. `physics` must outlive
    // this, or be replaced with nullptr, for none, as at first.
    void stop_at_walls(const Physics3D* physics,
                       std::uint32_t layers = physics3d::k_all_layers) noexcept {
        m_physics = physics;
        m_walls = layers;
    }

    // Rooms in blue, openings in green to red as they close, and a yellow line to where each sound
    // is heard from.
    void debug_draw(const World& world, DebugLines& lines) const;

private:
    friend class Audio;

    // For Audio: where to hear each of its voices from, and a voice about to start.
    void place(const World* world, float seconds);
    void begin(audio::PlayDesc& desc);
    void read_rooms(const World& world);

    std::unique_ptr<acoustics::Acoustics> m_module;
    Audio* m_audio = nullptr;
    const Physics3D* m_physics = nullptr;
    std::uint32_t m_walls = physics3d::k_all_layers;
    core::Vec3 m_listener;
    // Whether there is anyone to hear.
    bool m_listens = false;
    // Kept to reuse their memory.
    std::vector<acoustics::Room> m_rooms;
    std::vector<acoustics::Opening> m_openings;
    std::vector<acoustics::Source> m_sources;
    std::vector<acoustics::Heard> m_heard;
};

} // namespace dream::runtime
