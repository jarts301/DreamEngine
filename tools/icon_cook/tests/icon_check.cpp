// Makes the icon tests' images, plain squares of one color, and checks what dream_icon_cook and a
// build made from them:
//
//     dream_icon_check make <width> <height> <rrggbb> <file.png>
//     dream_icon_check ico <file.ico> <rrggbb>
//     dream_icon_check exe <file.exe> <rrggbb>        # Windows only.
//     dream_icon_check android <folder> <rrggbb>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>
#include <stb_image_write.h>

#ifdef _WIN32
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#endif

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;
using Color = std::array<unsigned char, 3>;

constexpr std::array k_windows_sizes = {16, 20, 24, 32, 40, 48, 64, 96, 128, 256};

int fail(const std::string& message) {
    std::fprintf(stderr, "dream_icon_check: %s\n", message.c_str());
    return 1;
}

bool read_number(std::string_view text, int& value, int base) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    return error == std::errc{} && end == text.data() + text.size();
}

bool read_color(std::string_view text, Color& color) {
    int value = 0;
    if (text.size() != 6 || !read_number(text, value, 16)) {
        return false;
    }
    color = {static_cast<unsigned char>(value >> 16), static_cast<unsigned char>(value >> 8),
             static_cast<unsigned char>(value)};
    return true;
}

Bytes read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::uint32_t number_at(std::span<const unsigned char> bytes, std::size_t offset, int count) {
    std::uint32_t value = 0;
    for (int index = 0; index < count; ++index) {
        value |= static_cast<std::uint32_t>(bytes[offset + static_cast<std::size_t>(index)])
                 << (8 * index);
    }
    return value;
}

// Whether every pixel is opaque and within a step of `color`, which resizing may round.
bool all_are(std::span<const unsigned char> pixels, const Color& color, bool blue_first) {
    for (std::size_t offset = 0; offset < pixels.size(); offset += 4) {
        for (std::size_t channel = 0; channel < 3; ++channel) {
            const int value = pixels[offset + (blue_first ? 2 - channel : channel)];
            const int wanted = color[channel];
            if (value < wanted - 1 || value > wanted + 1) {
                return false;
            }
        }
        if (pixels[offset + 3] != 255) {
            return false;
        }
    }
    return true;
}

bool png_is(std::span<const unsigned char> png, int size, const Color& color) {
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &width,
                                                  &height, &channels, 4);
    const bool good =
        pixels != nullptr && width == size && height == size &&
        all_are({pixels, std::size_t{4} * static_cast<std::size_t>(size * size)}, color, false);
    stbi_image_free(pixels);
    return good;
}

// One image of an icon: a PNG at 256 pixels, and a bitmap with its mask at the others.
bool icon_image_is(std::span<const unsigned char> image, int size, const Color& color) {
    if (size == 256) {
        return png_is(image, size, color);
    }
    const std::size_t pixels = std::size_t{4} * static_cast<std::size_t>(size * size);
    const std::size_t mask = static_cast<std::size_t>((size + 31) / 32 * 4 * size);
    return image.size() == 40 + pixels + mask && number_at(image, 0, 4) == 40 &&
           number_at(image, 4, 4) == static_cast<std::uint32_t>(size) &&
           number_at(image, 8, 4) == static_cast<std::uint32_t>(size) * 2 &&
           number_at(image, 14, 2) == 32 && all_are(image.subspan(40, pixels), color, true);
}

int check_ico(const std::string& path, const Color& color) {
    const Bytes ico = read_file(path);
    if (ico.size() < 6 + 16 * k_windows_sizes.size() || number_at(ico, 0, 4) != 0x10000 ||
        number_at(ico, 4, 2) != k_windows_sizes.size()) {
        return fail(path + " isn't an icon with each size");
    }
    for (std::size_t index = 0; index < k_windows_sizes.size(); ++index) {
        const std::size_t entry = 6 + 16 * index;
        const int size = k_windows_sizes[index];
        const std::size_t length = number_at(ico, entry + 8, 4);
        const std::size_t offset = number_at(ico, entry + 12, 4);
        if (ico[entry] != static_cast<unsigned char>(size) || offset + length > ico.size() ||
            !icon_image_is(std::span(ico).subspan(offset, length), size, color)) {
            return fail(path + " is wrong at " + std::to_string(size) + " pixels");
        }
    }
    return 0;
}

