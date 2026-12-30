# 0187. Light for rooms, worked out beforehand

- Status: Accepted
- Date: 2026-12-30

## Context

One environment lights the whole scene ([ADR 0040](0040-environment-lighting-and-bloom.md)), indoors too.
So a closed room is as bright as the field outside, a red wall gives the floor no red, and a metal ball
in a cellar mirrors the sky. Working this out while the game runs takes hardware ray tracing, which a card
of 2016 lacks. The rooms of most levels stand still, so it can be worked out while they are made.

## Decision

**An interface, `light_baker`,** takes triangles, their colors, lamps, the sun and the sky, and tells
what light comes to a point, from everywhere, and what is seen from it.

- `path_traced` follows rays from wall to wall on the processor. It has no library: a tree of boxes and
  the engine's own math are enough, and it gives the same light each time.
- `null` tells of no light.

**In the runtime, `LightBaking` gathers what stands still in a world,** calls the module on threads
beside the game, and writes `.light` files. The editor's "Bake light" and a game's own tools use it. A finished game
only reads the files, and lists no `light_baker`.

**A room is a box, the `baked_light` component,** on an entity that gives its place and turn. It keeps:

- **Points in a grid.** Each knows the light from all around as four numbers a color, and how far it sees
  each way. A surface takes the light of the eight points around it, less from those that a wall hides, after
  Majercik and others (2019). So light doesn't leak through walls, and what moves is lit as well as
  the walls are.
- **A picture of the room** from one place, blurred for rough surfaces. A mirrored line is followed to
  the box's wall and looked up there, so reflections sit where the walls are.

**It holds only light that has touched something, and the sky's.** The renderer goes on to draw what comes straight
from lamps and the sun, with their shadows. So lamps still flicker and move, but the light they
spread stays as it was baked, unless `in_baked_light` is off for them.

**Rooms are data for the renderer:** `SceneRenderer::load_baked_light` takes one, and the frame says where each stands.
Both are optional, and only `forward_hd` has them. All rooms share one texture of half floats, which gets
128 rows a frame, so a room that loads while the game runs doesn't stop it. At most 16 are drawn at once, the
nearest in view.

**`rhi` gets two more texture slots,** 15 in all: this texture, and the last frame for
[reflections](0188-reflections-from-the-screen.md). Direct3D 11 and OpenGL ES promise 16.

## Alternatives

- **Light maps,** a picture of the light on each surface. They show finer shadows, but every model needs
  a second set of texture coordinates without overlaps, and what moves needs points anyway.
- **Points that are worked out as the game runs,** with rays on the graphics card. Phase 18's step for new
  cards can fill the same grid.
- **A baker on the graphics card.** Faster, but it would need each graphics API, and rays in compute
  shaders. The processor's threads take seconds for a room.
- **Embree** for the rays. It is fast and its license fits, but it is a large library for work done now and then.

## Consequences

- A level's rooms must be baked again when walls, lamps or the sun change. Nothing warns of old light.
- Light finer than the grid is lost: a thin crack's glow, or contact shadows, which ambient occlusion adds.
- A door that opens doesn't let light in. Bake it open, or give the lamp light of its own.
- Other renderers draw the rooms with the environment's light, as before.
- A room of 11 x 6 x 11 points and its picture is about a megabyte.
