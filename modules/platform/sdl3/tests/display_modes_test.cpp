#include "display_modes.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <vector>

using namespace dream;
using namespace dream::modules::sdl3;

namespace {

SDL_DisplayMode mode(int width, int height, float density, float refresh_rate) {
    SDL_DisplayMode made{};
    made.w = width;
    made.h = height;
    made.pixel_density = density;
    made.refresh_rate = refresh_rate;
    return made;
}

// Some of what SDL lists, in its order, for a MacBook Pro with a 3024x1964 screen: by window
// units, so that modes with 1 pixel for each come first.
std::vector<SDL_DisplayMode> retina_modes() {
    return {mode(3024, 1964, 1.0f, 120.0f), mode(3024, 1964, 1.0f, 60.0f),
            mode(1920, 1200, 1.0f, 120.0f), mode(1800, 1169, 2.0f, 120.0f),
            mode(1800, 1169, 2.0f, 60.0f),  mode(1512, 982, 2.0f, 120.0f),
            mode(1512, 982, 2.0f, 60.0f),   mode(960, 600, 2.0f, 120.0f)};
}

} // namespace

TEST_CASE("On a Retina screen, no size takes the desktop's own mode") {
    // Either of macOS's sizes for the desktop, one of which draws more pixels than the screen has.
    for (const SDL_DisplayMode& desktop :
         {mode(1512, 982, 2.0f, 120.0f), mode(1800, 1169, 2.0f, 60.0f)}) {
        const std::vector<SDL_DisplayMode> modes = order_modes(retina_modes(), &desktop);
        CHECK(modes.size() == retina_modes().size());
        const SDL_DisplayMode* const chosen = find_mode(modes, {});
        REQUIRE(chosen != nullptr);
        CHECK(chosen->w == desktop.w);
        CHECK(chosen->pixel_density == 2.0f);
        CHECK(chosen->refresh_rate == desktop.refresh_rate);
    }
}

TEST_CASE("On a Retina screen, a chosen size takes the mode with the most pixels per unit") {
    const SDL_DisplayMode desktop = mode(1800, 1169, 2.0f, 120.0f);
    const std::vector<SDL_DisplayMode> modes = order_modes(retina_modes(), &desktop);
    const SDL_DisplayMode* chosen = find_mode(modes, {.width = 3024, .height = 1964});
    REQUIRE(chosen != nullptr);
    CHECK(chosen->w == 1512);
    CHECK(chosen->refresh_rate == 120.0f);
    chosen = find_mode(modes, {.width = 3024, .height = 1964, .refresh_rate = 60.0f});
    REQUIRE(chosen != nullptr);
    CHECK(chosen->w == 1512);
    CHECK(chosen->refresh_rate == 60.0f);
    chosen = find_mode(modes, {.width = 1920, .height = 1200});
    REQUIRE(chosen != nullptr);
    CHECK(chosen->w == 960);
    CHECK(find_mode(modes, {.width = 1000, .height = 1000}) == nullptr);
}

TEST_CASE("Modes are listed by their pixels, largest first") {
    const std::vector<SDL_DisplayMode> modes = order_modes(retina_modes(), nullptr);
    CHECK(to_resolution(modes.front()).width == 3600);
    for (std::size_t index = 1; index < modes.size(); ++index) {
        CHECK(to_resolution(modes[index - 1]).width >= to_resolution(modes[index]).width);
    }
}

TEST_CASE("On other screens, no size takes the largest, whatever the desktop uses") {
    // Some platforms leave the density at 0.
    const SDL_DisplayMode desktop = mode(1920, 1080, 0.0f, 60.0f);
    const std::vector<SDL_DisplayMode> modes =
        order_modes({mode(3840, 2160, 0.0f, 144.0f), mode(3840, 2160, 0.0f, 60.0f),
                     mode(1920, 1080, 0.0f, 144.0f), mode(1920, 1080, 0.0f, 60.0f)},
                    &desktop);
    const SDL_DisplayMode* const chosen = find_mode(modes, {});
    REQUIRE(chosen != nullptr);
    CHECK(chosen->w == 3840);
    CHECK(chosen->refresh_rate == 144.0f);
    CHECK(find_mode({}, {}) == nullptr);
}