#ifdef _WIN32
std::span<const unsigned char> resource(HMODULE program, WORD id, LPSTR type) {
    const HRSRC found = FindResourceA(program, MAKEINTRESOURCEA(id), type);
    const HGLOBAL loaded = found != nullptr ? LoadResource(program, found) : nullptr;
    if (loaded == nullptr) {
        return {};
    }
    return {static_cast<const unsigned char*>(LockResource(loaded)),
            SizeofResource(program, found)};
}

// The icon in a program's resources, read without running it, and as Explorer reads it.
int check_exe(const std::string& path, const Color& color) {
    if (ExtractIconExA(path.c_str(), -1, nullptr, nullptr, 0) != 1) {
        return fail(path + " doesn't have one icon");
    }
    const HMODULE program = LoadLibraryExA(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (program == nullptr) {
        return fail("can't open " + path);
    }
    int result = 0;
    const std::span<const unsigned char> group = resource(program, 1, RT_GROUP_ICON);
    if (group.size() != 6 + 14 * k_windows_sizes.size()) {
        result = fail(path + "'s icon doesn't have each size");
    }
    for (std::size_t index = 0; result == 0 && index < k_windows_sizes.size(); ++index) {
        const int size = k_windows_sizes[index];
        const auto id = static_cast<WORD>(number_at(group, 6 + 14 * index + 12, 2));
        if (!icon_image_is(resource(program, id, RT_ICON), size, color)) {
            result = fail(path + "'s icon is wrong at " + std::to_string(size) + " pixels");
        }
    }
    FreeLibrary(program);
    return result;
}
#endif

int check_android(const std::string& folder, const Color& color) {
    constexpr std::array k_layers = {std::pair{"mdpi", 108}, std::pair{"hdpi", 162},
                                     std::pair{"xhdpi", 216}, std::pair{"xxhdpi", 324},
                                     std::pair{"xxxhdpi", 432}};
    for (const auto& [density, size] : k_layers) {
        const std::string path = folder + "/mipmap-" + density + "/dream_icon_image.png";
        if (!png_is(read_file(path), size, color)) {
            return fail(path + " is wrong");
        }
    }
    const Bytes icon = read_file(folder + "/mipmap-anydpi-v26/dream_icon.xml");
    if (std::string(icon.begin(), icon.end()).find("@mipmap/dream_icon_image") ==
        std::string::npos) {
        return fail(folder + " has no adaptive icon that names its image");
    }
    return 0;
}

int make(int width, int height, const Color& color, const std::string& path) {
    Bytes pixels;
    for (int index = 0; index < width * height; ++index) {
        pixels.insert(pixels.end(), color.begin(), color.end());
    }
    if (stbi_write_png(path.c_str(), width, height, 3, pixels.data(), width * 3) == 0) {
        return fail("can't write " + path);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    Color color{};
    if (arguments.size() == 5 && arguments[0] == "make") {
        int width = 0;
        int height = 0;
        if (read_number(arguments[1], width, 10) && read_number(arguments[2], height, 10) &&
            read_color(arguments[3], color)) {
            return make(width, height, color, arguments[4]);
        }
    } else if (arguments.size() == 3 && read_color(arguments[2], color)) {
        if (arguments[0] == "ico") {
            return check_ico(arguments[1], color);
        }
        if (arguments[0] == "android") {
            return check_android(arguments[1], color);
        }
#ifdef _WIN32
        if (arguments[0] == "exe") {
            return check_exe(arguments[1], color);
        }
#endif
    }
    return fail("wrong arguments; see icon_check.cpp");
}
