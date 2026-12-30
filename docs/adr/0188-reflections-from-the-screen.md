# 0188. Reflections from the screen

- Status: Accepted
- Date: 2026-12-30

## Context

A room's picture ([ADR 0187](0187-baked-light.md)) is seen from one place and holds only what stands
still. On a polished floor, the ball that stands on it isn't mirrored under it, nor is anybody who walks by.
Most of what such a floor shows is on the screen already.

## Decision

**`forward_hd` follows mirrored lines through the last frame,** with `screen_reflections = true` in
`[renderer]`. While it draws a smooth surface, it takes 24 steps along the line, close together at first,
until one is behind what the last frame shows there, and then closes in on it.

**What isn't found comes from the room's picture, or the environment.** It fades to them at the screen's
edges, at the end of the line, for what comes back toward the camera, and from a roughness of 0.25 to 0.45.
So a surface always mirrors something likely.

**The last frame is kept in one texture of half floats,** with the distance as its opacity, before bloom and
tone mapping. A pass of its own copies it. The frame's own colors can't be read while they are drawn.

**It is off unless a project asks for it.** It costs a pass and memory, and games made before look as they did. The player's
quality can turn it off, and the low preset does.

## Alternatives

- **A pass after the scene,** with the normals and roughness of each pixel kept. It would mirror this frame
  and not the last, but could no longer take the place of the light that the surface had already mirrored,
  without another target.
- **A tree of the nearest distances,** to take long steps safely. Worth it for sharp mirrors far away; the noise
  in the steps, which anti-aliasing smooths, does for floors.
- **Planar reflections,** which draw the scene again. Exact, for one flat mirror, at the price of a second scene.

## Consequences

- What is off the screen, or hidden, isn't mirrored this way.
- Reflections are one frame late, which shows only on what moves fast.
- Without temporal anti-aliasing, their noise shows.
- Rough and blended surfaces do without.
