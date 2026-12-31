#pragma once

#include "dream/audio/audio.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/world.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dream::runtime {

class Acoustics;
class App;

// A sound file loaded through the AssetManager. Files over 256 KB, such as music, are streamed.
class SoundAsset {
public:
    SoundAsset(audio::AudioDevice& device, audio::SoundHandle handle)
        : m_device(&device), m_handle(handle) {}

    SoundAsset(SoundAsset&& other) noexcept
        : m_device(other.m_device), m_handle(std::exchange(other.m_handle, audio::SoundHandle{})) {}

    SoundAsset& operator=(SoundAsset&&) = delete;

    ~SoundAsset() {
        if (m_handle.is_valid()) {
            m_device->destroy_sound(m_handle);
        }
    }

    [[nodiscard]] audio::SoundHandle get() const noexcept {
        return m_handle;
    }

private:
    audio::AudioDevice* m_device;
    audio::SoundHandle m_handle;
};

// A sound played by an entity, once, when Audio first sees it with `autoplay`. With `spatial`, it
// is heard from the entity's position, which it follows. Removing the component stops it.
struct AudioSource {
    AssetRef<SoundAsset> sound;
    audio::PlayDesc desc;
    bool autoplay = true;
    bool spatial = false;
};

// Where the player hears from, usually on the camera's entity. Only the first one is used.
struct AudioListener {};

// Plays sounds through the audio module listed in the project configuration. Typical use:
//
//     on_start:   audio.initialize(app);
//     on_update:  audio.update(world.get(), seconds);   // After World::update_transforms.
//
// It suspends output while the program is in the background. Scene files get the components
// "audio_source" and "audio_listener":
//
//     [entities.radio.audio_source]
//     sound = "assets:/sounds/song.wav"
//     bus = "music"                 # "effects" (the default), "music" or "interface".
//     group = "world"               # In place of a bus: one of audio.groups.
//     volume = 1.0                  # The rest are optional too.
//     pitch = 1.0
//     loop = false
//     autoplay = true
//     spatial = false               # Heard from the entity's position.
//     min_distance = 1.0
//     max_distance = 50.0
//
//     [entities.camera.audio_listener]
//
// Starting bus volumes come from
//
//     [audio]
//     effects_volume = 1.0
//     music_volume = 1.0
//     interface_volume = 1.0
//     muted = false                 # Silences every bus, as the samples' test configs do.
//
//     [audio.groups.world]          # Sounds to fade, muffle or pause together (ADR 0180).
//     bus = "effects"               # The default.
//     volume = 0.8                  # 1 by default.
//
//     audio.pause_group(audio.group("world"), true);   // While a menu is open.
//
// While muted, every bus plays at 0, but set_bus_volume and bus_volume still keep and report the
// volumes the game sets, so a game that saves its player's volumes doesn't save silence.
class Audio {
public:
    Audio() = default;
    ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<audio::AudioDevice> backend);

    // Moves the listener, starts sources and follows them, stops the voices of sources that are
    // gone, and releases finished voices. `world` may be null. Passing another world stops the
    // previous world's sources. Acoustics needs `seconds`, those since the last call.
    void update(const World* world, float seconds = 0.0f);

    // The voice an entity's AudioSource is playing, if it started.
    [[nodiscard]] audio::VoiceHandle source_voice(Entity entity) const;

    // A sound not tied to an entity. Returns an invalid handle if it can't play.
    audio::VoiceHandle play(const AssetRef<SoundAsset>& sound, const audio::PlayDesc& desc = {});

    // The same, heard from a place in the world.
    audio::VoiceHandle play_at(const AssetRef<SoundAsset>& sound, core::Vec3 position,
                               audio::PlayDesc desc = {});

    void stop(audio::VoiceHandle voice);
    // For a voice from play_at whose place changes.
    void move(audio::VoiceHandle voice, core::Vec3 position);

    // One of `audio.groups`, for PlayDesc::group and those below. Not valid, which they all ignore,
    // for one that isn't there or an audio module without groups.
    [[nodiscard]] audio::GroupHandle group(std::string_view name) const;
    // On top of the volume in the settings.
    void fade_group(audio::GroupHandle group, float level, float seconds);
    // Such as Effect{.low_pass = 500.0f} for the world as heard from under water.
    void set_group_effect(audio::GroupHandle group, const audio::Effect& effect);
    void pause_group(audio::GroupHandle group, bool paused);

    void set_bus_volume(audio::Bus bus, float volume);
    [[nodiscard]] float bus_volume(audio::Bus bus) const;

    // Whether `audio.muted` silenced every bus.
    [[nodiscard]] bool muted() const noexcept {
        return m_muted;
    }

    // Null until initialized.
    [[nodiscard]] audio::AudioDevice* device() noexcept {
        return m_device.get();
    }

private:
    friend class Acoustics;

    // A voice heard from a place, and where that is.
    struct Placed {
        audio::VoiceHandle voice;
        core::Vec3 position;
    };
    struct Group {
        audio::GroupHandle handle;
        audio::Bus bus = audio::Bus::Effects;
        float volume = 1.0f;
    };

    [[nodiscard]] core::Result<void> create_groups(const App& app);
    [[nodiscard]] core::Result<audio::VoiceHandle> start(audio::SoundHandle sound,
                                                         audio::PlayDesc desc);

    std::unique_ptr<audio::AudioDevice> m_device;
    std::map<std::string, Group, std::less<>> m_groups;
    std::vector<Placed> m_placed;
    Acoustics* m_acoustics = nullptr;
    std::vector<Subscription> m_subscriptions;
    std::unordered_map<Entity, audio::VoiceHandle> m_source_voices;
    // Its World::id, or 0 for none: the next world can get the last one's address.
    std::uint64_t m_last_world = 0;
    // The volume the game set for each bus, which the device plays at 0 while muted.
    std::array<float, static_cast<std::size_t>(audio::Bus::Count)> m_bus_volumes{};
    bool m_muted = false;
};

} // namespace dream::runtime
