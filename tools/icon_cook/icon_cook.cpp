// Makes a game's icon, one square PNG that a person drew, into what Windows and Android need, at
// build time (ADR 0138):
//
//     dream_icon_cook windows <icon.png> <icon.ico>
//     dream_icon_cook android <icon.png> <folder>
//
// `windows` writes an .ico with the image at each size Windows shows, which the game's resources
// carry. `android` writes a resource folder with an adaptive icon, @mipmap/dream_icon, whose image
// is made for each screen density. The same image always gives the same files.
//
// Only the C++ standard library and stb, so vcpkg can build it quickly for the build machine.

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>
#include <stb_image_resize2.h>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<unsigned char>;

// A square image in RGBA, row by row from the top.
struct Image {
    int size = 0;
    Bytes pixels;
};

constexpr int k_smallest = 1024;

// 16 to 48 for lists, title bars and the taskbar, in the steps that displays' scales ask for, and
// larger ones for Explorer's bigger views.
constexpr std::array k_windows_sizes = {16, 20, 24, 32, 40, 48, 64, 96, 128, 256};

struct Density {
    std::string_view name;
    int percent; // Pixels for each 100 of Android's density-independent ones.
};
constexpr std::array k_densities = {Density{"mdpi", 100}, Density{"hdpi", 150},
                                    Density{"xhdpi", 200}, Density{"xxhdpi", 300},
                                    Density{"xxxhdpi", 400}};
// An adaptive icon's layers are 108 across, of which a launcher's mask shows the middle 72.
constexpr int k_layer = 108;
constexpr int k_shown = 72;

int fail(const std::string& message) {
    std::fprintf(stderr, "dream_icon_cook: %s\n", message.c_str());
    return 1;
}

std::size_t pixel_offset(int size, int x, int y) {
    return std::size_t{4} * (static_cast<std::size_t>(y) * static_cast<std::size_t>(size) +
                             static_cast<std::size_t>(x));
}

// Averages colors as light, not as their sRGB values, and gives transparent pixels no weight.
bool resize(const Image& from, int size, Image& to) {
    to.size = size;
    to.pixels.resize(pixel_offset(size, 0, size));
    return stbir_resize_uint8_srgb(from.pixels.data(), from.size, from.size, 0, to.pixels.data(),
                                   size, size, 0, STBIR_RGBA) != nullptr;
}

void append_bytes(void* context, void* data, int size) {
    Bytes& bytes = *static_cast<Bytes*>(context);
    const auto* first = static_cast<const unsigned char*>(data);
    bytes.insert(bytes.end(), first, first + size);
}

bool encode_png(const Image& image, Bytes& png) {
    return stbi_write_png_to_func(append_bytes, &png, image.size, image.size, 4,
                                  image.pixels.data(), image.size * 4) != 0;
}

bool write_file(const fs::path& path, const void* data, std::size_t size) {
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    return !out.fail();
}

// Little-endian, as Windows' formats are.
void put(Bytes& bytes, std::uint32_t value, int count) {
    for (int index = 0; index < count; ++index) {
        bytes.push_back(static_cast<unsigned char>(value >> (8 * index)));
    }
}

// An icon's image as a bitmap: a header, the pixels in BGRA from the bottom row up, and a mask with
// a bit for each fully transparent pixel, for what doesn't read the alpha.
Bytes encode_bitmap(const Image& image) {
    Bytes bytes;
    put(bytes, 40, 4); // The header's own size.
    put(bytes, static_cast<std::uint32_t>(image.size), 4);
    put(bytes, static_cast<std::uint32_t>(image.size) * 2, 4); // The pixels' rows and the mask's.
    put(bytes, 1, 2);
    put(bytes, 32, 2);
    for (int field = 0; field < 6; ++field) {
        put(bytes, 0, 4); // Uncompressed, and no other choices.
    }
    for (int y = image.size - 1; y >= 0; --y) {
        for (int x = 0; x < image.size; ++x) {
            const unsigned char* pixel = &image.pixels[pixel_offset(image.size, x, y)];
            bytes.insert(bytes.end(), {pixel[2], pixel[1], pixel[0], pixel[3]});
        }
    }
    const int mask_row = (image.size + 31) / 32 * 4;
    for (int y = image.size - 1; y >= 0; --y) {
        const std::size_t row = bytes.size();
        bytes.resize(row + static_cast<std::size_t>(mask_row));
        for (int x = 0; x < image.size; ++x) {
            if (image.pixels[pixel_offset(image.size, x, y) + 3] == 0) {
                bytes[row + static_cast<std::size_t>(x / 8)] |=
                    static_cast<unsigned char>(0x80 >> (x % 8));
            }
        }
    }
    return bytes;
}

