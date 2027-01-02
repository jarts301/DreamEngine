# 0202. Reflections and light between surfaces by rays

- Status: Accepted
- Date: 2027-01-01

## Context

`forward_hd` mirrors what is on the screen, and lights what no lamp reaches evenly from all around, or with light
[worked out beforehand](0187-baked-light.md) for a room. Neither knows what is behind the camera, nor follows a door that opens or
a lamp that moves.

[Ray scenes](0200-ray-scenes.md) can tell what a ray meets, but so far only whether it meets something, as
[shadows](0201-shadows-by-rays.md) need. Characters weren't in them either, and a mirror without the hero looks broken.

## Decision

**Shaders can read what a ray hits.** Each thing in a ray scene carries four textures and twelve numbers of the
renderer's choice. `rhi` puts them in a list beside the scene, with where its vertices and indices are, in a descriptor set of
its own. The `vulkan` module needs descriptor indexing and 64-bit integers in shaders for it, which cards that trace rays have.

**Characters and changing faces are in the scene.** A compute shader moves their vertices by their joints into a buffer, and
their mesh is built from it in every frame: `rhi::RayMeshDesc::changes`. So `MeshDraw` has a `vertex_count`.

**So are parts cut out of their picture,** such as fences. A ray that meets one looks at the picture, and goes on
through its holes. What casts no shadow, such as the model around a lamp, is there only for the rays that look for what is seen.

**Reflections:** each pixel of a surface smoother than `ray_traced_reflection_roughness` sends one ray, which
rougher surfaces turn more at random. The frames add up, and neighbors on the same surface are blended. A short ray into
each surface finds its roughness and normal map, so nothing is drawn a second time. Puddles and other decals count.

**Light between surfaces:** at half the scene's size across and down, each pixel sends two rays to random sides, and takes the
light of what they meet. Up to 72 frames add up, and four runs of a filter that stays on a surface take out the rest.

**That light has to stand still.** Where most of it comes from one small bright place, few rays find it, and what noise is
left drifts over the walls like shadows that dance. So neighbors' rays are spread evenly, along a Hilbert curve, rather than each
at random. In the sample's room, blocks of 20 by 20 pixels drifted by 1.5% with one random ray and 28 frames, and do by 0.4% now.
Only up to 20 frames add up while a lamp or the sun changes, so that the light follows it.

**What a ray meets is lit in the cheapest way that is right:** if the last frame showed it, as it was there. That also lets light go on from
surface to surface for ever. Otherwise by the sun, by one or two of the 32 nearest lamps chosen at random, brighter ones
more often, by its own glow, and by the room's or the sky's light if a ray gets out to it.

**They take the place of what they improve.** Reflections by rays replace those of the screen, and light by rays the even light and
the worked-out light of rooms. Ambient occlusion darkens that light less, since it has been kept out already.

**Each can be turned off,** by the project and by the player: `Quality::ray_traced_reflections` and `ray_traced_light`. The low
preset has neither. `Features` says whether to show the switches.

## Alternatives

- **Probes that keep the light of a place.** They cost less and have no noise, but leak through thin walls and
  blur small things. Rooms have that already, worked out beforehand.
- **Keeping the lights that worked for a pixel from frame to frame,** as ReSTIR does. Better with hundreds of lamps, and much
  more to get right. It can come behind the same settings.
- **A denoiser from a library,** such as NVIDIA's NRD. Its license doesn't fit
  [ADR 0022](0022-licenses-and-frozen-libraries.md)'s list, and what is here is enough for these samples.
- **Drawing a second image of materials** instead of the short ray. It would need more versions of every shader that
  draws, and slow down cards that trace no rays.

## Consequences

- In the `ray_tracing` sample at 3840 x 2160, on an RTX 5080, for the whole frame:

  | By rays | Courtyard | Room |
  |---|---|---|
  | Nothing | 1.60 ms | 2.04 ms |
  | Shadows | 2.74 ms | 3.70 ms |
  | Shadows and reflections | 3.44 ms | 5.79 ms |
  | Shadows and light | 4.58 ms | 6.81 ms |
  | All three | 5.25 ms | 8.76 ms |

  At 1920 x 1080, the room with all three takes 2.50 ms.
- They take memory: about 130 MB of images at 1920 x 1080, and 530 MB at 3840 x 2160.
- Light takes up to a second to follow a lamp that goes out, and somewhat longer for things that move.
- Plants and what a game's shader moves are still not in the scene: reflections don't show them, and no light comes back from them. They are
  lit by rays all the same. Nor are water and glass, which also mirror only what is on the screen.
- Shaders read the buffers of what is in the scene, so these must stay while it is. Before, they could go once a
  mesh was built.
- A scene that looked right under even light may look dark, as real corners are. It may need a lamp, or some `exposure`.
- No card of AMD's or Intel's has been tried yet.
