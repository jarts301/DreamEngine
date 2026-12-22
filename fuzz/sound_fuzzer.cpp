// Sounds: WAV, MP3 and FLAC files, read whole by miniaudio and in pieces by dr_libs, which the
// portaudio module reads with.
#include "fuzz.h"

#include "decoder.h"
#include "dream/audio/audio.h"

#include <array>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_audio_miniaudio(core::ModuleRegistry& registry);
}

using namespace dream;

namespace {

void read_in_pieces(std::span<const std::byte> file) {
    const auto decoder = modules::portaudio_backend::Decoder::open(file);
    if (decoder == nullptr || decoder->channels() == 0) {
        return;
    }
    static_cast<void>(decoder->frame_count());
    constexpr std::size_t k_frames = 256;
    std::vector<float> piece(k_frames * decoder->channels());
    // A small file can stand for hours of silence.
    for (int i = 0; i < 64 && decoder->read(piece.data(), k_frames) == k_frames; ++i) {
    }
    if (decoder->rewind()) {
        static_cast<void>(decoder->read(piece.data(), k_frames));
    }
}

} // namespace

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const auto device = [] {
        core::ModuleRegistry registry;
        // No sound hardware: nothing plays.
        const core::Config config =
            core::Config::parse("[audio.miniaudio]\ndevice = false\n").value();
        if (!modules::register_audio_miniaudio(registry).has_value()) {
            std::abort();
        }
        auto created =
            registry.create<audio::AudioDevice>(std::vector<std::string>{"miniaudio"}, config);
        if (!created.has_value()) {
            std::abort();
        }
        return std::move(created.value().instance);
    }();
    const auto file = std::as_bytes(std::span(data, size));
    for (const bool stream : {false, true}) {
        const auto sound = device->create_sound(file, stream);
        if (sound.has_value()) {
            device->destroy_sound(sound.value());
        }
    }
    read_in_pieces(file);
    return 0;
}
