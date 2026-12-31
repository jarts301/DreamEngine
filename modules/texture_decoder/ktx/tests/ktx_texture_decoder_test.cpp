#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/texture_decoder/texture_decoder.h"
#include "fake_device.h"

#include <doctest/doctest.h>
#include <ktx.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_texture_decoder_ktx(core::ModuleRegistry& registry);
}

using namespace dream;
using texture_decoder::Decoded;
using dream::runtime::tests::FakeDevice;
using dream::runtime::tests::FakeDeviceState;

namespace {

constexpr ktx_uint32_t k_vk_format_r8g8b8a8_srgb = 43;

// An image whose left half is orange and right half sky blue, all opaque.
std::vector<ktx_uint8_t> two_colors(std::uint32_t width, std::uint32_t height) {
    std::vector<ktx_uint8_t> pixels(std::size_t{width} * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            ktx_uint8_t* const pixel = &pixels[(std::size_t{y} * width + x) * 4];
            const bool left = x < width / 2;
            pixel[0] = left ? 240 : 60;
            pixel[1] = left ? 140 : 170;
            pixel[2] = left ? 20 : 230;
            pixel[3] = 255;
        }
    }
    return pixels;
}

// Makes a KTX2 file the way the build's cooking does, with libktx's own encoder: sRGB, one level,
// or every level when `mipmaps`, each a box filter of the one before, and UASTC when `uastc` or
// ETC1S when `etc1s`.
std::vector<std::byte> make_ktx2(std::uint32_t width, std::uint32_t height, bool uastc,
                                 bool mipmaps, bool etc1s = false) {
    ktxTextureCreateInfo info{};
    info.vkFormat = k_vk_format_r8g8b8a8_srgb;
    info.baseWidth = width;
    info.baseHeight = height;
    info.baseDepth = 1;
    info.numDimensions = 2;
    info.numLevels = 1;
    info.numLayers = 1;
    info.numFaces = 1;
    info.generateMipmaps = KTX_FALSE;
    if (mipmaps) {
        for (std::uint32_t size = std::max(width, height); size > 1; size /= 2) {
            ++info.numLevels;
        }
    }

    ktxTexture2* texture = nullptr;
    REQUIRE(ktxTexture2_Create(&info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &texture) == KTX_SUCCESS);
    std::vector<ktx_uint8_t> level = two_colors(width, height);
    for (std::uint32_t index = 0; index < info.numLevels; ++index) {
        const std::uint32_t level_width = rhi::mip_size(width, index);
        const std::uint32_t level_height = rhi::mip_size(height, index);
        if (index > 0) {
            level = two_colors(level_width, level_height);
        }
        REQUIRE(ktxTexture_SetImageFromMemory(ktxTexture(texture), index, 0, 0, level.data(),
                                              level.size()) == KTX_SUCCESS);
    }
    if (uastc || etc1s) {
        ktxBasisParams params{};
        params.structSize = sizeof(params);
        params.uastc = uastc ? KTX_TRUE : KTX_FALSE;
        params.threadCount = 1;
        params.compressionLevel = 1;
        params.qualityLevel = 128;
        REQUIRE(ktxTexture2_CompressBasisEx(texture, &params) == KTX_SUCCESS);
    }

    ktx_uint8_t* bytes = nullptr;
    ktx_size_t size = 0;
    REQUIRE(ktxTexture_WriteToMemory(ktxTexture(texture), &bytes, &size) == KTX_SUCCESS);
    const auto* const start = reinterpret_cast<const std::byte*>(bytes);
    std::vector<std::byte> file(start, start + size);
    std::free(bytes);
    ktxTexture_Destroy(ktxTexture(texture));
    return file;
}

} // namespace

// The module, as a game creates it.
std::unique_ptr<texture_decoder::TextureDecoder> make_decoder() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_texture_decoder_ktx(registry).has_value());
    const std::vector<std::string> names{"ktx"};
    auto created = registry.create<texture_decoder::TextureDecoder>(
        names, core::Config::parse("").value());
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

