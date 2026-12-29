# 0099. Display modes and vsync

- Status: Accepted
- Date: 2026-12-11

## Context

PC players expect a game's settings to offer a window, a borderless window covering the screen,
and exclusive full screen at a resolution they choose, with vsync on or off, and to find their
choice again on the next run. The engine opened a resizable window of the size in `dream.toml`,
and every graphics backend waited for the screen's refresh: Vulkan's FIFO mode, `Present(1, 0)`
on Direct3D, and a swap interval of 1 on OpenGL. Phones and tablets always fill the screen, so
only vsync applies there. This is the second part of the roadmap's "Player-facing basics", after
localization ([ADR 0098](0098-localization.md)).

## Decision

- **`platform::DisplayMode`**: `Windowed`, `Borderless` (the desktop's resolution, which other
  windows can come in front of at once) and `Fullscreen` (the screen given to the game, at one of
  its own resolutions). The platform gets three optional capabilities: `supports_display_modes`,
  `fullscreen_resolutions` (largest first, each with its refresh rate) and
  `set_display_mode(mode, size)`. The defaults have none, as phones do. `sdl3` has them on
  desktops through SDL's full screen modes, though not with its dummy and offscreen drivers. It
  waits for the window system before returning, and the new size arrives as `SurfaceResized`, as
  for any resize. *Since changed:* the first of `fullscreen_resolutions` is the one an unset size
  takes, which on a dense screen is the desktop's own (see below).
- **`rhi::Device::set_vsync(enabled)`**, an optional capability that returns whether the device
  does what was asked:
  - **Vulkan** rebuilds its swapchain with mailbox, else immediate, where the surface offers them,
    and FIFO otherwise.
  - **Direct3D 11 and 12** present with a sync interval of 0. They make their swapchains able to
    tear where Windows allows it, so frames show at once. Without that, flip-model swapchains show
    the newest frame at the next refresh, which still doesn't hold the game back.
  - **OpenGL** sets the swap interval through WGL or EGL. EGL reports off as working only where
    the configuration's minimum interval is 0.
  - **Metal and null** keep the default, which leaves vsync on. Metal's `displaySyncEnabled` is
    left until it can be checked on a Mac. *Since added (ADR
    [0107](0107-right-to-left-text-and-mac-displays.md)).*
- **The runtime's `Display`** reads `[display]` from `dream.toml` (`mode`, `width`, `height`,
  `refresh_rate`, `vsync`) as a first run's settings. It reads the player's choice from
  `user:/settings/display.toml`, which `apply` writes after each change it could show.
  - A change the screen refuses leaves the old settings in place.
  - At start, saved settings the screen can't show, as after changing monitors, fall back to the
    project's, then to a window. A damaged file is ignored. Neither stops the game.
  - `vsync_off_works` tells a settings menu whether turning vsync off did anything, as on phones
    that always wait.
- **The `display` sample** measures its frame rate with vsync on and off. On desktops it then goes
  borderless, full screen at the largest resolution, and back to a 1280x720 window. It takes the
  screen, so the tests run only its version without graphics, in a hidden window; the versions on
  each Windows backend are run by hand.

## Consequences

- A settings menu needs only `Display`: the modes, the resolutions to list, and `apply`.
- Exclusive full screen is SDL's: on Windows a borderless window at the chosen mode, which the
  system may switch to direct scan-out. DXGI's own full screen state isn't used, so Alt+Tab
  behaves as for other windows.
- The Mac's own full screen, a space of its own, and ProMotion pacing wait for Apple hardware
  (Phase 14).
- *Since fixed:* full screen on a Retina Mac drew the interface at half its size. SDL lists such a
  screen's sizes in window units, so 3024x1964 at 1 pixel each came before 1512x982 at 2, which is
  as sharp and has a display scale of 2. `sdl3` now orders the modes by their pixels, and takes the
  densest of those with the same ones. An unset size takes the desktop's own mode there, so full
  screen looks as borderless does, because Macs also list sizes larger than the screen has pixels.
  Other screens still take their largest.
