# 0201. Shadows by rays

- Status: Accepted
- Date: 2027-01-01

## Context

A shadow map is a picture from the light. Its pixels show on large surfaces, and its edges are equally soft
everywhere. Real shadows are sharp where they start and soften farther from what casts them, as the sun and lamps have a size.

With a [ray scene](0200-ray-scenes.md), a shader can ask for each pixel how much of the light can be seen from it.

## Decision

**`forward_hd` finds shadows by rays wherever it is given a ray scene:** those of the sun and of the two nearest lamps that
cast them. After the first pass over the scene, each pixel sends two rays to each light, to different places on
it. A second pass blends neighbors on the same surface, and temporal anti-aliasing adds up the frames.

**The result goes beside ambient occlusion,** in the other three channels of the one image that the lit shaders read
already. So they need no more textures, and there are no more versions of them. That is why there are two lamps.

**What rays don't hit has a shadow map of its own.** Characters, plants, cut-out parts and meshes still waiting to be built are
drawn into a second map, laid out as the first. The second pass looks it up after blending, so a fence's shadow keeps
its holes. The darker of the two counts. (Since [ADR 0202](0202-reflections-and-light-by-rays.md) rays hit characters and
cut-out parts too, so only plants, what a game's shader moves and meshes still waiting go there.)

**The usual shadow maps stay for what has no place in that image:** fog, water, glass and the other lamps. The sun's isn't
drawn in frames that have none of the first three.

**A player can turn it off,** with `Quality::ray_traced_shadows`. The low preset does. `Features::ray_traced_shadows` says
whether to show the switch.

## Alternatives

- **A ray for every lamp in view.** The cost would grow with each, and noise too. Methods that choose lamps at random need a
  stronger filter than this one.
- **A denoiser from a library,** such as NVIDIA's. With two rays and a filter of 5 by 5 pixels little noise is left, and none
  has to be licensed. Reflections may need one.
- **Only rays, with no second map.** Characters would cast no shadows until they are in the ray scene.

## Consequences

- In the `ray_tracing` sample at 3840 x 2160, on an RTX 5080, for the whole frame:

  | Shadows | GPU time a frame |
  |---|---|
  | Shadow maps | 1.58 ms |
  | Rays, 1 to each light | 2.43 ms |
  | Rays, 2 to each light, the default | 2.78 ms |
  | Rays, 4 to each light | 3.36 ms |

- A lamp's shadows change their look as it becomes one of the two nearest.
- Large lights close to a surface leave some noise, which more rays take away.
- On cards that trace no rays, shadows are as before.