core::Result<Decoded> load_ktx2(std::span<const std::byte> file, const rhi::Device& device) {
    return make_decoder()->decode(file, device);
}

TEST_CASE("The KTX decoder reads plain RGBA8, and lets the device make mipmaps for one level") {
    FakeDeviceState state;
    const FakeDevice device(state);
    const core::Result<Decoded> texture = load_ktx2(make_ktx2(6, 2, false, false), device);
    REQUIRE_MESSAGE(texture.has_value(), texture.error().message);
    CHECK(texture.value().desc.format == rhi::TextureFormat::Rgba8Srgb);
    CHECK(texture.value().desc.width == 6);
    CHECK(texture.value().desc.mip_levels == 1);
    CHECK(texture.value().desc.generate_mipmaps);
    REQUIRE(texture.value().pixels.size() == 6 * 2 * 4);
    CHECK(std::to_integer<int>(texture.value().pixels[0]) == 240);
    CHECK(std::to_integer<int>(texture.value().pixels[5 * 4 + 2]) == 230);
}

TEST_CASE("The KTX decoder reads a texture from one of its levels on (ADR 0195)") {
    bool uastc = false;
    bool etc1s = false;
    SUBCASE("plain") {}
    SUBCASE("UASTC") {
        uastc = true;
    }
    SUBCASE("ETC1S, whose levels share tables") {
        etc1s = true;
    }
    const std::vector<std::byte> file = make_ktx2(64, 32, uastc, true, etc1s);
    FakeDeviceState state;
    state.compressed_formats = {rhi::TextureFormat::Bc7Srgb};
    const FakeDevice device(state);
    const auto decoder = make_decoder();
    const Decoded whole = decoder->decode(file, device).value();
    const core::Result<texture_decoder::Levels> levels = decoder->levels(file, device);
    REQUIRE_MESSAGE(levels.has_value(), levels.error().message);
    CHECK(levels.value().desc.width == 64);
    CHECK(levels.value().desc.height == 32);
    CHECK(levels.value().desc.mip_levels == 7);
    CHECK(levels.value().desc.format == whole.desc.format);
    REQUIRE(levels.value().file_bytes.size() == 7);
    CHECK(levels.value().file_bytes[0] <= file.size());

    std::size_t before = 0;
    for (std::uint32_t level = 0; level < 4; ++level) {
        CAPTURE(level);
        const auto bytes = static_cast<std::size_t>(levels.value().file_bytes[level]);
        CHECK(levels.value().file_bytes[level + 1] < bytes);
        // Only the start of the file is there.
        const std::vector<std::byte> start(file.begin(),
                                           file.begin() + static_cast<std::ptrdiff_t>(bytes));
        const core::Result<Decoded> part = decoder->decode_from(start, device, level);
        REQUIRE_MESSAGE(part.has_value(), part.error().message);
        CHECK(part.value().desc.width == 64u >> level);
        CHECK(part.value().desc.height == 32u >> level);
        CHECK(part.value().desc.mip_levels == 7 - level);
        CHECK_FALSE(part.value().desc.generate_mipmaps);
        // The height is whole blocks at all of these levels, so the format is the same too.
        CHECK(part.value().desc.format == whole.desc.format);
        CHECK(std::ranges::equal(part.value().pixels, std::span(whole.pixels).subspan(before)));
        before += rhi::texture_level_bytes(whole.desc.format, 64u >> level, 32u >> level);

        const std::span<const std::byte> cut = std::span(start).first(bytes - 1);
        CHECK_FALSE(decoder->decode_from(cut, device, level).has_value());
    }
    CHECK_FALSE(decoder->decode_from(file, device, 7).has_value());
    CHECK_FALSE(decoder->decode_from(std::span(file).first(90), device, 1).has_value());
    CHECK_FALSE(decoder->levels(std::span(file).first(file.size() / 2), device).has_value());
    CHECK_FALSE(decoder->levels({}, device).has_value());
}

