// Writes the KTX2 files that ktx2_fuzzer starts from, as a build cooks textures: a pattern of
// numbers, in each of the encodings the engine reads. Usage: dream_fuzz_ktx2_seeds <folder>
#include <ktx.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {

enum class Encoding { None, Uastc, Etc1s };

bool write_seed(const std::string& path, Encoding encoding, std::uint32_t size,
                std::uint32_t levels) {
    constexpr ktx_uint32_t k_r8g8b8a8_srgb = 43;
    ktxTextureCreateInfo info{};
    info.vkFormat = k_r8g8b8a8_srgb;
    info.baseWidth = size;
    info.baseHeight = size;
    info.baseDepth = 1;
    info.numDimensions = 2;
    info.numLevels = levels;
    info.numLayers = 1;
    info.numFaces = 1;
    ktxTexture2* texture = nullptr;
    if (ktxTexture2_Create(&info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &texture) != KTX_SUCCESS) {
        return false;
    }
    bool written = true;
    for (std::uint32_t level = 0; level < levels; ++level) {
        const std::uint32_t side = size >> level;
        std::vector<ktx_uint8_t> pixels(std::size_t{side} * side * 4);
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            pixels[i] = static_cast<ktx_uint8_t>(i * 7);
        }
        written =
            written && ktxTexture_SetImageFromMemory(ktxTexture(texture), level, 0, 0,
                                                     pixels.data(), pixels.size()) == KTX_SUCCESS;
    }
    if (encoding != Encoding::None) {
        ktxBasisParams params{};
        params.structSize = sizeof(params);
        params.uastc = encoding == Encoding::Uastc ? KTX_TRUE : KTX_FALSE;
        params.compressionLevel = 1;
        params.qualityLevel = 128;
        params.threadCount = 1;
        written = written && ktxTexture2_CompressBasisEx(texture, &params) == KTX_SUCCESS;
    }
    if (encoding == Encoding::Uastc) {
        written = written && ktxTexture2_DeflateZstd(texture, 3) == KTX_SUCCESS;
    }
    ktx_uint8_t* bytes = nullptr;
    ktx_size_t count = 0;
    written =
        written && ktxTexture_WriteToMemory(ktxTexture(texture), &bytes, &count) == KTX_SUCCESS;
    ktxTexture_Destroy(ktxTexture(texture));
    if (!written) {
        return false;
    }
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(count));
    // And the byte that says which formats the device takes.
    file.put('\0');
    file.close();
    std::free(bytes);
    return file.good();
}

} // namespace

int main(int count, char** arguments) {
    if (count != 2) {
        return 1;
    }
    const std::string folder = std::string(arguments[1]) + "/";
    const bool written = write_seed(folder + "rgba.ktx2", Encoding::None, 8, 4) &&
                         write_seed(folder + "uastc.ktx2", Encoding::Uastc, 8, 4) &&
                         write_seed(folder + "etc1s.ktx2", Encoding::Etc1s, 8, 4);
    if (!written) {
        std::fputs("Could not write the KTX2 seeds\n", stderr);
    }
    return written ? 0 : 1;
}
