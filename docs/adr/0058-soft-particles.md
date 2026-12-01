# 0058. Soft particles

- Status: Accepted
- Date: 2026-12-01

## Context

Particles are squares facing the camera, tested against the scene's depth (ADR 0038). Where a big
one crosses a surface, such as smoke on the ground or mist in a valley, the surface cuts it along a
hard line. Soft particles fade out as they near what is behind them, which needs the scene's depth
as a texture while particles are drawn. The graphics interface let only the shadow slot take a depth
texture, and only through a comparison sampler (ADR 0027), and a texture can't be read in the pass
that writes it.

## Decision

### The graphics interface

Slot 1, the clamp slot, may also take a `Depth32Float` texture: `rhi::k_depth_read_slot`. It is
read without filtering, at texel centers, and gives the depth from 0 to 1 on every backend.
`rhi::slot_takes(slot, depth)` says which slots take which textures, and every backend checks
`bind_texture` with it: the shadow slot takes only depth textures, slot 1 either, the others none.
OpenGL gives every depth texture nearest filtering of its own and reads it without a sampler object
outside the shadow slot, as it already did full floats: OpenGL ES can't filter depth, and a depth
texture set to filter is incomplete there and reads as 0, which hid every particle on a Mali-G76
while desktop OpenGL drew them. Vulkan gives it a nearest sampler with no comparison.

Slang emits an extra sampler argument for `Load` and `GetDimensions` on a combined `Sampler2D` for
HLSL, which fxc refuses, so the shader reads depth with `SampleLevel` at the pixel's texel center,
with one over the texture's size passed in its constants.

### Drawing

In HDR, the forward renderers draw particles in a second pass after the scene's: the HDR color
image only, with no depth target, the scene's depth bound to slot 1. Without depth testing, each
particle compares its own depth with the scene's at its pixel, turns both into meters from the
camera with the near and far planes, and multiplies its opacity by how far in front it is over the
fade distance, from 0 at the surface to 1. Behind a surface it is hidden as before. Trails are still
drawn in the scene's pass. Without HDR, or with no particles in the frame, particles stay in the
scene's pass, with hard edges.

### The setting

`[renderer] soft_particles` is the fade distance in meters, from 0 to 100: 0 gives hard edges. It is
0.5 on PCs and 0 on phones. Measured in the particles sample at full screen, the second pass cost a
Galaxy A57 (Xclipse 550) 0.17 ms of GPU time a frame, 5.59 against 5.76 ms, but a Redmi Note 10S
(Mali-G76) 2.3 ms of frame time, 20.24 against 22.51 ms: a tile-based GPU loads and stores the whole
HDR image again for the second pass, and the Mali has the least bandwidth. A game turns it on after
checking its own phones. The renderer's line in the log says which it uses.

### The sample

The particles sample gains a low mist of textured smoke lying on the ground, which shows a hard line
at each particle without soft particles and fades into the ground with them. Its new picture matches
on the five PC graphics backends and WARP. With soft particles turned on, it is drawn the same on a
Galaxy A57 with Vulkan and a Redmi Note 10S with Vulkan and OpenGL ES, whose two pictures are
identical.

## Consequences

- Smoke, mist, dust and fire meet the ground and walls without a line.
- One more render pass in HDR, nearly free on a desktop and on the Xclipse, but not on Mali phones,
  so phones keep hard edges unless the game asks.
- Particles in the second pass are no longer depth-tested by the hardware, so every pixel they
  cover runs the fragment shader, even behind a wall; the shader hides it, but doesn't save the
  work.
- The sprites renderer and LDR scenes don't have soft particles. Soft trails, and a depth read at
  lower resolution for phones, aren't done.
