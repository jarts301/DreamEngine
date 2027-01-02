# 0204. Pictures between frames

- Status: Accepted
- Date: 2027-01-01

## Context

Screens show 120 pictures a second and more, and graphics cards seldom draw that many of a detailed
place. New cards come with frame generation: a picture made from the last two frames is shown between
them, for a small part of what drawing one costs. Movement looks smoother. The game answers no sooner, and
in fact a little later, as a frame waits for the picture before it.

Two things are needed: making the picture, and showing two pictures for each frame at an even pace.
The second is the harder one. If both are shown as soon as they are ready, they come right after one
another, and nothing is gained.

## Decision

**An interface `frame_generation`**, with the modules `midway` and `null`. The renderer gives it each
finished frame and the one before, without the interface, with depth, motion and the camera's own
movement. It draws the picture halfway between them into the pass it is asked to. `forward_hd` draws
the interface, sprites and debug lines over both pictures, so they stay sharp.

**`midway` follows how everything moved**, which the renderer's first pass already knows. Each pixel
looks for the surface that is there halfway: it starts from its own movement and that of the nearest
surface in the squares around it, and follows each to where that surface is in the frame. Of several,
the nearest hides the others. The color is the mean of both frames', or that of the one frame in which
nothing nearer covered or touched the place. What only the last frame shows, as the frame now hides
it, comes from there. Three passes of fragment shaders do it, on any graphics API.

**`rhi` gets frames of two pictures**, an optional capability: after the window's first pass,
`CommandList::begin_second_picture` has the passes after it draw a second picture. Both are drawn in
one go. The first is shown when they are ready, and the second half a frame later.
`Device::supports_frame_pairs` says whether the device can, and `use_frame_pairs` turns it on.

**Vulkan does it with a second queue and a thread.** The drawing queue is busy with the next frame
when the second picture is due, and a picture shown through it would wait for that. The second queue
only shows pictures: another of the same kind, as NVIDIA's cards have, or one that computes, as AMD's
have. The thread waits for the frame to be drawn, shows one picture, sleeps half of what the last
frames took, and shows the other. Both are only made when the project has `rhi.frame_pairs = true`.

**On where it works, off in the low preset.** `Quality::frame_generation` turns it off, and
`SceneRenderer::features` says whether there is any. After a cut, or a camera that jumps, the frame is
shown alone.

## Alternatives

- **AMD's FSR 3.** Open source, but it also takes a search for movement in the picture itself, in
  compute shaders that write textures, which `rhi` lacks, and it replaces the swap chain with one of its own.
  It may look better where the renderer isn't told how things move, such as in shadows. It can still come as another
  module.
- **NVIDIA's DLSS.** Proprietary, so only as a module in a game
  ([ADR 0083](0083-proprietary-sdks-in-game-modules.md)).
- **Two frames for `rhi` in the place of one of two pictures.** It needs nothing new and works on
  every API, but the game's thread would sleep between them, and the card would stand idle.
- **Guessing the next picture, not one in between.** It adds no wait, but shows what may never
  happen: characters overshoot each time they stop.
- **More than one picture between frames.** The interface can grow for it when somebody needs it.

## Consequences

- Nothing changes for games that don't list it. Those that do keep two more of the window's pictures,
  two finished frames and how they moved in the graphics card's memory: about 270 MB at 3840 by 2160, and
  less with a lower `render_scale`.
- A frame is seen about half a frame later. That suits games that draw 50 frames a second or more already; at 30,
  the wait is felt and the mistakes are seen.
- Shadows, reflections and what shines through moving glass have no movement of their own. They are
  the mean of both frames, so fast ones show twice, faintly.
- Measured in the `graphics_hd` sample, against a frame that was really drawn halfway, in a window of
  960 by 540. The mean difference, of 255:

  | The camera turns | The picture made | The frame shown again |
  |---|---|---|
  | 1.5 radians a second | 2.7 | 9.8 |
  | 0.15 radians a second | 1.7 | 2.1 |

- On an NVIDIA RTX 5080 with a screen of 75 Hz, and the card busy for 24 of every 27 ms, 8 of 10 pictures
  were handed over 13.1 to 13.7 ms after the one before, and the next frame's drawing held none up. The
  same with a queue that computes. This was measured with the window hidden. In a visible one, by the
  driver's word on when each picture is on screen, all came one refresh after the one before.
- At 3840 by 2160 it adds 0.3 to 0.5 ms to each frame.
- Only Vulkan showed two pictures at first. Since [ADR 0205](0205-new-graphics-cards-with-direct3d.md)
  Direct3D 11 and 12 do too. No AMD or Intel card has been tried.
- `renderer.only_generated_frames` shows only the pictures between, on any API. The sample's `between_`
  checks compare one with a reference.
