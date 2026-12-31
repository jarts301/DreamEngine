# 0163. A renderer for PC graphics cards

- Status: Accepted
- Date: 2026-12-28

## Context

`forward` and `forward_plus` draw the scene once and are made to be cheap on phones. Two things that
players of PC games expect need more passes: edges without stairs, and creases that are darker than
open places. Both need to know, for each pixel, how far away its surface is and which way it faces,
before the scene is lit, and the first also where that surface was in the last frame. Phones should
pay for none of it, and games that exist should look as they do.

## Decision

**A renderer module, `forward_hd`**, for PCs, Macs and consoles. Like `forward_plus`, it is the
`forward` module's source, built with a define of its own, so it draws all they draw, with up to 256
lights. Its lit shaders are files of their own (`hd_forward` and its variants) that include
`forward.slang`, whose code for the others stays as it was. It adds:

- **A first pass** (`hd_prepass`) over opaque and cut-out parts. It writes depth and, in one target
  of half floats, how far each pixel's surface moved on screen since the last frame, and its normal.
- **Ambient occlusion** from those two: ground-truth ambient occlusion (Jimenez and others, 2016), at
  half size, then blurred to whole size without crossing edges. It darkens only the light from all
  around, from the environment or `ambient`, since the sun and lamps have shadows.
- **Temporal anti-aliasing.** Each frame is drawn a fraction of a pixel off from the last and added
  to what the frames before it gave, looked up where each surface was. Colors that no longer fit what
  is around the pixel are pulled back to it, so moving things leave no trail.

**The scene's pass draws its depth again**, a few of the smallest steps nearer than the first pass's,
so that a shader compiler that rounds the two differently hides nothing. Close to the camera and
far from the world's middle, rounding alone is more than those steps, so both passes also work a position
out with sums that the graphics card's driver may not shorten (`exact.slang`). The pipelines' depth bias takes
the steps off. The vertex shader did at first, and then the graphics card cut the two passes' triangles
differently at the view's edges, so that a large floor vanished at some angles. Of surfaces in one place,
the first drawn stays, as in the other renderers. Drawing against the first pass's depth without
writing any let the last one stay instead, and the ground through a crate's bottom changed.

**Parts have a number, `MeshDraw::id`**, which the runtime makes from the entity, so the renderer can
remember where each was. It keeps last frame's joints next to this frame's for skinned parts. A part
that is new, or wasn't drawn last frame, starts still. When the camera jumps, more than 10 meters or
60 degrees at once, the frames before are forgotten.

**The graphics interface gets a ninth texture slot**, 8, as the lit pass used all eight. One target
holds all that the first pass leaves, so several color targets wait until something needs them. All
passes are ordinary ones that fill the screen, without compute shaders, so the module works on every
graphics API.

**Settings:** `[renderer] ambient_occlusion`, with its radius and strength, and `anti_aliasing`.
`Quality` turns both on and off for a player's choice of quality
([ADR 0105](0105-graphics-quality.md)): the low preset leaves ambient occlusion out.

## Alternatives

- **Multisampling** smooths the edges of models only, not cut-outs or bright glints, and costs memory
  for each light and target. What upscalers need is the same motion that this keeps.
- **Deferred lighting**, which writes materials to several targets and lights them later. Games'
  material shaders ([ADR 0143](0143-material-shaders.md)) and blended parts would need a second way
  to be lit, and a card of 2016 would read more memory for each pixel.
- **Settings in `forward_plus`** instead of a module: its shaders and memory would grow on phones.

## Consequences

- Opaque parts are drawn twice, which costs vertices and draw calls, on the processor too. What is
  hidden costs less, as the first pass has found what is in front.
- What a game's material shader moves, such as swaying leaves, is taken to have moved as far a frame
  ago. Particles, trails and blended parts have no motion of their own. These can blur a little.
- The picture depends on the frames before it, so a screenshot check has to move the scene on by the
  same time each frame.
- Light in fog ([ADR 0164](0164-light-in-fog.md)), decals and patterns in spot lights
  ([ADR 0165](0165-decals-and-light-patterns.md)) and color grading
  ([ADR 0166](0166-color-grading.md)) came after it. Upscaling came last
  ([ADR 0167](0167-upscaling.md)).