int cook_windows(const Image& source, const fs::path& output) {
    // 256 pixels as a PNG, as Windows expects of that size, and the rest as bitmaps.
    std::vector<Bytes> images;
    for (const int size : k_windows_sizes) {
        Image image;
        Bytes png;
        if (!resize(source, size, image) || (size == 256 && !encode_png(image, png))) {
            return fail("can't make the icon at " + std::to_string(size) + " pixels");
        }
        images.push_back(size == 256 ? std::move(png) : encode_bitmap(image));
    }

    Bytes ico;
    put(ico, 0, 2);
    put(ico, 1, 2); // An icon, not a cursor.
    put(ico, static_cast<std::uint32_t>(images.size()), 2);
    std::size_t offset = 6 + 16 * images.size();
    for (std::size_t index = 0; index < images.size(); ++index) {
        const auto size = static_cast<std::uint32_t>(k_windows_sizes[index]);
        put(ico, size, 1); // 256 is written as 0.
        put(ico, size, 1);
        put(ico, 0, 2);
        put(ico, 1, 2);
        put(ico, 32, 2);
        put(ico, static_cast<std::uint32_t>(images[index].size()), 4);
        put(ico, static_cast<std::uint32_t>(offset), 4);
        offset += images[index].size();
    }
    for (const Bytes& image : images) {
        ico.insert(ico.end(), image.begin(), image.end());
    }
    if (!write_file(output, ico.data(), ico.size())) {
        return fail("can't write " + output.string());
    }
    return 0;
}

int cook_android(const Image& source, const fs::path& folder) {
    std::error_code error;
    for (const Density& density : k_densities) {
        // The whole image fills what the mask shows, as other platforms show it, and its edge
        // pixels repeat outside, which only shows while a launcher moves the layers.
        Image shown;
        if (!resize(source, k_shown * density.percent / 100, shown)) {
            return fail("can't make the icon for " + std::string(density.name));
        }
        Image layer;
        layer.size = k_layer * density.percent / 100;
        layer.pixels.resize(pixel_offset(layer.size, 0, layer.size));
        const int margin = (layer.size - shown.size) / 2;
        for (int y = 0; y < layer.size; ++y) {
            const int from_y = std::clamp(y - margin, 0, shown.size - 1);
            for (int x = 0; x < layer.size; ++x) {
                const int from_x = std::clamp(x - margin, 0, shown.size - 1);
                const unsigned char* from =
                    &shown.pixels[pixel_offset(shown.size, from_x, from_y)];
                std::copy(from, from + 4, &layer.pixels[pixel_offset(layer.size, x, y)]);
            }
        }
        const fs::path density_folder = folder / ("mipmap-" + std::string(density.name));
        const fs::path path = density_folder / "dream_icon_image.png";
        fs::create_directories(density_folder, error);
        Bytes png;
        if (!encode_png(layer, png) || !write_file(path, png.data(), png.size())) {
            return fail("can't write " + path.string());
        }
    }

    // Every Android the engine runs on (10 and up) draws adaptive icons, so there is no older kind.
    constexpr std::string_view k_icon =
        R"(<?xml version="1.0" encoding="utf-8"?>
<!-- Made by dream_icon_cook from the game's ICON; the build makes it again when that changes. -->
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background android:drawable="@android:color/white" />
    <foreground android:drawable="@mipmap/dream_icon_image" />
</adaptive-icon>
)";
    const fs::path icon_folder = folder / "mipmap-anydpi-v26";
    const fs::path path = icon_folder / "dream_icon.xml";
    fs::create_directories(icon_folder, error);
    if (!write_file(path, k_icon.data(), k_icon.size())) {
        return fail("can't write " + path.string());
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string_view system = argc == 4 ? argv[1] : "";
    if (system != "windows" && system != "android") {
        return fail("usage: dream_icon_cook windows <icon.png> <icon.ico>, or "
                    "dream_icon_cook android <icon.png> <folder>");
    }
    const fs::path input = argv[2];

    // Read here rather than by stb, which takes no path outside the system's code page.
    std::ifstream file(input, std::ios::binary);
    const Bytes encoded{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load_from_memory(
        encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        return fail("can't read " + input.string() + " as a PNG: " + stbi_failure_reason());
    }
    Image source;
    source.size = width;
    if (width == height && width >= k_smallest) {
        source.pixels.assign(pixels, pixels + pixel_offset(width, 0, width));
    }
    stbi_image_free(pixels);
    if (source.pixels.empty()) {
        return fail(input.string() + " is " + std::to_string(width) + "x" +
                    std::to_string(height) + ": an icon is square, and at least 1024x1024");
    }
    return system == "windows" ? cook_windows(source, argv[3]) : cook_android(source, argv[3]);
}
