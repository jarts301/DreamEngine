#include "write_png.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

namespace dream::tools {

std::vector<std::byte> encode_png(std::uint32_t width, std::uint32_t height,
                                  std::span<const std::byte> pixels) {
    std::vector<std::byte> file;
    if (pixels.size() != std::size_t{width} * height * 4) {
        return file;
    }
    stbi_write_png_compression_level = 1;
    const auto append = [](void* context, void* data, int size) {
        const auto* const bytes = static_cast<const std::byte*>(data);
        auto& out = *static_cast<std::vector<std::byte>*>(context);
        out.insert(out.end(), bytes, bytes + size);
    };
    if (stbi_write_png_to_func(append, &file, static_cast<int>(width), static_cast<int>(height), 4,
                               pixels.data(), static_cast<int>(width * 4)) == 0) {
        file.clear();
    }
    return file;
}

} // namespace dream::tools
