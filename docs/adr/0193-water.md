# 0193. Water

- Status: Accepted
- Date: 2026-12-31

## Context

[ADR 0147](0147-wind.md) left water to material shaders, as the `ripples` of a sample. That does for a puddle. A lake
needs what such a shader can't reach: the scene behind the surface, to show the bottom and hide it with
depth, and a height that the game knows, so that a boat can float.

## Decision

**An interface, `water`, makes waves from the weather:** up to eight straight ones, each with a way, a length and
a height.

- `waves` spreads them around the wind, longer ones higher, none a round share of another.
- `null` keeps the water still.

**One formula turns waves into a height,** `water::spot_at`, and the renderer's shader has the same. So
`Waters::at` tells a game the height that is drawn, and `floats` lays things on it.

**`forward_hd` draws water after everything solid,** in a pass of its own over a copy of the scene. The copy gives
the bottom, bent by the waves and darkened by depth, foam where it is shallow, and what the surface mirrors. The
rest of the mirrored light comes from the room or the sky. It takes the same lights, shadows and fog as other
surfaces.

**Its surface is one grid,** with its points moved closer together around the camera, so that a pond and a sea cost the
same.

**Other renderers draw a flat, see-through surface.** Things still float on its waves.

## Alternatives

- **Waves from a Fourier transform,** as films have them. More real on an open sea, but the game would have to read
  heights back from the graphics card.
- **Drawing the scene again, mirrored.** Exact for still water, at the price of a second scene.
- **Water that flows,** down rivers and around stones. It needs maps of the flow, which an artist would
  paint, and can come as another module.

## Consequences

- The view from under water is only a clear surface seen from below. Fog and color are the game's to add there.
- What is off the screen isn't mirrored, and the sky is in its place.
- What blends, such as glass and particles, isn't seen through the water.
- Without `hdr`, as with `hdr = "off"`, `forward_hd` draws it flat too.
