#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "tests/conformance.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_audio_miniaudio(core::ModuleRegistry& registry);
std::uint64_t miniaudio_read_frames(audio::AudioDevice& device, std::span<float> interleaved_stereo);
}

// Without sound hardware, mixed only when read, so the tests control time.
std::unique_ptr<dream::audio::AudioDevice> make_device() {
    using namespace dream;
    core::ModuleRegistry registry;
    REQUIRE(modules::register_audio_miniaudio(registry).has_value());
    const core::Config config = core::Config::parse("[audio.miniaudio]\ndevice = false").value();
    const std::vector<std::string> preference{"miniaudio"};
    auto created = registry.create<audio::AudioDevice>(preference, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

namespace {

// The loudest sample in the next `seconds` of mixed output, at 48 kHz.
float peak(dream::audio::AudioDevice& device, float seconds) {
    std::vector<float> samples(static_cast<std::size_t>(seconds * 48000.0f) * 2);
    const std::uint64_t read = dream::modules::miniaudio_read_frames(device, samples);
    REQUIRE(read == samples.size() / 2);
    float loudest = 0.0f;
    for (const float sample : samples) {
        loudest = std::max(loudest, std::abs(sample));
    }
    return loudest;
}

} // namespace

TEST_CASE("miniaudio decodes WAV files and knows their length") {
    using namespace conformance;
    const auto device = make_device();
    const SoundHandle sound = device->create_sound(make_wav(0.5f), false).value();
    CHECK(*device->sound_length(sound) == doctest::Approx(0.5f).epsilon(0.01));

    const std::vector<std::byte> garbage(256, std::byte{0x5a});
    CHECK_FALSE(device->create_sound(garbage, false).has_value());
}

// Its format's length is a small negative number to a reader that keeps it in 32 bits with a sign:
// the one before read the same bytes forever (ADR 0139).
TEST_CASE("miniaudio refuses a WAV file whose chunk claims 4 GiB") {
    const auto device = make_device();
    std::vector<std::byte> file = conformance::make_wav(0.1f);
    file[16] = std::byte{0xf7};
    file[17] = file[18] = file[19] = std::byte{0xff};
    // The length of an extension to the format, none, which a chunk longer than 16 bytes has.
    file.insert(file.begin() + 36, 2, std::byte{0});
    CHECK_FALSE(device->create_sound(file, false).has_value());
    CHECK_FALSE(device->create_sound(file, true).has_value());
}

TEST_CASE("miniaudio mixes playing voices, and finished ones go away") {
    using namespace conformance;
    const auto device = make_device();
    const SoundHandle sound = device->create_sound(make_wav(0.25f), false).value();

    CHECK(peak(*device, 0.05f) == doctest::Approx(0.0f));
    const VoiceHandle voice = device->play(sound, PlayDesc{}).value();
    CHECK(peak(*device, 0.1f) > 0.2f);

    // Past the end of the sound it is silent, and the next update releases it.
    CHECK(peak(*device, 0.3f) > 0.0f);
    CHECK(peak(*device, 0.05f) == doctest::Approx(0.0f));
    CHECK_FALSE(device->is_playing(voice));
    device->update();
    CHECK(device->voice_count() == 0);
}

TEST_CASE("miniaudio scales voices by their volume and bus") {
    using namespace conformance;
    const auto device = make_device();
    const SoundHandle sound = device->create_sound(make_wav(1.0f), true).value();

    const VoiceHandle voice = device->play(sound, PlayDesc{.bus = Bus::Music, .looping = true}).value();
    const float full = peak(*device, 0.1f);
    CHECK(full > 0.2f);

    device->set_bus_volume(Bus::Music, 0.5f);
    peak(*device, 0.05f);
    CHECK(peak(*device, 0.1f) == doctest::Approx(full * 0.5f).epsilon(0.05));

    device->set_volume(voice, 0.0f);
    peak(*device, 0.05f);
    CHECK(peak(*device, 0.1f) < 0.01f);

    // Streamed sounds loop past their end.
    device->set_volume(voice, 1.0f);
    peak(*device, 1.2f);
    CHECK(device->is_playing(voice));
}

TEST_CASE("miniaudio makes far sounds quieter") {
    using namespace conformance;
    const auto device = make_device();
    const SoundHandle sound = device->create_sound(make_wav(1.0f), false).value();
    device->set_listener(dream::core::Vec3{}, dream::core::Vec3{0.0f, 0.0f, -1.0f},
                         dream::core::Vec3{0.0f, 1.0f, 0.0f});

    const VoiceHandle near_voice =
        device->play(sound, PlayDesc{.looping = true, .position = dream::core::Vec3{0.0f, 0.0f, -1.0f}})
            .value();
    peak(*device, 0.05f);
    const float near_peak = peak(*device, 0.1f);
    device->set_position(near_voice, dream::core::Vec3{0.0f, 0.0f, -20.0f});
    peak(*device, 0.1f);
    CHECK(peak(*device, 0.1f) < near_peak * 0.25f);
}

namespace {

// The strength of the next `seconds` of mixed output.
float strength(dream::audio::AudioDevice& device, float seconds) {
    std::vector<float> samples(static_cast<std::size_t>(seconds * 48000.0f) * 2);
    REQUIRE(dream::modules::miniaudio_read_frames(device, samples) == samples.size() / 2);
    float sum = 0.0f;
    for (const float sample : samples) {
        sum += sample * sample;
    }
    return std::sqrt(sum / static_cast<float>(samples.size()));
}

} // namespace

TEST_CASE("miniaudio starts voices on the same sample, and stops them after a fade") {
    using namespace conformance;
    const auto device = make_device();
    CHECK(device->features().timing);
    const SoundHandle sound = device->create_sound(make_wav(1.0f), false).value();
    const auto play = [&](double at) {
        return device->play(sound, PlayDesc{.looping = true, .start_at = at}).value();
    };
    const VoiceHandle first = play(0.2);
    CHECK(peak(*device, 0.1f) == 0.0f);
    CHECK(device->time() == doctest::Approx(0.1));
    CHECK(device->is_playing(first));
    const VoiceHandle second = play(0.2);
    CHECK(peak(*device, 0.1f) == 0.0f);
    // Twice as strong as one, so neither is ahead of the other.
    const float both = strength(*device, 0.5f);
    device->stop(second);
    CHECK(strength(*device, 0.5f) == doctest::Approx(both * 0.5f).epsilon(0.02));

    device->stop_at(first, device->time() + 0.4, 0.2f);
    CHECK(strength(*device, 0.2f) == doctest::Approx(both * 0.5f).epsilon(0.05));
    CHECK(strength(*device, 0.1f) < both * 0.45f);
    CHECK(device->is_playing(first));
    strength(*device, 0.1f);
    CHECK(peak(*device, 0.05f) < 0.001f);
    CHECK_FALSE(device->is_playing(first));
    device->update();
    CHECK(device->voice_count() == 0);
}

TEST_CASE("miniaudio fades voices from the level that they start with") {
    using namespace conformance;
    const auto device = make_device();
    const SoundHandle sound = device->create_sound(make_wav(1.0f), true).value();
    const VoiceHandle voice = device->play(sound, PlayDesc{.looping = true, .level = 0.0f}).value();
    CHECK(peak(*device, 0.2f) == 0.0f);
    device->fade(voice, 1.0f, 0.2f);
    const float rising = strength(*device, 0.1f);
    peak(*device, 0.1f);
    const float full = strength(*device, 0.1f);
    CHECK(rising > 0.01f);
    CHECK(rising < full * 0.6f);
    device->fade(voice, 0.5f, 0.0f);
    peak(*device, 0.05f);
    CHECK(strength(*device, 0.1f) == doctest::Approx(full * 0.5f).epsilon(0.03));
}

TEST_CASE("miniaudio muffles high tones more than low ones, and lets go of them again") {
    using namespace conformance;
    for (const float frequency : {150.0f, 5000.0f}) {
        CAPTURE(frequency);
        const auto device = make_device();
        const SoundHandle sound = device->create_sound(make_wav(1.0f, frequency), false).value();
        const VoiceHandle voice = device->play(sound, PlayDesc{.looping = true}).value();
        const float open = strength(*device, 0.2f);
        // One with nothing to it changes nothing.
        device->set_effect(voice, Effect{});
        strength(*device, 0.2f);
        CHECK(strength(*device, 0.2f) == doctest::Approx(open).epsilon(0.03));
        device->set_effect(voice, Effect{.low_pass = 600.0f});
        strength(*device, 0.3f);
        const float muffled = strength(*device, 0.2f);
        CHECK((frequency < 1000.0f ? muffled > open * 0.85f : muffled < open * 0.05f));
        device->set_effect(voice, Effect{.volume = 0.5f});
        strength(*device, 0.3f);
        CHECK(strength(*device, 0.2f) == doctest::Approx(open * 0.5f).epsilon(0.03));
        // From its first sample on.
        device->stop(voice);
        CHECK(device->play(sound, PlayDesc{.effect = Effect{.volume = 0.0f}}).has_value());
        // Each of miniaudio's groups keeps back the last sample of the one before.
        std::vector<float> kept(2 * 4);
        CHECK(dream::modules::miniaudio_read_frames(*device, kept) == 4);
        CHECK(peak(*device, 0.1f) < 1e-6f);
    }
}

TEST_CASE("miniaudio's echo goes on after a sound, as long as the place has it do") {
    using namespace conformance;
    const auto after = [](float seconds, float echo) {
        const auto device = make_device();
        device->set_echo(Echo{.seconds = seconds, .softness = 0.2f});
        const SoundHandle sound = device->create_sound(make_wav(0.1f), false).value();
        CHECK(device->play(sound, PlayDesc{.effect = Effect{.echo = echo}}).has_value());
        const float loudest = peak(*device, 0.3f);
        CHECK(loudest < 1.0f);
        const float then = strength(*device, 0.2f);
        // It dies away, rather than ring on.
        strength(*device, seconds);
        CHECK(strength(*device, 0.2f) <= then * 0.05f + 1e-6f);
        strength(*device, 0.5f);
        CHECK(peak(*device, 0.1f) < 1e-6f);
        return then;
    };
    CHECK(after(2.0f, 0.0f) < 1e-6f);
    const float hall = after(3.0f, 0.5f);
    const float room = after(0.4f, 0.5f);
    CHECK(hall > 0.001f);
    CHECK(hall > room * 3.0f);

    // It is turned down with the effects.
    const auto device = make_device();
    device->set_bus_volume(Bus::Effects, 0.0f);
    const SoundHandle sound = device->create_sound(make_wav(0.1f), false).value();
    CHECK(device->play(sound, PlayDesc{.effect = Effect{.echo = 1.0f}}).has_value());
    CHECK(peak(*device, 0.5f) < 1e-6f);
}

TEST_CASE("miniaudio fades, muffles and pauses the voices of a group together") {
    using namespace conformance;
    const auto device = make_device();
    const SoundHandle sound = device->create_sound(make_wav(1.0f, 4000.0f), false).value();
    const GroupHandle world = device->create_group(Bus::Effects).value();
    CHECK_FALSE(device->create_group(Bus::Count).has_value());
    const VoiceHandle inside =
        device->play(sound, PlayDesc{.looping = true, .group = world}).value();
    const float open = strength(*device, 0.2f);
    CHECK(open > 0.1f);

    device->set_group_effect(world, Effect{.low_pass = 300.0f});
    strength(*device, 0.3f);
    CHECK(strength(*device, 0.1f) < open * 0.05f);
    device->set_group_effect(world, Effect{});
    device->fade_group(world, 0.5f, 0.1f);
    strength(*device, 0.3f);
    CHECK(strength(*device, 0.1f) == doctest::Approx(open * 0.5f).epsilon(0.03));

    // What isn't in it goes on.
    device->set_group_paused(world, true);
    strength(*device, 0.05f);
    CHECK(peak(*device, 0.1f) < 1e-6f);
    device->update();
    CHECK(device->is_playing(inside));
    const VoiceHandle outside = device->play(sound, PlayDesc{.looping = true}).value();
    CHECK(strength(*device, 0.1f) == doctest::Approx(open).epsilon(0.03));
    device->stop(outside);
    device->set_group_paused(world, false);
    strength(*device, 0.05f);
    CHECK(strength(*device, 0.1f) == doctest::Approx(open * 0.5f).epsilon(0.03));

    device->destroy_group(world);
    device->destroy_group(world);
    CHECK(device->voice_count() == 0);
    CHECK_FALSE(device->play(sound, PlayDesc{.group = world}).has_value());
}

TEST_CASE("miniaudio turns down what a group's voices have echo along with them") {
    using namespace conformance;
    // What is left of a voice that only echoes, once `change` was made to its group or bus.
    const auto after = [](auto change) {
        const auto device = make_device();
        device->set_echo(Echo{.seconds = 0.2f});
        const SoundHandle sound = device->create_sound(make_wav(1.0f, 4000.0f), false).value();
        const GroupHandle world = device->create_group(Bus::Music).value();
        // Too quiet to hear itself, next to its echo.
        const PlayDesc desc{
            .looping = true, .group = world, .effect = Effect{.volume = 0.01f, .echo = 100.0f}};
        CHECK(device->play(sound, desc).has_value());
        strength(*device, 0.5f);
        change(*device, world);
        strength(*device, 1.0f);
        return strength(*device, 0.2f);
    };
    const float as_it_is = after([](AudioDevice&, GroupHandle) {});
    CHECK(as_it_is > 0.1f);
    CHECK(after([](AudioDevice& device, GroupHandle world) {
              device.set_group_paused(world, true);
          }) < 1e-6f);
    CHECK(after([](AudioDevice& device, GroupHandle world) {
              device.fade_group(world, 0.0f, 0.1f);
          }) < 1e-6f);
    CHECK(after([](AudioDevice& device, GroupHandle) { device.set_bus_volume(Bus::Music, 0.0f); }) <
          1e-6f);
    CHECK(after([](AudioDevice& device, GroupHandle world) {
              device.set_group_effect(world, Effect{.low_pass = 300.0f});
          }) < as_it_is * 0.05f);
}