TEST_CASE("The KTX decoder transcodes UASTC to the best format the device takes") {
    const std::vector<std::byte> file = make_ktx2(8, 8, true, true);
    FakeDeviceState state;

    SUBCASE("ASTC first, as on Apple GPUs, which read both") {
        state.compressed_formats = {rhi::TextureFormat::Bc7Srgb, rhi::TextureFormat::Astc4x4Srgb};
        const core::Result<Decoded> texture = load_ktx2(file, FakeDevice(state));
        REQUIRE_MESSAGE(texture.has_value(), texture.error().message);
        CHECK(texture.value().desc.format == rhi::TextureFormat::Astc4x4Srgb);
        CHECK(texture.value().desc.mip_levels == 4);
        CHECK_FALSE(texture.value().desc.generate_mipmaps);
        // 4 blocks, then 1, 1 and 1.
        CHECK(texture.value().pixels.size() == 7 * 16);
    }
    SUBCASE("then BC7") {
        state.compressed_formats = {rhi::TextureFormat::Bc7Srgb};
        const core::Result<Decoded> texture = load_ktx2(file, FakeDevice(state));
        REQUIRE_MESSAGE(texture.has_value(), texture.error().message);
        CHECK(texture.value().desc.format == rhi::TextureFormat::Bc7Srgb);
        CHECK(texture.value().pixels.size() == 7 * 16);
    }
    SUBCASE("then RGBA8, close to the original colors") {
        const core::Result<Decoded> texture = load_ktx2(file, FakeDevice(state));
        REQUIRE_MESSAGE(texture.has_value(), texture.error().message);
        CHECK(texture.value().desc.format == rhi::TextureFormat::Rgba8Srgb);
        CHECK(texture.value().desc.mip_levels == 4);
        // 8x8, 4x4, 2x2 and 1x1.
        REQUIRE(texture.value().pixels.size() == (64 + 16 + 4 + 1) * 4);
        const auto near = [&](std::size_t byte, int expected) {
            return std::abs(std::to_integer<int>(texture.value().pixels[byte]) - expected) <= 8;
        };
        CHECK(near(0, 240));
        CHECK(near(1, 140));
        CHECK(near(2, 20));
        CHECK(near(7 * 4 + 0, 60));
        CHECK(near(7 * 4 + 2, 230));
    }
}

TEST_CASE("The KTX decoder makes plain colors for reading, whatever a device takes") {
    const std::vector<std::byte> file = make_ktx2(8, 8, true, true);
    const core::Result<Decoded> texture = make_decoder()->decode_plain(file);
    REQUIRE_MESSAGE(texture.has_value(), texture.error().message);
    CHECK(texture.value().desc.format == rhi::TextureFormat::Rgba8Srgb);
    CHECK(texture.value().pixels.size() == (64 + 16 + 4 + 1) * 4);
    CHECK_FALSE(make_decoder()->decode_plain(std::span(file).first(20)).has_value());
}

TEST_CASE("The KTX decoder keeps sizes that aren't whole blocks uncompressed") {
    FakeDeviceState state;
    state.compressed_formats = {rhi::TextureFormat::Bc7Srgb};
    const core::Result<Decoded> texture =
        load_ktx2(make_ktx2(6, 6, true, false), FakeDevice(state));
    REQUIRE_MESSAGE(texture.has_value(), texture.error().message);
    CHECK(texture.value().desc.format == rhi::TextureFormat::Rgba8Srgb);
    CHECK(texture.value().pixels.size() == 6 * 6 * 4);
}

TEST_CASE("The KTX decoder names the format colors become") {
    FakeDeviceState state;
    CHECK(make_decoder()->color_format(FakeDevice(state)) == rhi::TextureFormat::Rgba8Srgb);
    state.compressed_formats = {rhi::TextureFormat::Astc4x4Srgb};
    CHECK(make_decoder()->color_format(FakeDevice(state)) == rhi::TextureFormat::Astc4x4Srgb);
}

TEST_CASE("The KTX decoder rejects files that aren't KTX2 textures") {
    FakeDeviceState state;
    const FakeDevice device(state);
    CHECK_FALSE(load_ktx2({}, device).has_value());
    std::vector<std::byte> broken = make_ktx2(4, 4, true, false);
    broken.resize(40);
    CHECK_FALSE(load_ktx2(broken, device).has_value());
}

