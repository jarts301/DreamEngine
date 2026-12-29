# 0164. Light that shows in the fog

- Status: Accepted
- Date: 2026-12-29

## Context

The scene's `fog` ([ADR 0146](0146-fog.md)) hides what is far, by a formula each surface works out
for itself. Lights don't show in it, so a street lamp in thick mist lights the ground and leaves the
air dark. Dark places need the opposite: beams from windows, glows around lamps, and the shadows
that things cut into both. That takes the light at many points along each pixel's line of sight,
which ADR 0146 left out as too much for phones. `forward_hd` ([ADR 0163](0163-forward-hd-renderer.md))
is for graphics cards that can do it.

## Decision

**The same `fog`, with three settings more:** `scattering`, how much of the lights' light it catches,
0 unless a scene says otherwise; `forwardness`, how much of that light goes on toward where it was
going; and `reach`, how far from the camera it shows. The other renderers ignore them and draw the
fog's color, thickness and height as before, so one scene suits all.

**The view is cut into boxes,** 160 across, 90 down and 64 deep, finer near the camera. Two passes
fill them each frame:

1. `hd_fog_light` finds, in each box, how thick the fog is and what light it catches: the sun's and
   every point and spot light's that reaches it, through their shadow maps and pictures
   ([ADR 0165](0165-decals-and-light-patterns.md)).
2. `hd_fog_sum` adds them up from the camera outward, so that each box holds all the light on the way
   to it and how much of what is behind it still shows.

The scene, the sky, particles and trails then read one place in the second in place of the formula.
Past `reach`, the formula goes on from there.

**Frames share the work.** Each frame looks at another place in each box, and keeps 90% of what the
frames before found there, looked up where that part of the world was. One sample of each shadow is
then enough. When the camera jumps, it starts over.

**The boxes lie side by side in an ordinary texture,** 1280 by 720, 8 by 8 slices, written by drawing
into it. Three of them take 22 MB, and only once a frame has such fog.

**Settings:** `[renderer] volumetric_fog`, and `Quality::volumetric_fog` for the player's choice of
quality, off in the low preset. Without it, the fog is drawn as the other renderers draw it.

## Alternatives

- **A 3D texture filled by compute shaders**, as many engines have. `rhi` would need 3D textures and
  textures that compute shaders write, on six graphics APIs, for the same picture. Blending between
  two slices by hand costs one more read.
- **Steps along each pixel's line of sight**, read from the shadow maps in the lit pass. Every pixel
  would pay for each light again, and glass and particles in front would need the same once more.
- **Beams as models**, cones that games place and light by hand. They need nothing from the engine,
  but no shadow cuts them, and the camera can't go inside.

## Consequences

- Beams end where shadows begin only for lights that cast them; the others shine through walls into
  the fog, as they do onto surfaces.
- A box is about half a degree of the view wide, so thin things leave no shadow in the fog,
  and the edge of a beam right before the camera looks soft.
- A light that goes out leaves its glow for some frames.
- The fog is as thick everywhere at one height: no patches and no drifting smoke in it yet.
- The light in the fog isn't dimmed by the fog between it and the light.
