# 0165. Decals, and pictures that lights shine through

- Status: Accepted
- Date: 2026-12-29

## Context

Places look used when their walls and floors have stains, cracks, posters and puddles, and lit when
the light is broken by blinds, leaves or bars. Putting either into every model and texture takes a
texture for each wall. Both are pictures laid over what is already there: one from a box onto
surfaces, the other from a light onto all it reaches.

`forward_hd` ([ADR 0163](0163-forward-hd-renderer.md)) already leaves each pixel's depth and normal
before it lights the scene, which is what laying a picture over it takes.

## Decision

**`Frame::decals`**, each a box in the world with a color, a picture, a normal map and a roughness.
After the first pass, `forward_hd` draws the boxes into two targets the size of the scene: the
decals' color with how much it covers, and their normal and roughness. The lit pass then mixes them
into each surface before lighting it, so sun, lamps, shadows and reflections fall on a decal as on
the surface under it, and games' material shaders take decals without a change. Surfaces turned away
from the picture fade out, so it doesn't smear down a wall's side.

**`MeshDraw::takes_decals`** keeps them off a part, such as a crate standing in a puddle. The first
pass writes it beside the normal. Skinned parts never take them, since a decal stays in the world
while a character walks through it.

**`Light::pattern`**, a picture for a spot light to shine through, as a slide in a projector. The
renderer copies the pictures in use into one texture, 16 of 256 by 256, as lights first use them, so
that a pixel can read any light's without binding each. The fog
([ADR 0164](0164-light-in-fog.md)) reads them too, which makes the beams.

**In the runtime**, a `Decal` component, `pattern` in `SpotLight`, and `takes_decals` in
`MeshRenderer`. A decal's normal map holds numbers, not colors, so it is a new kind of asset,
`DataTextureAsset`: a PNG read as it is. It can't be in a folder named `textures`, whose images the
build compresses as colors, and loading one from there says so.

**Five more texture slots** in `rhi`, 13 in all, for the two decal targets, the lights' pictures, and
the fog. Every graphics API the engine draws with has at least 16. In `directx12`, drawing and
compute shaders now have a root signature each, as one can't hold the textures and the storage that
compute shaders write.

`[renderer] decals` turns decals off for a project. They aren't in `Quality`: what a stain hides or
shows can matter to the game.

## Alternatives

- **Decals as flat models** just before the wall. They work in every renderer, with a material of
  their own, but only on flat surfaces, and can flicker against them.
- **Drawing over the lit scene.** One pass less, but the picture then has the wrong light.
- **Each light's picture in a slot of its own**: eight lights would take all the slots.

## Consequences

- Blended surfaces, such as glass, take no decals, as the first pass leaves them out. What is behind
  the glass shows its own.
- Decals cost by the pixels their boxes cover, in two passes, so many large ones over each other are
  dear. At most 1024 in view are drawn. Without any in view, there are no passes for them.
- A frame with decals needs the first pass, even with ambient occlusion and anti-aliasing off.
- At most 16 pictures for lights are in use at once, and only spot lights have them.
- `forward`, `forward_plus` and `sprites` draw neither.