// Sizes in a file's header (width, height, levels) and its first levels' index entries, by where
// they are. A file that lies about them must be refused, not read past its end (ADR 0139).
TEST_CASE("The KTX decoder refuses files whose sizes are not what they hold") {
    FakeDeviceState state;
    const FakeDevice device(state);
    constexpr std::size_t k_width = 20;
    constexpr std::size_t k_height = 24;
    constexpr std::size_t k_levels = 40;
    constexpr std::size_t k_format = 48;
    constexpr std::size_t k_notes = 56;
    constexpr std::size_t k_level_0 = 80;
    constexpr std::size_t k_level_1 = 104;
    const auto put = [](std::vector<std::byte>& file, std::size_t offset, auto value) {
        REQUIRE(offset + sizeof(value) <= file.size());
        std::memcpy(file.data() + offset, &value, sizeof(value));
    };

    for (const bool uastc : {false, true}) {
        CAPTURE(uastc);
        const std::vector<std::byte> good = make_ktx2(8, 8, uastc, true);
        REQUIRE(load_ktx2(good, device).has_value());

        // Larger than its pixels.
        for (const std::uint32_t size : {16U, 256U, 16384U, 65536U, 0xffffffffU}) {
            CAPTURE(size);
            std::vector<std::byte> larger = good;
            put(larger, k_width, size);
            put(larger, k_height, size);
            CHECK_FALSE(load_ktx2(larger, device).has_value());
        }
        std::vector<std::byte> levels = good;
        put(levels, k_levels, std::uint32_t{0xffffffff});
        CHECK_FALSE(load_ktx2(levels, device).has_value());

        // The format's description outside the file, or shorter than its own block says.
        for (const std::uint32_t value : {0U, 16U, 43U, 0x8000002cU, 0xffffffffU}) {
            CAPTURE(value);
            std::vector<std::byte> description = good;
            put(description, k_format + 4, value);
            CHECK_FALSE(load_ktx2(description, device).has_value());
        }
        // A second block, which is empty: the description reaches over the notes after it.
        std::uint32_t format = 0;
        std::uint32_t format_length = 0;
        std::memcpy(&format, good.data() + k_format, sizeof(format));
        std::memcpy(&format_length, good.data() + k_format + 4, sizeof(format_length));
        std::vector<std::byte> empty_block = good;
        put(empty_block, k_format + 4, format_length + 16);
        put(empty_block, format, format_length + 16);
        put(empty_block, format + format_length, std::uint64_t{0});
        CHECK_FALSE(load_ktx2(empty_block, device).has_value());

        // Blocks of another size than the format's.
        std::vector<std::byte> blocks = good;
        put(blocks, format + 16, std::uint32_t{0xfa00});
        CHECK_FALSE(load_ktx2(blocks, device).has_value());

        std::vector<std::byte> notes = good;
        put(notes, k_notes + 4, std::uint32_t{0x80000000});
        CHECK_FALSE(load_ktx2(notes, device).has_value());

        // A level outside the file, or reaching past its end, around the largest number too.
        for (const std::size_t entry : {k_level_0, k_level_1}) {
            for (const std::uint64_t value :
                 {std::uint64_t{0}, std::uint64_t{good.size()}, std::uint64_t{1} << 32,
                  ~std::uint64_t{0} - 15}) {
                CAPTURE(entry);
                CAPTURE(value);
                std::vector<std::byte> moved = good;
                put(moved, entry, value);
                CHECK_FALSE(load_ktx2(moved, device).has_value());
                if (value == 0 && entry != k_level_0) {
                    continue; // The level's size comes from the texture's, and it is all there.
                }
                std::vector<std::byte> stretched = good;
                put(stretched, entry + 8, value);
                put(stretched, entry + 16, value);
                CHECK_FALSE(load_ktx2(stretched, device).has_value());
            }
        }
        // Cut short anywhere.
        for (std::size_t size = 0; size < good.size(); ++size) {
            CAPTURE(size);
            const std::vector<std::byte> cut(good.begin(),
                                             good.begin() + static_cast<std::ptrdiff_t>(size));
            CHECK_FALSE(load_ktx2(cut, device).has_value());
        }
    }
}

