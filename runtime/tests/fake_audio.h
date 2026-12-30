#pragma once

#include "dream/audio/audio.h"

#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dream::runtime::tests {

// Records what the runtime asks of an audio device.
struct FakeAudioState {
    std::map<std::uint32_t, bool> sounds; // Index to whether it streams.
    std::map<std::uint32_t, audio::PlayDesc> voices;
    std::vector<core::Vec3> positions;
    core::Vec3 listener;
    float music_volume = 1.0f;
    int suspends = 0;
    int resumes = 0;
    int updates = 0;
    // What a test has the device be able to do, and what it was told since.
    audio::Features features;
    double time = 0.0;
    audio::Echo echo;
    std::map<std::uint32_t, audio::Effect> effects;
    std::map<std::uint32_t, core::Vec3> places;
    std::vector<std::string> notes;
};

class FakeAudio final : public audio::AudioDevice {
public:
    explicit FakeAudio(FakeAudioState& state) : m_state(state) {}

    core::Result<audio::SoundHandle> create_sound(std::span<const std::byte> file,
                                                  bool stream) override {
        if (file.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument, "empty"};
        }
        m_state.sounds[++m_next] = stream;
        return audio::SoundHandle{.index = m_next, .generation = 1};
    }
    void destroy_sound(audio::SoundHandle sound) override {
        m_state.sounds.erase(sound.index);
    }
    std::optional<float> sound_length(audio::SoundHandle) const override {
        return std::nullopt;
    }
    core::Result<audio::VoiceHandle> play(audio::SoundHandle sound,
                                          const audio::PlayDesc& desc) override {
        if (!m_state.sounds.contains(sound.index)) {
            return core::Error{core::ErrorCode::InvalidArgument, "no sound"};
        }
        m_state.voices[++m_next] = desc;
        return audio::VoiceHandle{.index = m_next, .generation = 1};
    }
    void stop(audio::VoiceHandle voice) override {
        m_state.voices.erase(voice.index);
    }
    bool is_playing(audio::VoiceHandle voice) const override {
        return m_state.voices.contains(voice.index);
    }
    void set_volume(audio::VoiceHandle, float) override {}
    void set_pitch(audio::VoiceHandle, float) override {}
    void set_position(audio::VoiceHandle voice, core::Vec3 position) override {
        m_state.places[voice.index] = position;
        m_state.positions.push_back(position);
    }
    void set_listener(core::Vec3 position, core::Vec3, core::Vec3) override {
        m_state.listener = position;
    }
    void set_bus_volume(audio::Bus bus, float volume) override {
        if (bus == audio::Bus::Music) {
            m_state.music_volume = volume;
        }
    }
    float bus_volume(audio::Bus bus) const override {
        return bus == audio::Bus::Music ? m_state.music_volume : 1.0f;
    }
    void suspend() override {
        ++m_state.suspends;
    }
    void resume() override {
        ++m_state.resumes;
    }
    void update() override {
        ++m_state.updates;
    }
    std::size_t voice_count() const override {
        return m_state.voices.size();
    }
    audio::Features features() const override {
        return m_state.features;
    }
    double time() const override {
        return m_state.time;
    }
    void fade(audio::VoiceHandle voice, float level, float seconds) override {
        m_state.notes.push_back(std::format("fade {} {:.2f} {:.1f}", voice.index, level, seconds));
    }
    void stop_at(audio::VoiceHandle voice, double when, float seconds) override {
        m_state.notes.push_back(std::format("stop {} {:.2f} {:.1f}", voice.index, when, seconds));
    }
    void set_effect(audio::VoiceHandle voice, const audio::Effect& effect) override {
        m_state.effects[voice.index] = effect;
    }
    void set_echo(const audio::Echo& echo) override {
        m_state.echo = echo;
    }
    core::Result<audio::GroupHandle> create_group(audio::Bus bus) override {
        if (!m_state.features.groups) {
            return AudioDevice::create_group(bus);
        }
        return audio::GroupHandle{.index = ++m_next, .generation = 1};
    }
    void fade_group(audio::GroupHandle group, float level, float seconds) override {
        m_state.notes.push_back(std::format("group {} {:.2f} {:.1f}", group.index, level, seconds));
    }
    void set_group_paused(audio::GroupHandle group, bool paused) override {
        m_state.notes.push_back(std::format("{} {}", paused ? "pause" : "go on", group.index));
    }

private:
    FakeAudioState& m_state;
    std::uint32_t m_next = 0;
};

} // namespace dream::runtime::tests
