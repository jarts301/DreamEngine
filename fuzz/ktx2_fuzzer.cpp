// Cooked textures: KTX2 files, for a device that takes each of the compressed formats or none.
#include "fuzz.h"

#include "dream/texture_decoder/texture_decoder.h"
#include "fake_device.h"

namespace dream::modules {
[[nodiscard]] core::Result<void> register_texture_decoder_ktx(core::ModuleRegistry& registry);
}

using namespace dream;

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const auto decoder = fuzz::make_module<texture_decoder::TextureDecoder>(
        modules::register_texture_decoder_ktx, "ktx");
    if (size == 0) {
        return 0;
    }
    // The last byte, so that a seed is the file with one byte more.
    runtime::tests::FakeDeviceState state;
    if (data[size - 1] % 3 == 1) {
        state.compressed_formats = {rhi::TextureFormat::Bc7Srgb, rhi::TextureFormat::Bc7Unorm};
    } else if (data[size - 1] % 3 == 2) {
        state.compressed_formats = {rhi::TextureFormat::Astc4x4Srgb,
                                    rhi::TextureFormat::Astc4x4Unorm};
    }
    const runtime::tests::FakeDevice device(state);
    static_cast<void>(decoder->decode(std::as_bytes(std::span(data, size - 1)), device));
    return 0;
}
