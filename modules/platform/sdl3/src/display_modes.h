#pragma once

#include "dream/platform/platform.h"

#include <SDL3/SDL_video.h>

#include <span>
#include <vector>

namespace dream::modules::sdl3 {

// A mode's size in pixels. SDL gives it in window units, which a high-density screen draws at more
// pixels.
[[nodiscard]] platform::Resolution to_resolution(const SDL_DisplayMode& mode);

// A screen's full screen modes in the order to offer and search them: the one for a player who
// chose no size first, then by pixels, largest first, each size's densest modes before its others.
//
// Dense screens list many sizes twice, such as 3024x1964 window units at 1 pixel each and 1512x982
// at 2. Both draw the same pixels, but the first has a display scale of 1, which halves the
// interface. SDL lists that one first.
//
// The first is the largest, but on a dense screen the desktop's own mode, `desktop`. Such a screen
// also lists sizes with more pixels than it has, which cost more to draw and aren't sharper.
[[nodiscard]] std::vector<SDL_DisplayMode> order_modes(std::vector<SDL_DisplayMode> modes,
                                                       const SDL_DisplayMode* desktop);

// The first of `modes` with `size`'s pixels, and its refresh rate unless that is 0; the first of
// all for a size of 0. Null if there is none.
[[nodiscard]] const SDL_DisplayMode* find_mode(std::span<const SDL_DisplayMode> modes,
                                               const platform::Resolution& size);

} // namespace dream::modules::sdl3
