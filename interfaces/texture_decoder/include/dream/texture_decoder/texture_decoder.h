#pragma once

#include "dream/core/result.h"
#include "dream/rhi/rhi.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace dream::texture_decoder {

// Reads the KTX2 textures the build cooked (ADR 0024, 0043) into a format the device draws. The
// texture cooker a project picks writes the files, and the decoder it lists for the platform reads
// them; a project that cooks no textures lists "null", or nothing, and links no KTX library.

// A texture as the device takes it: every level, largest first, in `desc.format`.
struct Decoded {
    rhi::TextureDesc desc;
    std::vector<std::byte> pixels;
};

// What a file holds, for having only its smaller levels in memory (ADR 0195).
struct Levels {
    // As decode would describe it.
    rhi::TextureDesc desc;
    // For each level, how many bytes from the start of the file hold it and every smaller one, with
    // all else that decoding them takes.
    std::vector<std::uint64_t> file_bytes;
};

class TextureDecoder {
public:
    static constexpr std::string_view k_module_interface = "texture_decoder";

    virtual ~TextureDecoder() = default;

    // A cooked texture, transcoded for `device` where it needs to be. Fails for a file that isn't
    // one this decoder reads. Loading threads call it too, several at once (ADR 0170).
    [[nodiscard]] virtual core::Result<Decoded> decode(std::span<const std::byte> file,
                                                       const rhi::Device& device) = 0;

    // An optional capability: the same as Rgba8, for reading its colors in place of drawing them,
    // such as for baking light (ADR 0187). By default it fails.
    [[nodiscard]] virtual core::Result<Decoded> decode_plain(std::span<const std::byte> file) {
        (void)file;
        return core::Error{core::ErrorCode::NotFound,
                           "The texture_decoder module doesn't make plain colors"};
    }

    // An optional capability, for texture streaming (ADR 0195): what a file holds, without decoding
    // it. By default it fails, and textures then load whole. Any thread may call it.
    [[nodiscard]] virtual core::Result<Levels> levels(std::span<const std::byte> file,
                                                      const rhi::Device& device) {
        (void)file;
        (void)device;
        return core::Error{core::ErrorCode::NotFound,
                           "The texture_decoder module doesn't tell a file's levels"};
    }

    // The other half of it: as decode, but a texture that starts at `level`, so that one is its
    // largest. `file` may be only the first Levels::file_bytes[level] bytes.
    [[nodiscard]] virtual core::Result<Decoded>
    decode_from(std::span<const std::byte> file, const rhi::Device& device, std::uint32_t level) {
        (void)file;
        (void)device;
        (void)level;
        return core::Error{core::ErrorCode::NotFound,
                           "The texture_decoder module doesn't decode part of a texture"};
    }

    // What colors whose size is whole 4x4 blocks become on `device`, for the log.
    [[nodiscard]] virtual rhi::TextureFormat color_format(const rhi::Device& device) const = 0;
};

} // namespace dream::texture_decoder
