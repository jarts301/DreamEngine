#include "display_modes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <tuple>

namespace dream::modules::sdl3 {
namespace {

float density(const SDL_DisplayMode& mode) {
    return mode.pixel_density > 0.0f ? mode.pixel_density : 1.0f;
}

} // namespace

platform::Resolution to_resolution(const SDL_DisplayMode& mode) {
    const auto pixels = [&](int units) {
        return static_cast<std::uint32_t>(std::lround(static_cast<float>(units) * density(mode)));
    };
    return platform::Resolution{
        .width = pixels(mode.w), .height = pixels(mode.h), .refresh_rate = mode.refresh_rate};
}

std::vector<SDL_DisplayMode> order_modes(std::vector<SDL_DisplayMode> modes,
                                         const SDL_DisplayMode* desktop) {
    // Stable, so SDL's order stays among the rest: more colors first, then faster refresh rates.
    std::ranges::stable_sort(modes, [](const SDL_DisplayMode& a, const SDL_DisplayMode& b) {
        const platform::Resolution first = to_resolution(a);
        const platform::Resolution second = to_resolution(b);
        return std::tuple(first.width, first.height, density(a)) >
               std::tuple(second.width, second.height, density(b));
    });
    if (desktop == nullptr || density(*desktop) <= 1.0f) {
        return modes;
    }
    const auto same_size = [&](const SDL_DisplayMode& mode) {
        return mode.w == desktop->w && mode.h == desktop->h &&
               std::abs(density(mode) - density(*desktop)) < 0.01f;
    };
    auto own = std::ranges::find_if(modes, [&](const SDL_DisplayMode& mode) {
        return same_size(mode) && std::abs(mode.refresh_rate - desktop->refresh_rate) < 0.5f;
    });
    if (own == modes.end()) {
        own = std::ranges::find_if(modes, same_size);
    }
    if (own != modes.end()) {
        std::rotate(modes.begin(), own, own + 1);
    }
    return modes;
}

const SDL_DisplayMode* find_mode(std::span<const SDL_DisplayMode> modes,
                                 const platform::Resolution& size) {
    if (size.width == 0 || size.height == 0) {
        return modes.empty() ? nullptr : &modes.front();
    }
    const auto found = std::ranges::find_if(modes, [&](const SDL_DisplayMode& mode) {
        const platform::Resolution resolution = to_resolution(mode);
        return resolution.width == size.width && resolution.height == size.height &&
               (size.refresh_rate == 0.0f ||
                std::abs(resolution.refresh_rate - size.refresh_rate) < 0.5f);
    });
    return found == modes.end() ? nullptr : &*found;
}

} // namespace dream::modules::sdl3
