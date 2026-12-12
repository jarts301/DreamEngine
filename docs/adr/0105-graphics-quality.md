# 0105. Graphics quality chosen for the hardware

- Status: Accepted
- Date: 2026-12-12

## Context

A game draws the same on every device but for a few defaults phones have. The same scene can take
one GPU half a millisecond and another forty, so players expect to choose how much is drawn, and
most never open that menu: what matters most is what the game starts with. Players also ask for a
limit on frames a second, which saves battery and heat. The `[renderer]` settings could only be
changed before a game starts.

## Decision

- **A renderer takes a `renderer::Quality` between frames,** through the optional
  `SceneRenderer::set_quality`: ceilings for the shadow maps' size, cascades, samples and shadowed
  lights; whether bloom and soft particles are drawn; how soon simpler models are used; and a scale
  for the 3D scene, which is then stretched to the window while the interface, sprites and debug
  lines stay sharp. It only ever lowers the project's settings. `forward` and `forward_plus` do it,
  remaking the shadow map and the scene's targets and never a pipeline, so a change has no long
  hitch.
- **The runtime's `GraphicsQuality` has three presets and Automatic.** High is the project's
  settings in full, so nothing changes for games that don't use it. A project can change what each
  preset does, in `[quality.low]`, `[quality.medium]` and `[quality.high]`. The player's choice is
  kept in `user:/settings/quality.toml`.
- **Automatic measures the GPU, with a new `benchmark` interface** and its `shading` and `null`
  modules. During the first seconds of the first run, `shading` draws a lit, textured square off
  screen in some frames and not in others, and compares the GPU's time for both. The load grows
  until it stands out, at 2 to 5 ms, so a fast GPU gets hundreds of layers and a phone four. The
  result is milliseconds for a million pixels. It is kept with the GPU's name, the new
  `rhi::Device::gpu_name`, and measured again only for another GPU.
- **A device that gives no GPU times is measured by its frames.** The load grows until frames come
  clearly later, then by half as much again; the difference is what that half cost. The same
  happens when times arrive but frames suffer from work the times don't show.
- **The best preset expected to fit `target_fps` is used,** 60 by default: the measurement, times
  the window's megapixels, times the preset's `cost`, which a project sets for what its game draws.
  With no measurement it goes by memory, and a phone with less than 4 GB always starts at Low.
- **`App::set_frame_limit` changes the limit on frames while the game runs.** `app.max_fps` is only
  where it starts, and `app.max_fps_on_battery` still lowers it.
- **The settings menu has a row for each,** offered when a game gives its `GraphicsQuality`, and
  asks for `frame_limit`, in `SettingsMenuParts`.
- **The new `quality` sample** has many lights, shadows and bloom, and shows the preset, the
  measurement and the GPU's time. Its checks draw the Low preset.

Two backends' GPU times were wrong, which measuring showed:

- Direct3D 11 counted the wait for the screen as work, so every frame seemed to take as long as the
  screen's refresh. The window's picture is now cleared before the clock starts, which takes the
  wait with it.
- Adreno's OpenGL ES driver answers every query with the largest 32-bit number. It is now ignored.

## What was measured

The `quality` sample, debug builds, at the phones' 1080 pixels across, in portrait. Frames a second,
with the GPU's milliseconds a frame where the device tells:

| Device | Benchmark | High | Medium | Low | Automatic took |
|---|---|---|---|---|---|
| Galaxy A52s (Adreno 642L), Vulkan | 2.57 to 2.61 ms | 39 (25.4 ms) | 56 (17.8 ms) | 120 (7.1 ms) | Low |
| The same, OpenGL ES, by frames | 3.8 to 4.0 ms | 23 | 31 | 99 | Low |
| Redmi Note 10S (Mali-G76), Vulkan, by frames | 6.6 to 7.4 ms | 26 | 36 | 60 | Low |
| The same, OpenGL ES | 3.5 to 4.9 ms | 28 (42 ms) | 39 (32 ms) | 60 (17 ms) | Low |
| Windows' software renderer, 1280 x 720 | 8.9 to 12.6 ms | 25 (36 ms) | 37 (21.5 ms) | 75 (7.1 ms) | Low or Medium |
| GeForce RTX 5080, five graphics APIs | 0.03 to 0.05 ms | 75 (under 1 ms) | 75 | 75 | High |

The screens refresh 120, 60 and 75 times a second, and nothing went above that. The sample's own
costs, 1.2, 3 and 4.2, come from the A52s. The defaults of 0.6, 1.5 and 2 are half of that, an
estimate for a scene with sunlight, shadows and a few lights: the engine's render demo took the
A52s 5.3 ms with everything on.

## Consequences

- A game gets all this with a `GraphicsQuality`, a `benchmark` module in `dream.toml`, and the two
  fields of the settings menu. Without them it draws as before.
- **The first run shows one preset for a couple of seconds and may then change to another,** which
  can be seen. A phone starts at Medium and a computer at High until the measurement ends. Measured
  by frames, those seconds are slower, and took the A52s seven.
- **The default costs won't fit every game.** A game that draws much more or less than they expect
  should set its own, as `graphics_quality.h` explains; otherwise Automatic is a first guess the
  player can change.
- One measurement says nothing of a phone that slows down as it warms, nor of one scene heavier than
  another. Changing the scale as frames run late would; it could build on `set_quality`.
- A GPU that idles at low clocks, as a desktop's does, measures slower than it can be. It errs
  toward drawing less, and the PC it was tried on had fifty times to spare.
- The scale needs HDR, as only then is the scene drawn apart from the window. The `sprites` renderer
  has nothing to lower, so the menu's quality row stays hidden for 2D games.
- `gpu_name` in the Metal backend is written but not compiled, as no Mac was at hand. Metal, iOS and
  Linux weren't tried.
