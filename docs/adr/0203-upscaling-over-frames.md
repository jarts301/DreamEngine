# 0203. Upscaling that adds up frames

- Status: Accepted
- Date: 2027-01-01

## Context

Drawing fewer pixels is what helps a slow graphics card most, and what makes rays affordable on the
new ones. FSR 1 ([ADR 0167](0167-upscaling.md)) enlarges one finished frame, so it can't show what
that frame lacks: at half the size, a fence breaks up.

Temporal anti-aliasing already draws each frame a fraction of a pixel off from the last. Over a few
frames, a smaller scene is sampled as densely as one of the window's size. Adding those samples up in
a picture as large as the window brings the detail back. FSR 2 and later, and NVIDIA's DLSS, do this.

## Decision

**The `upscaler` interface grows by an optional capability.** An upscaler whose `adds_up_frames` is
true gets the scene through `add_up`, in the place of the renderer's own anti-aliasing: its colors
before bloom and tone mapping, depth, motion, how far the frame was moved, and the camera's own
movement since the last one. It returns a texture of the window's size. That is also what DLSS and
AMD's own code ask for. Upscalers of one finished picture, as `fsr`, stay as they are.

**A module `temporal`**, with three passes:

1. At the scene's size: how the nearest surface around each pixel moved, and whether something hid it
   in the last frame.
2. At the window's size: this frame's pixels, each counted by how near it lands to the middle of the
   window's pixel, are added to what was kept. Every pixel remembers how many samples it is made of.
   What no longer fits the colors around it is pulled back to them, and then counts for less. Where
   nothing moves it has more room, so thin things stay.
3. Sharpening, which hardly goes past the brightest and darkest neighbor.

**Fragment shaders do all of it**, so it works on every graphics API and card with targets of half
floats. It needs no textures that compute shaders write, which `rhi` still lacks.

**`forward_hd`** uses it where a quality has `render_scale` below 1 and temporal anti-aliasing on.
The frame is moved to 8 places for each pixel of the window that one of the scene covers, 18 at two
thirds and 32 at half. Bloom, tone mapping and grading run on the large picture. The surfaces' own
textures are read at the level of detail of the window's size, also in the first pass, so that
cut-out parts are cut the same in both.

## Alternatives

- **AMD's FSR 2 or later itself.** It is open source, but its code runs on Direct3D 12 and Vulkan
  only, and it takes about eight compute passes. It can still come as another module.
- **A second upscaler in one project, for when anti-aliasing is off.** With `temporal`, such a scene
  is stretched. Turning anti-aliasing off at a low `render_scale` has no good picture either way.
- **Doing it inside `forward_hd`.** Modules in games, such as one for DLSS, need the same inputs.

## Consequences

- Nothing changes for games that list `fsr`, `null` or no upscaler.
- In the `graphics_hd` sample at 3840 by 2160, on an NVIDIA RTX 5080, a frame takes 2.15 ms at full size,
  1.47 ms at two thirds and 1.21 ms at half. `fsr` takes 1.32 and 1.00 ms. The `ray_tracing` sample's room, with
  all its rays, goes from 8.76 ms to 4.22 and 2.92 ms.
- Compared with the scene at full size, in a window of 960 by 540 with a turning camera, pixels that
  are off by more than 3 of 255:

  | `render_scale` | `temporal` | `fsr` |
  |---|---|---|
  | 0.67 | 3.9% | 14.3% |
  | 0.5 | 9.2% | 21.6% |
  | 0.5, standing still | 4.5% | 20.5% |

- Five textures: two of the scene's size and two of the window's, of 8 bytes a pixel, and one of
  the window's, of 4. The renderer's own two for anti-aliasing aren't made then.
- At half the size, the edges of what moves are a little rough, as few frames have seen them.
- Smoke, and what a material shader moves, have no motion of their own, so they blur a little.
- Reflections by rays are found at the scene's size, and stay as coarse as that.
- Textures that only a game's own shader reads aren't read finer.
