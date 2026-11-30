# 0055. Particle flipbooks

- Status: Accepted
- Date: 2026-11-29

## Context

A particle's texture was one still image (ADR 0038). Flames, explosions, smoke puffs and magic are
usually drawn as animations, frames in a grid, which artists make in any image editor or
effects tool. Without them, a flame was a glowing dot whose shape never changed, and an explosion
needed many emitters to seem to evolve.

## Decision

### Frames

`EmitterDesc` gains a flipbook, and `Particle` its frame:

- `frame_columns` and `frame_rows` cut the texture into a grid of equal frames, numbered from the
  top left, row by row, as sprite sheets are (ADR 0039); `frame_count` uses only the first ones.
- With a `frame_rate`, each particle plays its frames at that many a second, looping, as long as it
  lives. Without one, it plays them once from its birth to its death, whatever its lifetime, as a
  one-off explosion should.
- `random_start_frame` starts each particle at a frame of its own, so neighbors don't flicker in
  step.

The `cpu` module checks the grid (1 to 4096 frames, using no more than it has) and gives each
particle its frame as it writes it out. The random start frame is drawn after a particle's other
values, so effects without a flipbook are born exactly as before.

### Drawing

The runtime turns each particle's frame into the part of the texture it shows, a rectangle of
texture coordinates in `renderer::ParticleQuad::uv`, so renderers know nothing of flipbooks and a
future one, such as on the GPU, gets the same input. The forward renderer sends it with each
particle, its per-particle data growing from 48 to 64 bytes, and `particles.slang` reads the
texture through it. The soft dot drawn without a texture ignores it. Every graphics backend draws it
the same: the shader change is compiled for each.

### The sample

`tools/make_particle_textures.py` draws `flame_sheet.png`, 16 frames of a flickering flame that
loops. The particles sample's flames use it, at 12 frames a second from random frames: each flame is
now a tongue of fire rather than a glowing dot. Its picture is new, and matches on the five PC
graphics backends; on a Galaxy A57 (Xclipse 550) with Vulkan, and on a Redmi Note 10S (Mali-G76)
with Vulkan and OpenGL ES, whose two pictures are identical. The render demo's campfire has no
flipbook, and its picture is unchanged.

## Consequences

- Animated effects come from one texture and five settings.
- Each particle costs 16 more bytes to send to the GPU each frame: at the renderer's limit of
  32,768 particles, half a megabyte more of the frame's memory.
- Frames switch at once; blending between them, for slow animations, would need the next frame's
  rectangle and a fraction, and is left for later.
- Mip levels of a flipbook blend neighboring frames at their borders; frames need a little clear
  edge, which the guide says.