// Found by fuzz/ktx2_fuzzer.cpp (ADR 0142).
TEST_CASE("The KTX decoder refuses ETC1S textures whose tables are broken") {
    FakeDeviceState state;
    const FakeDevice device(state);
    std::vector<std::byte> file = make_ktx2(8, 8, false, true, true);
    REQUIRE(load_ktx2(file, device).has_value());

    // The tables come last in the data all levels share, whose own header says how long they are.
    const auto number_at = [&]<typename T>(std::size_t offset, T value) {
        REQUIRE(offset + sizeof(T) <= file.size());
        std::memcpy(&value, file.data() + offset, sizeof(T));
        return value;
    };
    const auto shared = static_cast<std::size_t>(number_at(64, std::uint64_t{}));
    const auto shared_size = static_cast<std::size_t>(number_at(72, std::uint64_t{}));
    const std::size_t tables_size = number_at(shared + 12, std::uint32_t{});
    REQUIRE(tables_size > 0);
    REQUIRE(tables_size < shared_size);
    REQUIRE(shared + shared_size <= file.size());
    std::fill_n(file.begin() + static_cast<std::ptrdiff_t>(shared + shared_size - tables_size),
                tables_size, std::byte{0});
    CHECK_FALSE(load_ktx2(file, device).has_value());
}

// Found by fuzz/ktx2_fuzzer.cpp (ADR 0142).
TEST_CASE("The KTX decoder refuses small files that would take gigabytes") {
    FakeDeviceState state;
    const FakeDevice device(state);
    std::vector<std::byte> file = make_ktx2(8, 8, false, false, true);
    REQUIRE(load_ktx2(file, device).has_value());
    // The width, then the height. This device takes no compressed format, so it would be 1 GB.
    const std::array<std::uint32_t, 2> size{16384, 16384};
    std::memcpy(file.data() + 20, size.data(), sizeof(size));
    const core::Result<Decoded> read = load_ktx2(file, device);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().message.find("512 MB") != std::string::npos);
}

// Found by fuzz/ktx2_fuzzer.cpp (ADR 0142). Such a code is unusual, but valid.
TEST_CASE("The KTX decoder reads ETC1S textures whose codes have branches left out") {
    FakeDeviceState state;
    const FakeDevice device(state);
    std::vector<std::byte> file = make_ktx2(8, 8, false, false, true);
    REQUIRE(load_ktx2(file, device).has_value());

    // The endpoints come after the shared data's header, of 20 bytes, and the only image's, of 20.
    std::uint64_t shared = 0;
    std::uint32_t endpoints_size = 0;
    std::memcpy(&shared, file.data() + 64, sizeof(shared));
    std::memcpy(&endpoints_size, file.data() + shared + 4, sizeof(endpoints_size));
    const std::size_t endpoints = static_cast<std::size_t>(shared) + 40;
    REQUIRE(endpoints_size >= 44);
    REQUIRE(endpoints + endpoints_size <= file.size());
    std::fill_n(file.begin() + static_cast<std::ptrdiff_t>(endpoints), endpoints_size, std::byte{0});
    std::size_t bit = 0;
    const auto put = [&](std::uint32_t value, std::size_t bits) {
        for (std::size_t index = 0; index < bits; ++index, ++bit) {
            file[endpoints + bit / 8] |= static_cast<std::byte>((value >> index & 1U) << bit % 8);
        }
    };
    for (int table = 0; table < 4; ++table) {
        put(1, 14); // One symbol,
        put(21, 5); // whose code's length is one of 21, in an order of their own,
        for (int length = 0; length < 21; ++length) {
            put(length == 4 || length == 20 ? 1 : 0, 3); // of which 0 and 16 are used,
        }
        put(1, 1); // and it is 16.
    }
    put(0, 1);
    put(0x8000, 16); // The branch beside that symbol's, which reads as symbol 0.
    CHECK(load_ktx2(file, device).has_value());
}
