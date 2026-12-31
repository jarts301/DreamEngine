// Reads KTX2 textures with libktx (ADR 0024): plain RGBA8 as it is, and Basis Universal, UASTC or
// ETC1S, transcoded to the best format the device takes: ASTC 4x4, then BC7, then RGBA8.
// Compressed formats are used only for sizes that are whole 4x4 blocks. Whether colors are sRGB
// comes from the file.

#include "dream/core/module_registry.h"
#include "dream/texture_decoder/texture_decoder.h"

#include <ktx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace texture_decoder;

bool is_ktx2(std::span<const std::byte> file) {
    constexpr std::array<unsigned char, 12> k_identifier{0xAB, 'K', 'T', 'X', ' ', '2',
                                                          '0', 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    return file.size() >= k_identifier.size() &&
           std::memcmp(file.data(), k_identifier.data(), k_identifier.size()) == 0;
}

core::Error texture_error(std::string message) {
    return core::Error{core::ErrorCode::ParseError, std::move(message)};
}

// A KTX2 file's header is 80 bytes, then 24 for each level: where it is, its length in the file, and
// its length once decompressed.
constexpr std::size_t k_header_bytes = 80;
constexpr std::size_t k_level_bytes = 24;
constexpr std::size_t k_basis_lz_header_bytes = 20;
// The description of a format with one channel, the shortest there is.
constexpr std::uint32_t k_format_bytes = 44;
constexpr std::uint32_t k_basis_lz = 1;
// The widest and highest texture any graphics API here takes.
constexpr std::uint32_t k_most_pixels = 16384;
// The most memory a texture may take once decoded, all its levels together. A file of a few hundred
// bytes can claim any size. This is enough for the largest texture compressed, or 8192x8192 RGBA8.
constexpr std::uint64_t k_most_bytes = std::uint64_t{512} * 1024 * 1024;

// Vulkan's numbers for the two formats a texture may already be stored in.
constexpr ktx_uint32_t k_vk_format_r8g8b8a8_unorm = 37;
constexpr ktx_uint32_t k_vk_format_r8g8b8a8_srgb = 43;

template <typename Number> Number number_at(std::span<const std::byte> file, std::size_t offset) {
    Number value{};
    std::memcpy(&value, file.data() + offset, sizeof(value));
    return value;
}

constexpr std::string_view k_too_large = "it takes more than 512 MB of memory";

// What is wrong with the sizes a file claims, if anything. libktx believes them, and would read
// past its buffer, or make one too small, for a file made to lie (ADR 0139). With Whole::No, it
// leaves out the levels' places, as only some of them may be there.
enum class Whole : std::uint8_t { Yes, No };
std::optional<std::string_view> size_problem(std::span<const std::byte> file, Whole whole) {
    if (file.size() < k_header_bytes) {
        return "it is cut short";
    }
    const auto width = number_at<std::uint32_t>(file, 20);
    const auto height = number_at<std::uint32_t>(file, 24);
    if (width > k_most_pixels || height > k_most_pixels) {
        return "it is larger than 16384 pixels";
    }
    if (number_at<std::uint32_t>(file, 28) > 1 || number_at<std::uint32_t>(file, 32) > 1 ||
        number_at<std::uint32_t>(file, 36) > 1) {
        return "only flat 2D textures are supported, without layers or faces";
    }
    // 0 asks for the levels to be made, and the file has one.
    const std::uint32_t levels = std::max(number_at<std::uint32_t>(file, 40), 1U);
    if (levels > rhi::full_mip_chain(width, height) ||
        file.size() < k_header_bytes + levels * k_level_bytes) {
        return "it has too many levels";
    }
    if (number_at<std::uint32_t>(file, 44) == k_basis_lz &&
        number_at<std::uint64_t>(file, 72) < k_basis_lz_header_bytes) {
        return "it is cut short";
    }
    // The blocks before the levels: what the texels are, notes about the file, which aren't read, and
    // what BasisLZ levels share.
    const auto outside = [&](std::uint64_t offset, std::uint64_t length) {
        return offset > file.size() || length > file.size() - offset;
    };
    const auto format = number_at<std::uint32_t>(file, 48);
    const auto format_length = number_at<std::uint32_t>(file, 52);
    if (outside(format, format_length) ||
        outside(number_at<std::uint32_t>(file, 56), number_at<std::uint32_t>(file, 60)) ||
        outside(number_at<std::uint64_t>(file, 64), number_at<std::uint64_t>(file, 72))) {
        return "a block is outside the file";
    }
    // Its own length, then blocks that each say their size in the upper half of their second number.
    // libktx goes from one to the next by it, so without this an empty one would keep it there.
    if (format_length < k_format_bytes) {
        return "its format's description is cut short";
    }
    for (std::uint32_t at = 4; at < format_length;) {
        const std::uint32_t left = format_length - at;
        const std::uint32_t size =
            left < 8 ? 0 : number_at<std::uint32_t>(file, std::size_t{format} + at + 4) >> 16;
        if (size < 8 || size > left) {
            return "its format's description is broken";
        }
        at += size;
    }
    // RGBA8 has no blocks of texels, so its description says 1x1x1x1, each one less.
    const auto stored = number_at<std::uint32_t>(file, 12);
    if ((stored == k_vk_format_r8g8b8a8_unorm || stored == k_vk_format_r8g8b8a8_srgb) &&
        number_at<std::uint32_t>(file, std::size_t{format} + 16) != 0) {
        return "its format's description is of another format";
    }
    if (whole != Whole::Yes) {
        return std::nullopt;
    }
    // The smallest level comes first and the largest last, and libktx reads from the one to the
    // end of the other.
    const auto start =
        number_at<std::uint64_t>(file, k_header_bytes + (levels - 1) * k_level_bytes);
    const auto last = number_at<std::uint64_t>(file, k_header_bytes);
    const auto last_length = number_at<std::uint64_t>(file, k_header_bytes + 8);
    if (last > file.size() || last_length > file.size() - last) {
        return "a level is outside the file";
    }
    const std::uint64_t end = last + last_length;
    std::uint64_t total = 0;
    for (std::uint32_t level = 0; level < levels; ++level) {
        const std::size_t entry = k_header_bytes + level * k_level_bytes;
        const auto offset = number_at<std::uint64_t>(file, entry);
        const auto length = number_at<std::uint64_t>(file, entry + 8);
        if (offset < start || offset > end || length > end - offset) {
            return "a level is outside the file";
        }
        // No format read here takes more than RGBA8, in whole 4x4 blocks.
        const std::size_t most =
            std::size_t{(rhi::mip_size(width, level) + 3) / 4} *
            ((rhi::mip_size(height, level) + 3) / 4) * 64;
        const auto decompressed = number_at<std::uint64_t>(file, entry + 16);
        if (decompressed > most) {
            return "a level has an unexpected size";
        }
        total += decompressed;
    }
    if (total > k_most_bytes) {
        return k_too_large;
    }
    return std::nullopt;
}

struct KtxDeleter {
    void operator()(ktxTexture2* texture) const {
        ktxTexture_Destroy(ktxTexture(texture));
    }
};

using KtxPointer = std::unique_ptr<ktxTexture2, KtxDeleter>;

struct Target {
    rhi::TextureFormat format;
    ktx_transcode_fmt_e transcode;
};

// The best format the device takes for a texture of this size and color space. ASTC 4x4 comes
// first, for GPUs that read both, as Apple's do (ADR 0086): UASTC is made of ASTC 4x4 blocks, so it
// becomes ASTC unchanged, and BC7 nearly so. PCs' GPUs read only BC7, and phones' only ASTC.
Target choose_target(const rhi::Device* device, std::uint32_t width, std::uint32_t height,
                     bool srgb) {
    const bool whole_blocks = width % 4 == 0 && height % 4 == 0;
    const std::array<Target, 2> compressed{
        Target{srgb ? rhi::TextureFormat::Astc4x4Srgb : rhi::TextureFormat::Astc4x4Unorm,
               KTX_TTF_ASTC_4x4_RGBA},
        Target{srgb ? rhi::TextureFormat::Bc7Srgb : rhi::TextureFormat::Bc7Unorm,
               KTX_TTF_BC7_RGBA},
    };
    if (whole_blocks && device != nullptr) {
        for (const Target& target : compressed) {
            if (device->supports_texture_format(target.format)) {
                return target;
            }
        }
    }
    return Target{srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm,
                  KTX_TTF_RGBA32};
}

// libktx makes the transcoder's tables with the first texture, which only one thread may do.
KTX_error_code transcode(ktxTexture2& texture, ktx_transcode_fmt_e format) {
    static std::mutex first;
    static std::atomic<bool> ready = false;
    if (ready) {
        return ktxTexture2_TranscodeBasis(&texture, format, 0);
    }
    const std::lock_guard lock(first);
    const KTX_error_code result = ktxTexture2_TranscodeBasis(&texture, format, 0);
    ready = true;
    return result;
}

// Without a device, as Rgba8.
core::Result<Decoded> decode_ktx2(std::span<const std::byte> file, const rhi::Device* device) {
    if (!is_ktx2(file)) {
        return texture_error("The file is not a KTX2 texture");
    }
    if (const auto problem = size_problem(file, Whole::Yes)) {
        return texture_error(std::format("Could not read a KTX2 texture: {}", *problem));
    }

    ktxTexture2* raw = nullptr;
    const KTX_error_code created = ktxTexture2_CreateFromMemory(
        reinterpret_cast<const ktx_uint8_t*>(file.data()), file.size(),
        KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT | KTX_TEXTURE_CREATE_SKIP_KVDATA_BIT, &raw);
    if (created != KTX_SUCCESS) {
        return texture_error(std::format("Could not read a KTX2 texture: {}",
                                         ktxErrorString(created)));
    }
    const KtxPointer texture(raw);

    if (texture->numDimensions != 2 || texture->numFaces != 1 || texture->numLayers != 1 ||
        texture->baseDepth != 1) {
        return texture_error("Only flat 2D KTX2 textures are supported, without layers or faces");
    }
    const std::uint32_t width = texture->baseWidth;
    const std::uint32_t height = texture->baseHeight;
    const bool srgb = ktxTexture2_GetOETF_e(texture.get()) == KHR_DF_TRANSFER_SRGB;

    const auto describe = [&](rhi::TextureFormat format) {
        return rhi::TextureDesc{.width = width,
                                .height = height,
                                .format = format,
                                .mip_levels = texture->numLevels,
                                .generate_mipmaps = texture->numLevels == 1};
    };
    const auto too_large = [&](rhi::TextureFormat format) {
        return rhi::texture_bytes(describe(format)) > k_most_bytes;
    };

    rhi::TextureFormat format{};
    if (ktxTexture2_NeedsTranscoding(texture.get())) {
        const Target target = choose_target(device, width, height, srgb);
        if (too_large(target.format)) {
            return texture_error(std::format("Could not read a KTX2 texture: {}", k_too_large));
        }
        const KTX_error_code transcoded = transcode(*texture, target.transcode);
        if (transcoded != KTX_SUCCESS) {
            return texture_error(std::format("Could not transcode a KTX2 texture: {}",
                                             ktxErrorString(transcoded)));
        }
        format = target.format;
    } else if (texture->vkFormat == k_vk_format_r8g8b8a8_srgb) {
        format = rhi::TextureFormat::Rgba8Srgb;
    } else if (texture->vkFormat == k_vk_format_r8g8b8a8_unorm) {
        format = rhi::TextureFormat::Rgba8Unorm;
    } else {
        return texture_error("A KTX2 texture must be Basis Universal or RGBA8; cook it with "
                             "'ktx create --encode uastc'");
    }

    if (too_large(format)) {
        return texture_error(std::format("Could not read a KTX2 texture: {}", k_too_large));
    }

    // KTX2 stores the smallest level first, so the levels are copied out in the other order.
    Decoded data;
    data.desc = describe(format);
    data.pixels.resize(rhi::texture_bytes(data.desc));
    const ktx_uint8_t* const source = ktxTexture_GetData(ktxTexture(texture.get()));
    const std::size_t source_bytes = ktxTexture_GetDataSize(ktxTexture(texture.get()));
    std::size_t offset = 0;
    for (std::uint32_t level = 0; level < texture->numLevels; ++level) {
        ktx_size_t level_offset = 0;
        if (ktxTexture_GetImageOffset(ktxTexture(texture.get()), level, 0, 0, &level_offset) !=
            KTX_SUCCESS) {
            return texture_error("A KTX2 texture's levels are inconsistent");
        }
        const std::size_t expected = rhi::texture_level_bytes(
            format, rhi::mip_size(width, level), rhi::mip_size(height, level));
        if (ktxTexture_GetImageSize(ktxTexture(texture.get()), level) != expected) {
            return texture_error("A KTX2 texture's level has an unexpected size");
        }
        // The size above comes from the texture's width and height, not from what the file holds.
        if (source == nullptr || level_offset > source_bytes ||
            expected > source_bytes - level_offset) {
            return texture_error("A KTX2 texture's level is cut short");
        }
        std::memcpy(data.pixels.data() + offset, source + level_offset, expected);
        offset += expected;
    }
    if (const auto problem = rhi::texture_problem(data.desc, data.pixels.size())) {
        return texture_error(std::string(*problem));
    }
    return data;
}

// What a level's entry in the file says of it.
struct StoredLevel {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint64_t decompressed = 0;
};

StoredLevel stored_level(std::span<const std::byte> file, std::uint32_t level) {
    const std::size_t entry = k_header_bytes + std::size_t{level} * k_level_bytes;
    return {.offset = number_at<std::uint64_t>(file, entry),
            .length = number_at<std::uint64_t>(file, entry + 8),
            .decompressed = number_at<std::uint64_t>(file, entry + 16)};
}

core::Result<Levels> levels_of(std::span<const std::byte> file, const rhi::Device& device) {
    if (!is_ktx2(file)) {
        return texture_error("The file is not a KTX2 texture");
    }
    if (const auto problem = size_problem(file, Whole::Yes)) {
        return texture_error(std::format("Could not read a KTX2 texture: {}", *problem));
    }
    const auto width = number_at<std::uint32_t>(file, 20);
    const auto height = number_at<std::uint32_t>(file, 24);
    const std::uint32_t count = std::max(number_at<std::uint32_t>(file, 40), 1U);
    const auto stored = number_at<std::uint32_t>(file, 12);
    const auto description = number_at<std::uint32_t>(file, 48);
    const auto shared = number_at<std::uint64_t>(file, 64);
    const auto shared_length = number_at<std::uint64_t>(file, 72);
    rhi::TextureFormat format{};
    if (stored == k_vk_format_r8g8b8a8_srgb) {
        format = rhi::TextureFormat::Rgba8Srgb;
    } else if (stored == k_vk_format_r8g8b8a8_unorm) {
        format = rhi::TextureFormat::Rgba8Unorm;
    } else if (stored == 0) {
        // Basis Universal. Its description says in its fifteenth byte how brightness is stored.
        const bool srgb =
            std::to_integer<unsigned>(file[std::size_t{description} + 14]) == KHR_DF_TRANSFER_SRGB;
        format = choose_target(&device, width, height, srgb).format;
    } else {
        return texture_error("A KTX2 texture must be Basis Universal or RGBA8");
    }
    Levels levels{.desc = {.width = width,
                           .height = height,
                           .format = format,
                           .mip_levels = count,
                           .generate_mipmaps = count == 1},
                  .file_bytes = std::vector<std::uint64_t>(count)};
    std::uint64_t end = std::max(std::uint64_t{description} + number_at<std::uint32_t>(file, 52),
                                 shared + shared_length);
    end = std::max(end, std::uint64_t{k_header_bytes} + std::uint64_t{count} * k_level_bytes);
    for (std::uint32_t level = count; level-- > 0;) {
        const StoredLevel at = stored_level(file, level);
        end = std::max(end, at.offset + at.length);
        levels.file_bytes[level] = end;
    }
    return levels;
}

// The file of a texture that is this one's levels from `first` on, of which `file` may lack the
// larger ones.
core::Result<std::vector<std::byte>> without_larger(std::span<const std::byte> file,
                                                    std::uint32_t first) {
    if (!is_ktx2(file)) {
        return texture_error("The file is not a KTX2 texture");
    }
    if (const auto problem = size_problem(file, Whole::No)) {
        return texture_error(std::format("Could not read a KTX2 texture: {}", *problem));
    }
    const auto put = [](std::vector<std::byte>& to, std::size_t at, auto value) {
        std::memcpy(to.data() + at, &value, sizeof(value));
    };
    const auto append = [&file](std::vector<std::byte>& to, std::uint64_t offset,
                                std::uint64_t length) {
        const auto part =
            file.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
        to.insert(to.end(), part.begin(), part.end());
    };
    const auto align = [](std::vector<std::byte>& to, std::size_t to_whole) {
        to.resize((to.size() + to_whole - 1) / to_whole * to_whole);
    };
    const std::uint32_t count = std::max(number_at<std::uint32_t>(file, 40), 1U);
    if (first >= count) {
        return texture_error("A KTX2 texture has fewer levels than were asked for");
    }
    const std::uint32_t kept = count - first;
    std::vector<std::byte> made(file.begin(), file.begin() + k_header_bytes);
    made.resize(k_header_bytes + std::size_t{kept} * k_level_bytes);
    put(made, 20, rhi::mip_size(number_at<std::uint32_t>(file, 20), first));
    put(made, 24, rhi::mip_size(number_at<std::uint32_t>(file, 24), first));
    put(made, 40, kept);

    put(made, 48, static_cast<std::uint32_t>(made.size()));
    append(made, number_at<std::uint32_t>(file, 48), number_at<std::uint32_t>(file, 52));
    // The notes about the file are left out.
    put(made, 56, std::uint32_t{0});
    put(made, 60, std::uint32_t{0});

    const auto shared = number_at<std::uint64_t>(file, 64);
    const auto shared_length = number_at<std::uint64_t>(file, 72);
    if (shared_length > 0) {
        align(made, 8);
        const std::size_t start = made.size();
        if (number_at<std::uint32_t>(file, 44) == k_basis_lz) {
            // After its header, what BasisLZ levels share has 20 bytes about each, the largest
            // first.
            constexpr std::uint64_t k_image_bytes = 20;
            const std::uint64_t left_out = first * k_image_bytes;
            if (shared_length < k_basis_lz_header_bytes + count * k_image_bytes) {
                return texture_error("Could not read a KTX2 texture: it is cut short");
            }
            append(made, shared, k_basis_lz_header_bytes);
            append(made, shared + k_basis_lz_header_bytes + left_out,
                   shared_length - k_basis_lz_header_bytes - left_out);
        } else {
            append(made, shared, shared_length);
        }
        put(made, 64, static_cast<std::uint64_t>(start));
        put(made, 72, static_cast<std::uint64_t>(made.size() - start));
    }

    for (std::uint32_t level = count; level-- > first;) {
        const StoredLevel at = stored_level(file, level);
        if (at.offset > file.size() || at.length > file.size() - at.offset) {
            return texture_error("Could not read a KTX2 texture: a level is outside the file");
        }
        align(made, 16);
        const std::size_t entry = k_header_bytes + std::size_t{level - first} * k_level_bytes;
        put(made, entry, static_cast<std::uint64_t>(made.size()));
        put(made, entry + 8, at.length);
        put(made, entry + 16, at.decompressed);
        append(made, at.offset, at.length);
    }
    return made;
}

class KtxDecoder final : public TextureDecoder {
public:
    core::Result<Decoded> decode(std::span<const std::byte> file,
                                 const rhi::Device& device) override {
        return decode_ktx2(file, &device);
    }
    core::Result<Levels> levels(std::span<const std::byte> file,
                                const rhi::Device& device) override {
        return levels_of(file, device);
    }
    core::Result<Decoded> decode_from(std::span<const std::byte> file, const rhi::Device& device,
                                      std::uint32_t level) override {
        const core::Result<std::vector<std::byte>> smaller = without_larger(file, level);
        if (!smaller.has_value()) {
            return smaller.error();
        }
        core::Result<Decoded> decoded = decode_ktx2(smaller.value(), &device);
        if (decoded.has_value()) {
            // The file has no smaller levels than its last.
            decoded.value().desc.generate_mipmaps = false;
        }
        return decoded;
    }
    core::Result<Decoded> decode_plain(std::span<const std::byte> file) override {
        return decode_ktx2(file, nullptr);
    }
    rhi::TextureFormat color_format(const rhi::Device& device) const override {
        return choose_target(&device, 4, 4, true).format;
    }
};

core::Result<std::unique_ptr<TextureDecoder>> create(const core::Config& /*config*/) {
    return std::unique_ptr<TextureDecoder>{std::make_unique<KtxDecoder>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_texture_decoder_ktx(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<TextureDecoder>{.name = "ktx", .create = &create});
}

} // namespace dream::modules
